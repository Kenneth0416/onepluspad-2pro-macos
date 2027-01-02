/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularSms.h"
#include "Cellular.h"

/* TS 23.038 §§4,6.1.2.1.1,6.2.1 and TS 23.040 §§9.2.3.24.1,9.2.3.24.8. */
enum { GSM = 0, UCS2 = 8, ESC = 27, UDHI = 0x40, UD_MAX = 140, PARTS = 255 };
static const uint16_t alphabet[] =
	u"@£$¥èéùìòÇ\nØø\rÅåΔ_ΦΓΛΩΠΨΣΘΞ\033ÆæßÉ"
	u" !\"#¤%&'()*+,-./0123456789:;<=>?"
	u"¡ABCDEFGHIJKLMNOPQRSTUVWXYZÄÖÑÜ§"
	u"¿abcdefghijklmnopqrstuvwxyzäöñüà";
_Static_assert(sizeof alphabet / sizeof *alphabet == 129, "GSM alphabet");
static const uint16_t extension[128] = {
	[10] = '\f', [20] = '^', [40] = '{', [41] = '}', [47] = '\\',
	[60] = '[', [61] = '~', [62] = ']', [64] = '|', [101] = 0x20ac
};

int cell_sms_ready(const struct cell_status *s)
{
	return s && s->source[CELL_UIM] == CELL_VALID && s->sim == SIM_READY &&
	       s->source[CELL_NAS] == CELL_VALID && s->serving.registration == REG_REGISTERED &&
	       s->source[CELL_WMS] == CELL_VALID && s->sms_transport == SMS_FULL;
}

/* UCS-2 cannot carry surrogate pairs. Keep only ordinary text controls. */
static int plain(uint16_t c)
{
	return c == '\n' || c == '\r' || c == '\f' ||
	       (c >= 32 && (c < 127 || c >= 160) && (c < 0xd800 || c > 0xdfff) &&
		c != 0xfeff && c < 0xfffe);
}

/* The high bit selects the extension table and costs one extra septet. */
static int gsm(uint16_t c)
{
	if (c < 128 && alphabet[c] == c)
		return c;
	for (unsigned i = 0; i < 128; i++) {
		if (alphabet[i] == c)
			return i;
		if (extension[i] == c)
			return 128 + i;
	}
	return -1;
}

static void put7(uint8_t *data, unsigned pos, unsigned value)
{
	unsigned byte = pos * 7 / 8, shift = pos * 7 % 8;

	data[byte] |= (uint8_t)(value << shift);
	if (shift > 1)
		data[byte + 1] = (uint8_t)(value >> (8 - shift));
}

static unsigned get7(const uint8_t *data, unsigned pos)
{
	unsigned byte = pos * 7 / 8, shift = pos * 7 % 8;
	unsigned value = data[byte] >> shift;

	if (shift > 1)
		value |= data[byte + 1] << (8 - shift);
	return value & 127;
}

/* TS 23.040 §9.1.2.5, ITU-T E.164. Require country and subscriber
 * digits. No local prefix inference or short-code expansion. */
static unsigned destination(const struct cell_sms_target *t, uint8_t *address)
{
	if (!t || !t->e164 || t->length < 3 || t->length > 16 ||
	    t->e164[0] != '+' || t->e164[1] == '0')
		return 0;
	unsigned digits = (unsigned)t->length - 1;

	address[0] = digits;
	address[1] = 0x91;
	for (unsigned i = 0; i < digits; i++) {
		unsigned d = t->e164[1 + i] - '0';

		if (d > 9)
			return 0;
		address[2 + i / 2] |= d << (4 * (i % 2));
	}
	if (digits % 2)
		address[2 + digits / 2] |= 0xf0;
	return 2 + (digits + 1) / 2;
}

/* Neither pass may overwrite input that a later segment still needs. */
static int separate(const struct cell_sms_tpdu *parts, size_t count, const uint16_t *text, size_t units)
{
	uintptr_t p = (uintptr_t)parts, t = (uintptr_t)text;

	return p < t ? t - p >= count * sizeof *parts : p - t >= units * sizeof *text;
}

