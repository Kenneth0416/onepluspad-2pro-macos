/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularConfig.h"
#include "CellularHost.h"
#include <errno.h>
#include <signal.h>
#include <string.h>
#include <sys/event.h>
#include <sys/ioctl.h>
#include <sys/kern_control.h>
#include <sys/socket.h>
#include <sys/sys_domain.h>
#include <unistd.h>

_Static_assert(sizeof(struct cell_host_snapshot) == 96, "network snapshot ABI");
_Static_assert(sizeof(struct cell_host_reply) == 24, "network reply ABI");

static int open_host(void)
{
	int fd = socket(PF_SYSTEM, SOCK_DGRAM, SYSPROTO_CONTROL);
	if (fd < 0)
		return -1;
	struct ctl_info info = { .ctl_name = CELL_HOST_NAME };
	if (ioctl(fd, CTLIOCGINFO, &info) == 0) {
		struct sockaddr_ctl address = { .sc_len = sizeof address, .sc_family = AF_SYSTEM,
			.ss_sysaddr = AF_SYS_CONTROL, .sc_id = info.ctl_id };
		if (!connect(fd, (struct sockaddr *)&address, sizeof address))
			return fd;
	}
	close(fd);
	return -1;
}

static int withdraw(struct cell_config *c)
{
	if (!c->address.index)
		return 0;
	int error = cell_config_withdraw(c, c->address.ip.generation);
	return error == ENXIO || error == EADDRNOTAVAIL ? 0 : error;
}

static int apply(struct cell_config *c, const struct cell_host_snapshot *s)
{
	if (!s->generation || !s->index || s->has_gateway > 1 || s->dns_mask > 3)
		return EINVAL;
	if (s->stage == CELL_HOST_ADDRESS) {
		struct cell_ip_settings ip = { .generation = s->generation, .family = s->family,
			.mtu = s->mtu, .prefix = s->prefix, .gateway_prefix = s->gateway_prefix,
			.has_gateway = s->has_gateway, .dns_mask = s->dns_mask };
		memcpy(ip.address, s->address, sizeof ip.address);
		memcpy(ip.gateway, s->gateway, sizeof ip.gateway);
		memcpy(ip.dns, s->dns, sizeof ip.dns);
		return cell_config_install(c, s->index, &ip);
	}
	if (s->stage != CELL_HOST_PUBLISH || s->index != c->address.index ||
	    s->generation != c->address.ip.generation)
		return ESTALE;
	int error = c->store ? 0 : cell_config_publish(c, s->generation);
	if (error)
		return error;
	struct cell_network net;
	error = cell_config_read(c, s->generation, &net);
	if (error)
		return error;
	return net.enabled && (s->family == CELL_MAP_IPV4 ? net.ipv4 : net.ipv6) ? 0 : EIO;
}

static int process(int fd, int kq, struct cell_config *c)
{
	uint64_t generation = 0;
	uint32_t stage = CELL_HOST_IDLE;
	for (;;) {
		struct cell_host_snapshot s;
		socklen_t size = sizeof s;
		if (getsockopt(fd, SYSPROTO_CONTROL, CELL_HOST_GET, &s, &size) ||
		    size != sizeof s || s.version != CELL_HOST_ABI || s.stage > CELL_HOST_EXIT)
			return -1;
		if (s.stage == CELL_HOST_EXIT)
			return 0;
		if ((s.generation != generation || s.stage == CELL_HOST_IDLE) && withdraw(c))
			return -1;
		int tentative = 0;
		if ((s.stage == CELL_HOST_ADDRESS || s.stage == CELL_HOST_PUBLISH) &&
		    (s.generation != generation || s.stage != stage)) {
			int error = apply(c, &s);
			tentative = error == EAGAIN && s.stage == CELL_HOST_PUBLISH;
			if (!tentative) {
				struct cell_host_reply reply = { s.generation, CELL_HOST_ABI, s.stage, s.index, error };
				if (setsockopt(fd, SYSPROTO_CONTROL, CELL_HOST_REPLY, &reply, sizeof reply)) {
					if (errno == ESTALE) {
						if (withdraw(c))
							return -1;
						continue;
					}
					return -1;
				}
				stage = s.stage;
				generation = s.generation;
				if (error && withdraw(c))
					return -1;
			}
		}
		if (s.stage == CELL_HOST_IDLE)
			generation = stage = 0;
		/* RFC 4861 section 10 RetransTimer. Only wait for DAD while a
		 * tentative IPv6 address exists. Revocation interrupts this wait. */
		const struct timespec dad = { 1, 0 };
		struct kevent event;
		int rc = kevent(kq, NULL, 0, &event, 1, tentative ? &dad : NULL);
		if (rc < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (!rc)
			continue;
		if (event.filter == EVFILT_SIGNAL)
			return 0;
		uint8_t token;
		if (event.flags & (EV_ERROR | EV_EOF) || recv(fd, &token, sizeof token, 0) != sizeof token)
			return -1;
	}
}

int main(void)
{
	int fd = open_host();
	if (fd < 0)
		return 1;
	int kq = kqueue();
	struct cell_config c = { 0 };
	struct kevent changes[3];
	EV_SET(&changes[0], fd, EVFILT_READ, EV_ADD, 0, 0, NULL);
	EV_SET(&changes[1], SIGTERM, EVFILT_SIGNAL, EV_ADD, 0, 0, NULL);
	EV_SET(&changes[2], SIGINT, EVFILT_SIGNAL, EV_ADD, 0, 0, NULL);
	int error = kq < 0 || signal(SIGTERM, SIG_IGN) == SIG_ERR || signal(SIGINT, SIG_IGN) == SIG_ERR ||
		    kevent(kq, changes, 3, NULL, 0, NULL) < 0 || process(fd, kq, &c);
	if (withdraw(&c))
		error = 1;
	close(fd);
	if (kq >= 0)
		close(kq);
	return error ? 1 : 0;
}
