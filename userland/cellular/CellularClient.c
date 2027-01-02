/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularTelephony.h"
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/kern_control.h>
#include <sys/socket.h>
#include <sys/sys_domain.h>
#include <unistd.h>

int cell_phone_open(void)
{
	int fd = socket(PF_SYSTEM, SOCK_DGRAM, SYSPROTO_CONTROL);
	if (fd < 0)
		return -1;
	struct ctl_info info = { .ctl_name = CELL_PHONE_NAME };
	if (!fcntl(fd, F_SETFD, FD_CLOEXEC) && !ioctl(fd, CTLIOCGINFO, &info)) {
		struct sockaddr_ctl address = { .sc_len = sizeof address, .sc_family = AF_SYSTEM,
			.ss_sysaddr = AF_SYS_CONTROL, .sc_id = info.ctl_id };
		if (!connect(fd, (struct sockaddr *)&address, sizeof address))
			return fd;
	}
	int saved = errno;
	close(fd);
	errno = saved;
	return -1;
}

int cell_phone_submit(int fd, const struct cell_phone_request *r)
{
	if (!r || r->version != CELL_PHONE_ABI || !r->id || r->confirmed != 1 ||
	    r->digits > sizeof r->number || r->units > CELL_PHONE_UNITS) {
		errno = EINVAL;
		return -1;
	}
	return setsockopt(fd, SYSPROTO_CONTROL, CELL_PHONE_ABI, r, sizeof *r);
}

int cell_phone_receive(int fd, struct cell_phone_event *e)
{
	if (!e) {
		errno = EINVAL;
		return -1;
	}
	memset(e, 0, sizeof *e);
	struct iovec data = { e, sizeof *e };
	struct msghdr message = { .msg_iov = &data, .msg_iovlen = 1 };
	ssize_t n = recvmsg(fd, &message, 0);
	if (n < 0)
		return -1;
	if (n != sizeof *e || (message.msg_flags & MSG_TRUNC) || e->version != CELL_PHONE_ABI ||
	    e->kind < CELL_PHONE_DISPATCH || e->kind > CELL_PHONE_OFFLINE || e->units > CELL_PHONE_RECEIVE_UNITS ||
	    (e->kind == CELL_PHONE_CALLS && e->count > CELL_PHONE_MAX_CALLS)) {
		memset(e, 0, sizeof *e);
		errno = n ? EPROTO : ENOTCONN;
		return -1;
	}
	return 0;
}