size_t cell_sms_encode(const struct cell_sms_target *t, const uint16_t *text,
		       size_t units, struct cell_sms_tpdu *out, size_t slots)
{
	struct cell_sms_tpdu base = { 0 };
	unsigned address = destination(t, base.data + 2), dcs = GSM;
	unsigned septets = 0, count = 0;
	uint8_t runs[PARTS];

	if (!address || !text || !units || units > PARTS * 153 || (!out && slots))
		return 0;
	for (size_t i = 0; i < units; i++) {
		if (!plain(text[i]))
			return 0;
		if (dcs == GSM) {
			int code = gsm(text[i]);

			if (code < 0)
				dcs = UCS2;
			else
				septets += code < 128 ? 1 : 2;
		}
	}
	/* Decide the alphabet for the whole message before splitting. */
	unsigned single = dcs == GSM ? septets <= 160 : units <= 70;
	unsigned limit = dcs == GSM ? (single ? 160 : 153) : (single ? 70 : 67);

	for (size_t i = 0; i < units;) {
		size_t start = i;
		unsigned room = limit;

		if (count == PARTS)
			return 0;
		while (i < units) {
			unsigned cost = dcs == GSM && gsm(text[i]) >= 128 ? 2 : 1;

			if (cost > room)
				break;
			room -= cost;
			i++;
		}
		runs[count++] = (uint8_t)(i - start);
	}
	if (!out)
		return count;
	if (count > slots || !separate(out, count, text, units))
		return 0;
	/* TS 23.040 §§9.2.2.2,9.2.3.6: ordinary SUBMIT, no validity period. */
	uint8_t first_mr = t->first_mr, concat_ref = t->concat_ref;

	base.data[0] = 1 | (single ? 0 : UDHI);
	base.data[3 + address] = dcs;
	for (unsigned part = 0; part < count; part++) {
		out[part] = base;
		uint8_t *p = out[part].data, *ud = p + 5 + address;
		unsigned pos = 0;

		p[1] = (uint8_t)(first_mr + part);
		if (!single) {
			const uint8_t header[] = { 5, 0, 3, concat_ref, count, part + 1 };

			__builtin_memcpy(ud, header, sizeof header);
			pos = dcs == GSM ? 7 : 6;
		}
		for (unsigned j = 0; j < runs[part]; j++, text++) {
			if (dcs == GSM) {
				unsigned code = gsm(*text);

				if (code >= 128)
					put7(ud, pos++, ESC);
				put7(ud, pos++, code & 127);
			} else {
				ud[pos++] = *text >> 8;
				ud[pos++] = (uint8_t)*text;
			}
		}
		ud[-1] = pos;
		out[part].length = 5 + address + (dcs == GSM ? (pos * 7 + 7) / 8 : pos);
	}
	return count;
}

static int numeric_origin(const uint8_t *a)
{
	if ((a[1] != 0x81 && a[1] != 0x91 && a[1] != 0xa1) ||
	    (a[1] == 0x91 && !(a[2] & 15)))
		return 0;
	for (unsigned i = 0; i < a[0]; i++)
		if (((a[2 + i / 2] >> (4 * (i % 2))) & 15) > 9)
			return 0;
	return !(a[0] % 2) || (a[2 + a[0] / 2] >> 4) == 15;
}

/* TP-UDL counts septets including header fill, or whole UCS-2 octets. */
static size_t unpack(const uint8_t *ud, unsigned header, unsigned dcs, uint16_t *out)
{
	unsigned length = ud[-1], pos = dcs == GSM ? (header * 8 + 6) / 7 : header;
	unsigned n = 0;

	if (length <= pos || (dcs == UCS2 && (length - pos) % 2))
		return 0;
	if (dcs == GSM) {
		unsigned tail = length * 7 % 8;

		if ((header == 6 && (ud[6] & 1)) || (tail && ud[length * 7 / 8] >> tail))
			return 0;
	}
	while (pos < length) {
		uint16_t c;

		if (dcs == GSM) {
			unsigned code = get7(ud, pos++);

			if (code == ESC && pos == length)
				return 0;
			c = code == ESC ? extension[get7(ud, pos++)] : alphabet[code];
		} else {
			c = (uint16_t)ud[pos] << 8 | ud[pos + 1];
			pos += 2;
		}
		if (!plain(c))
			return 0;
		if (out)
			out[n] = c;
		n++;
	}
	return n;
}

