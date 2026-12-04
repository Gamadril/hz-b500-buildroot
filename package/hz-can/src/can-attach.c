// SPDX-License-Identifier: GPL-2.0
/*
 * can-attach: SocketCAN interface on an SLCAN serial bridge at any baud rate.
 * The HZ-B500 ESP32-C3 bridge (UART3, J6) runs at 750000 baud, which termios
 * has no constant for (slcand cannot set it): termios2/BOTHER here.
 *
 *   can-attach [-b BAUD] [-n NAME] TTY
 *
 * Attaches N_SLCAN, renames slcanN to NAME (default can0), brings it up and
 * holds the tty until SIGTERM/SIGINT (the interface exists only meanwhile).
 */
#include <asm/ioctls.h>
#include <asm/termbits.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#ifndef N_SLCAN
#define N_SLCAN 17
#endif

static volatile sig_atomic_t stop;
static void on_signal(int sig) { (void)sig; stop = 1; }

static int fail(const char *what)
{
	fprintf(stderr, "can-attach: %s: %s\n", what, strerror(errno));
	return 1;
}

int main(int argc, char **argv)
{
	const char *name = "can0";
	int baud = 750000, opt, fd, sock, ldisc = N_SLCAN, tty_ldisc = 0;
	struct termios2 t;
	struct ifreq ifr;

	while ((opt = getopt(argc, argv, "b:n:")) != -1) {
		if (opt == 'b')
			baud = atoi(optarg);
		else if (opt == 'n')
			name = optarg;
		else
			goto usage;
	}
	if (optind != argc - 1 || baud <= 0 || strlen(name) >= IFNAMSIZ)
		goto usage;

	fd = open(argv[optind], O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (fd < 0)
		return fail(argv[optind]);
	if (ioctl(fd, TIOCEXCL) || ioctl(fd, TCGETS2, &t))
		return fail("tty");
	/* raw 8N1, no flow control, custom rate */
	t.c_iflag = 0;
	t.c_oflag = 0;
	t.c_lflag = 0;
	t.c_cflag = BOTHER | CS8 | CLOCAL | CREAD;
	t.c_ispeed = t.c_ospeed = baud;
	t.c_cc[VMIN] = 1;
	t.c_cc[VTIME] = 0;
	if (ioctl(fd, TCSETS2, &t))
		return fail("set baud rate");
	if (ioctl(fd, TIOCSETD, &ldisc))
		return fail("attach N_SLCAN");

	sock = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	memset(&ifr, 0, sizeof(ifr));
	if (sock < 0 || ioctl(fd, SIOCGIFNAME, ifr.ifr_name))
		return fail("interface name");
	if (strcmp(ifr.ifr_name, name)) {
		strncpy(ifr.ifr_newname, name, IFNAMSIZ - 1);
		if (ioctl(sock, SIOCSIFNAME, &ifr))
			return fail("rename");
		strncpy(ifr.ifr_name, name, IFNAMSIZ - 1);
	}
	if (ioctl(sock, SIOCGIFFLAGS, &ifr))
		return fail("flags");
	ifr.ifr_flags |= IFF_UP;
	if (ioctl(sock, SIOCSIFFLAGS, &ifr))
		return fail("up");
	fprintf(stderr, "can-attach: %s on %s at %d baud\n", name, argv[optind], baud);

	signal(SIGTERM, on_signal);
	signal(SIGINT, on_signal);
	while (!stop)
		pause();
	ioctl(fd, TIOCSETD, &tty_ldisc);	/* removes the interface */
	return 0;
usage:
	fprintf(stderr, "usage: can-attach [-b BAUD] [-n NAME] TTY\n");
	return 2;
}
