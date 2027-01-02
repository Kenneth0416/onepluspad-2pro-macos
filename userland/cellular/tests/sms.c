/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularSms.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* NANPA 555-0100..0199 is reserved for fiction. Only static test vectors. */
static const struct cell_sms_target target = { "+12025550123", 12, 255, 42 };
#define NUMBER 11, 0x91, 0x21, 0x20, 0x55, 0x05, 0x21, 0xf3
#define DATE 0x52, 0x10, 0x10, 0x00, 0x00, 0x00, 0x00

static void single(void)
{
	const uint8_t submit[] = { 1, 255, NUMBER, 0, 8, 4, 0x66, 0x1f, 0x6c, 0xb3 };
	struct cell_sms_tpdu incoming = { 23, { 4, NUMBER, 0, 8, DATE, 4, 0x66, 0x1f, 0x6c, 0xb3 } };
	struct cell_sms_tpdu out;
	uint16_t text[8] = { 123 };

	assert(cell_sms_encode(&target, u"星河", 2, &out, 1) == 1);
	assert(out.length == sizeof submit && !memcmp(out.data, submit, sizeof submit));
	assert(cell_sms_decode(&incoming, 1, NULL, 0) == 2);
	assert(!cell_sms_decode(&incoming, 1, text, 1) && text[0] == 123);
	assert(cell_sms_decode(&incoming, 1, text, 8) == 2 && !memcmp(text, u"星河", 4));
	for (size_t n = 0; n < 23; n++) {
		incoming.length = n;
		assert(!cell_sms_decode(&incoming, 1, text, 8));
	}
	incoming.length = 23;
	const uint8_t bad[][2] = {
		{ 0, 1 }, { 0, 0x44 }, { 1, 255 }, { 2, 0xd0 }, { 8, 0x03 }, { 9, 0x40 },
		{ 10, 0x18 }, { 10, 4 }, { 10, 0xf0 }, { 18, 3 }, { 19, 0xd8 }, { 19, 0xde }
	};
	for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
		struct cell_sms_tpdu changed = incoming;
		changed.data[bad[i][0]] = bad[i][1];
		assert(!cell_sms_decode(&changed, 1, text, 8));
	}
	const uint8_t gsm[] = { 1, 255, NUMBER, 0, 0, 5, 0x1b, 0xca, 0xa6, 0x0c, 0 };
	assert(cell_sms_encode(&target, u"^€@", 3, &out, 1) == 1);
	assert(out.length == sizeof gsm && !memcmp(out.data, gsm, sizeof gsm));
	incoming = (struct cell_sms_tpdu){ 24, { 4, NUMBER, 0, 0, DATE, 5, 0xe8, 0x32, 0x9b, 0xfd, 6 } };
	assert(cell_sms_decode(&incoming, 1, text, 8) == 5 && !memcmp(text, u"hello", 10));
	incoming.data[23] |= 0x80;
	assert(!cell_sms_decode(&incoming, 1, text, 8));
	incoming.length = 20;
	incoming.data[18] = 1;
	incoming.data[19] = 0x1b;
	assert(!cell_sms_decode(&incoming, 1, text, 8));
}