struct segment {
	size_t units;
	unsigned start, header, dcs, count, seq;
};

/* TS 23.040 §9.2.2.1. Numeric origin, ordinary PID, GSM or UCS-2.
 * The sender and timestamp remain in the caller's TPDU. */
static int inspect(const struct cell_sms_tpdu *in, struct segment *part)
{
	const uint8_t *p = in->data;
	size_t n = in->length;

	if (n < 3 || n > sizeof in->data || (p[0] & 0x13) || !p[1] || p[1] > 15)
		return 0;
	unsigned address = 2 + (p[1] + 1) / 2, offset = 11 + address;
	if (n <= offset || !numeric_origin(p + 1) || p[1 + address] ||
	    (p[2 + address] != GSM && p[2 + address] != UCS2))
		return 0;
	const uint8_t *ud = p + offset;
	unsigned bytes = ud[-1], h = (p[0] & UDHI) ? 1u + ud[0] : 0;
	unsigned dcs = p[2 + address], count = 1, seq = 1;

	if (dcs == GSM)
		bytes = (bytes * 7 + 7) / 8;
	if (bytes > UD_MAX || bytes <= h || n != offset + bytes)
		return 0;
	if (h) {
		if ((h != 6 && h != 7) || ud[1] != (h == 6 ? 0 : 8) || ud[2] != h - 3)
			return 0;
		count = ud[h - 2];
		seq = ud[h - 1];
		if (!seq || seq > count)
			return 0;
	}
	*part = (struct segment){ unpack(ud, h, dcs, NULL), offset, h, dcs, count, seq };
	return part->units != 0;
}

static int same_group(const struct cell_sms_tpdu *first, const struct segment *a,
		      const struct cell_sms_tpdu *next, const struct segment *b)
{
	/* Compare origin, PID, DCS and the entire concat header except sequence. */
	return a->start == b->start && a->header == b->header &&
	       !__builtin_memcmp(first->data + 1, next->data + 1, a->start - 9) &&
	       (!a->header || !__builtin_memcmp(first->data + a->start, next->data + b->start, a->header - 1));
}

int cell_sms_part(const struct cell_sms_tpdu *part, uint8_t *count, uint8_t *sequence)
{
	struct segment s;
	if (!part || !count || !sequence || !inspect(part, &s))
		return 0;
	*count = (uint8_t)s.count;
	*sequence = (uint8_t)s.seq;
	return 1;
}

enum cell_sms_collect_result cell_sms_collect(struct cell_sms_tpdu *parts, size_t *used,
					      size_t capacity, const struct cell_sms_tpdu *part)
{
	struct segment s, prior;
	if (!parts || !used || !part || !inspect(part, &s) || s.count > capacity || *used > s.count)
		return CELL_SMS_REJECTED;
	for (size_t i = 0; i < *used; i++) {
		if (!inspect(parts + i, &prior) || !same_group(parts + i, &prior, part, &s))
			return CELL_SMS_REJECTED;
		if (prior.seq == s.seq)
			return parts[i].length == part->length &&
			       !__builtin_memcmp(parts[i].data, part->data, part->length) ?
			       CELL_SMS_DUPLICATE : CELL_SMS_REJECTED;
	}
	if (*used == s.count)
		return CELL_SMS_REJECTED;
	parts[(*used)++] = *part;
	return *used == s.count ? CELL_SMS_COMPLETE : CELL_SMS_PART;
}

size_t cell_sms_decode(const struct cell_sms_tpdu *in, size_t count,
		       uint16_t *text, size_t capacity)
{
	uint8_t order[PARTS] = { 0 };
	struct segment first = { 0 };
	size_t units = 0;

	if (!in || !count || count > PARTS || (!text && capacity))
		return 0;
	for (size_t i = 0; i < count; i++) {
		struct segment s;
		if (!inspect(in + i, &s) || s.count != count || order[s.seq - 1] ||
		    (i && !same_group(in, &first, in + i, &s)))
			return 0;
		if (!i)
			first = s;
		units += s.units;
		order[s.seq - 1] = (uint8_t)(i + 1);
	}
	if (text) {
		if (units > capacity || !separate(in, count, text, units))
			return 0;
		for (size_t i = 0; i < count; i++)
			text += unpack(in[order[i] - 1].data + first.start, first.header, first.dcs, text);
	}
	return units;
}