static void multipart(void)
{
	struct cell_sms_tpdu parts[2] = {
		{ 28, { 0x44, NUMBER, 0, 8, DATE, 9, 6, 8, 4, 1, 7, 2, 2, 0x6c, 0xb3 } },
		{ 28, { 0x44, NUMBER, 0, 8, DATE, 9, 6, 8, 4, 1, 7, 2, 1, 0x66, 0x1f } }
	};
	uint16_t text[180];

	assert(cell_sms_decode(parts, 2, text, 2) == 2 && !memcmp(text, u"星河", 4));
	assert(!cell_sms_decode(parts, 1, text, 2));
	const uint8_t bad[][2] = {
		{ 8, 0xf4 }, { 10, 0 }, { 19, 5 }, { 20, 5 }, { 21, 3 },
		{ 22, 2 }, { 24, 3 }, { 25, 2 }, { 25, 0 }, { 25, 3 }
	};
	for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
		struct cell_sms_tpdu saved = parts[1];
		parts[1].data[bad[i][0]] = bad[i][1];
		text[0] = 42;
		assert(!cell_sms_decode(parts, 2, text, 2) && text[0] == 42);
		parts[1] = saved;
	}
	for (unsigned i = 0; i < 2; i++) {
		parts[i].data[10] = 0; /* 16-bit concatenation reference, GSM 7 bit. */
		parts[i].data[18] = 10;
		parts[i].data[26] = 0x41;
		parts[i].data[27] = 0x21;
	}
	assert(cell_sms_decode(parts, 2, text, 4) == 4 && !memcmp(text, u"ABAB", 8));
	for (unsigned i = 0; i < 180; i++)
		text[i] = 0x661f;
	assert(cell_sms_encode(&target, text, 70, parts, 2) == 1 && parts[0].data[12] == 140);
	assert(cell_sms_encode(&target, text, 71, NULL, 0) == 2);
	assert(!cell_sms_encode(&target, text, 71, parts, 1) && parts[0].data[0] == 1);
	assert(cell_sms_encode(&target, text, 71, parts, 2) == 2);
	assert(parts[0].data[0] == 0x41 && parts[0].data[12] == 140 && parts[1].data[12] == 14);
	assert(parts[0].data[1] == 255 && !parts[1].data[1]);
	assert(!memcmp(parts[1].data + 13, (uint8_t[]){ 5, 0, 3, 42, 2, 2 }, 6));

	for (unsigned i = 0; i < 180; i++)
		text[i] = 'A';
	assert(cell_sms_encode(&target, text, 160, parts, 2) == 1 && parts[0].data[12] == 160);
	text[152] = '^';
	assert(cell_sms_encode(&target, text, 160, parts, 2) == 2);
	assert(parts[0].data[12] == 159 && parts[1].data[12] == 16);
	assert(parts[0].data[19] == 0x82 && parts[1].data[19] == 0x36);
	/* Convert test address to TP-OA and add the seven-byte SCTS field. */
	for (unsigned i = 0; i < 2; i++) {
		struct cell_sms_tpdu *p = parts + i;
		memmove(p->data + 1, p->data + 2, 10);
		memmove(p->data + 18, p->data + 12, p->length - 12);
		memcpy(p->data + 11, (uint8_t[]){ DATE }, 7);
		p->data[0] = 0x44;
		p->length += 6;
	}
	uint16_t decoded[160];
	assert(cell_sms_decode(parts, 2, decoded, 160) == 160 && !memcmp(decoded, text, sizeof decoded));
	parts[1].data[25] |= 1; /* Non-zero header fill bit. */
	assert(!cell_sms_decode(parts, 2, decoded, 160));
}

static void limits(void)
{
	static uint16_t text[255 * 153 + 1];
	struct cell_sms_target bad = target;

	for (size_t i = 0; i < sizeof text / sizeof *text; i++)
		text[i] = 'A';
	assert(cell_sms_encode(&target, text, 255 * 153, NULL, 0) == 255);
	assert(!cell_sms_encode(&target, text, 255 * 153 + 1, NULL, 0));
	text[0] = 0x661f;
	assert(cell_sms_encode(&target, text, 255 * 67, NULL, 0) == 255);
	assert(!cell_sms_encode(&target, text, 255 * 67 + 1, NULL, 0));
	text[0] = 0xd83d;
	text[1] = 0xde00;
	assert(!cell_sms_encode(&target, text, 2, NULL, 0));
	bad.e164 = "+1202\0" "550123";
	assert(!cell_sms_encode(&bad, u"A", 1, NULL, 0));
	bad.e164 = "+1202555012*";
	assert(!cell_sms_encode(&bad, u"A", 1, NULL, 0));
	bad.e164 = "12025550123";
	bad.length = 11;
	assert(!cell_sms_encode(&bad, u"A", 1, NULL, 0));
	union {
		uint16_t units[8];
		struct cell_sms_tpdu part;
	} overlap = { { 'A' } };
	assert(!cell_sms_encode(&target, overlap.units, 1, &overlap.part, 1));
}

int main(void)
{
	single();
	multipart();
	limits();
	puts("cellular: plain GSM 7 bit, UCS-2 and concatenation passed");
}