/* ETSI TS 123 040 V18.0.0 §§9.2.3.11,13. Do not guess a correlation
 * timestamp from a malformed semi-octet or an impossible calendar date. */
static int report_time(const uint8_t *p, uint64_t *utc)
{
	static const uint8_t months[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
	unsigned d[7];
	for (unsigned i = 0; i < 7; i++) {
		unsigned value = i == 6 ? p[i] & 0xf7 : p[i];
		if ((value & 15) > 9 || (value >> 4) > 9)
			return 0;
		d[i] = (value & 15) * 10 + (value >> 4);
	}
	unsigned leap = !(d[0] % 4);
	if (!d[1] || d[1] > 12 || !d[2] || d[2] > (unsigned)months[d[1] - 1] + (leap && d[1] == 2) ||
	    d[3] > 23 || d[4] > 59 || d[5] > 59)
		return 0;
	unsigned days = 365 * d[0] + (d[0] + 3) / 4 + d[2] - 1;
	for (unsigned m = 1; m < d[1]; m++)
		days += months[m - 1] + (leap && m == 2);
	int zone = (p[6] & 8 ? -900 : 900) * (int)d[6];
	*utc = 946684800LL + 86400LL * days + d[3] * 3600 + d[4] * 60 + d[5] - zone;
	return 1;
}

/* §9.2.3.27. Check the optional field boundaries but never expose the
 * optional user data. This client handles the ordinary PID and DCS set. */
static int report_tail(const uint8_t *p, size_t n, int udhi)
{
	if (!n)
		return !udhi;
	unsigned pi = *p++, dcs = GSM;
	n--;
	if (pi & 0x78)
		return 0;
	if (pi & 0x80) {
		unsigned more = 1;
		while (more) {
			if (!n || (*p & 0x7f))
				return 0;
			more = *p++ & 0x80;
			n--;
		}
	}
	if (pi & 1) {
		if (!n || *p++)
			return 0;
		n--;
	}
	if (pi & 2) {
		if (!n)
			return 0;
		dcs = *p++;
		n--;
		if (dcs != GSM && dcs != 4 && dcs != UCS2)
			return 0;
	}
	if (!(pi & 4))
		return !n && !udhi;
	if (!n)
		return 0;
	unsigned units = *p++, bytes = dcs == GSM ? (units * 7 + 7) / 8 : units;
	if (--n != bytes || (udhi && !bytes))
		return 0;
	unsigned h = udhi ? p[0] + 1u : 0;
	if (h > bytes || (dcs == UCS2 && (bytes - h) % 2))
		return 0;
	for (unsigned i = 1; i < h;) {
		if (h - i < 2 || p[i + 1] > h - i - 2)
			return 0;
		i += 2 + p[i + 1];
	}
	return 1;
}

/* §§9.2.2.3,9.2.3.6,14,15,26. A command enquiry can echo the same MR:
 * TP-SRQ must be zero. Match only the numeric international form we emit. */
int cell_sms_report(const struct cell_sms_tpdu *tpdu, struct cell_sms_report *out)
{
	if (!out)
		return 0;
	*out = (struct cell_sms_report){ 0 };
	if (!tpdu || tpdu->length < 4 || tpdu->length > sizeof tpdu->data)
		return 0;
	const uint8_t *p = tpdu->data;
	if ((p[0] & 0x23) != 2 || p[2] < 2 || p[2] > 15 || p[3] != 0x91)
		return 0;
	unsigned address = 2 + (p[2] + 1) / 2, start = 2 + address;
	uint64_t submitted, discharged;
	if (tpdu->length < start + 15 || !numeric_origin(p + 2) ||
	    !report_time(p + start, &submitted) || !report_time(p + start + 7, &discharged) ||
	    discharged < submitted || !report_tail(p + start + 15, tpdu->length - start - 15, p[0] & UDHI))
		return 0;
	out->submitted = submitted;
	out->discharged = discharged;
	out->mr = p[1];
	out->status = p[start + 14];
	__builtin_memcpy(out->recipient, p + 2, address);
	return 1;
}
