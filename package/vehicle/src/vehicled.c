// SPDX-License-Identifier: GPL-2.0-only
/*
 * vehicled: vehicle data from SocketCAN (can0, SLCAN bridge) for the HZ-B500.
 * Decoder and clock code are the Tina port's (vehicle.c, vehicle_clock.c);
 * instead of ubus the state is published as files, no client protocol:
 *
 *   /var/run/vehicle/state   "name=value" per fresh signal, plus connected=,
 *                            received_frames=, dropped_frames= (atomic rename)
 *   /var/run/vehicle/night   1 headlights on, 0 off (Android Auto night mode)
 *   uinput "HZ-B500 vehicle media"   steering-wheel next/previous/play/stop
 *
 * The system clock is set once per boot from the car's calendar (0x2F8).
 */
#define _GNU_SOURCE
#include "vehicle.h"
#include "vehicle_clock.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/can/raw.h>
#include <linux/uinput.h>
#include <net/if.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define RUN_DIR "/var/run/vehicle"

static volatile sig_atomic_t stop;
static struct vehicle_decoder decoder;
static struct vehicle_clock_sync clock_sync = { .marker_path = "/var/run/vehicle-time-synced" };
static const char *interface = "can0";
static int can_fd = -1, media_fd = -1;
static uint32_t previous_drops;

static void on_signal(int sig) { (void)sig; stop = 1; }

/* ---- steering-wheel actions as keys for the Android Auto receiver */
static int media_open(void)
{
	static const int keys[] = { KEY_NEXTSONG, KEY_PREVIOUSSONG, KEY_PLAY, KEY_STOP };
	struct uinput_user_dev u = { .id.bustype = BUS_VIRTUAL };
	int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);

	if (fd < 0)
		return -1;
	snprintf(u.name, sizeof(u.name), "HZ-B500 vehicle media");
	if (ioctl(fd, UI_SET_EVBIT, EV_KEY) || ioctl(fd, UI_SET_EVBIT, EV_SYN))
		goto fail;
	for (unsigned i = 0; i < 4; i++)
		if (ioctl(fd, UI_SET_KEYBIT, keys[i]))
			goto fail;
	if (write(fd, &u, sizeof(u)) != (ssize_t)sizeof(u) || ioctl(fd, UI_DEV_CREATE))
		goto fail;
	return fd;
fail:
	close(fd);
	return -1;
}

static void media_key(enum vehicle_action a)
{
	static const int keys[] = { 0, KEY_NEXTSONG, KEY_PREVIOUSSONG, KEY_PLAY, KEY_STOP };
	struct input_event ev[4] = {
		{ .type = EV_KEY, .code = keys[a], .value = 1 }, { .type = EV_SYN },
		{ .type = EV_KEY, .code = keys[a], .value = 0 }, { .type = EV_SYN },
	};

	if (a <= V_ACTION_NONE || a > V_STOP)
		return;
	fprintf(stderr, "vehicled: wheel %s\n", vehicle_action_name(a));
	if (media_fd < 0)
		media_fd = media_open();
	if (media_fd >= 0 && write(media_fd, ev, sizeof(ev)) != (ssize_t)sizeof(ev)) {
		close(media_fd);
		media_fd = -1;
	}
}

/* ---- published files */
static void write_file(const char *name, const char *text)
{
	char tmp[64], path[64];
	FILE *f;

	snprintf(tmp, sizeof(tmp), RUN_DIR "/%s.tmp", name);
	snprintf(path, sizeof(path), RUN_DIR "/%s", name);
	f = fopen(tmp, "w");
	if (!f)
		return;
	if (fputs(text, f) < 0 || fclose(f)) {
		unlink(tmp);
		return;
	}
	rename(tmp, path);
}

static void publish(uint64_t now)
{
	static int night_written = -1;
	char text[2048];
	size_t n = 0;
	int night = vehicle_night(&decoder.state, now);

	n += snprintf(text + n, sizeof(text) - n, "connected=%d\nreceived_frames=%llu\ndropped_frames=%llu\n",
		      decoder.state.connected, (unsigned long long)decoder.state.received_frames,
		      (unsigned long long)decoder.state.dropped_frames);
	for (unsigned i = 0; i < VEHICLE_SIGNAL_COUNT && n < sizeof(text) - 64; i++)
		if (vehicle_signal_fresh(&decoder.state, i, now))
			n += snprintf(text + n, sizeof(text) - n, "%s=%d\n", vehicle_signal_names[i],
				      (int)decoder.state.signals[i].value);
	write_file("state", text);
	/* unknown lights keep the last night value */
	if (night >= 0 && night != night_written) {
		write_file("night", night ? "1\n" : "0\n");
		night_written = night;
	}
}

/* ---- CAN input (Tina's vehicled receive path) */
static void close_can(void)
{
	if (can_fd >= 0)
		close(can_fd);
	can_fd = -1;
	vehicle_disconnect(&decoder);
}

static void open_can(void)
{
	static const canid_t ids[] = { 0x0aa, 0x1a6, 0x1d0, 0x1d2, 0x1f6, 0x21a, 0x2fc,
				       0x193, 0x1c2, 0x24a, 0x1d6, 0x2f8, 0x330, 0x349 };
	struct can_filter filters[sizeof(ids) / sizeof(ids[0])];
	struct ifreq ifr = { 0 };
	struct sockaddr_can address = { .can_family = AF_CAN };
	int one = 1, size = 65536, fd = socket(PF_CAN, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, CAN_RAW);

	if (fd < 0)
		return;
	snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", interface);
	for (unsigned i = 0; i < sizeof(ids) / sizeof(ids[0]); i++)
		filters[i] = (struct can_filter){ ids[i], CAN_SFF_MASK | CAN_EFF_FLAG | CAN_RTR_FLAG };
	if (ioctl(fd, SIOCGIFINDEX, &ifr) < 0 ||
	    (address.can_ifindex = ifr.ifr_ifindex,
	     setsockopt(fd, SOL_CAN_RAW, CAN_RAW_FILTER, filters, sizeof(filters)) ||
	     setsockopt(fd, SOL_SOCKET, SO_RXQ_OVFL, &one, sizeof(one)) ||
	     setsockopt(fd, SOL_SOCKET, SO_TIMESTAMPNS, &one, sizeof(one)) ||
	     setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &size, sizeof(size)) ||
	     bind(fd, (struct sockaddr *)&address, sizeof(address))) ||
	    ioctl(fd, SIOCGIFFLAGS, &ifr) < 0 || !(ifr.ifr_flags & IFF_UP)) {
		close(fd);
		return;
	}
	can_fd = fd;
	previous_drops = 0;
	fprintf(stderr, "vehicled: %s ready; waiting for CAN frames\n", interface);
}

static void receive_can(void)
{
	for (unsigned count = 0; count < 64; count++) {
		struct can_frame frame;
		union {
			struct cmsghdr align;
			char data[CMSG_SPACE(sizeof(uint32_t)) + CMSG_SPACE(sizeof(struct timespec))];
		} control;
		struct iovec io = { &frame, sizeof(frame) };
		struct msghdr msg = { .msg_iov = &io, .msg_iovlen = 1,
				      .msg_control = control.data, .msg_controllen = sizeof(control.data) };
		struct timespec received = { 0 }, wall;
		struct vehicle_event e;
		uint64_t now, frame_time;
		bool timestamp = false;
		ssize_t n = recvmsg(can_fd, &msg, MSG_DONTWAIT);

		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
			break;
		if (n != (ssize_t)sizeof(frame)) {
			close_can();
			break;
		}
		for (struct cmsghdr *c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
			if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SO_RXQ_OVFL &&
			    c->cmsg_len >= CMSG_LEN(sizeof(uint32_t))) {
				uint32_t drops;

				memcpy(&drops, CMSG_DATA(c), sizeof(drops));
				if (drops != previous_drops) {
					decoder.held = V_ACTION_NONE;
					decoder.long_sent = false;
				}
				decoder.state.dropped_frames += (uint32_t)(drops - previous_drops);
				previous_drops = drops;
			}
			if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_TIMESTAMPNS &&
			    c->cmsg_len >= CMSG_LEN(sizeof(received))) {
				memcpy(&received, CMSG_DATA(c), sizeof(received));
				timestamp = true;
			}
		}
		now = frame_time = vehicle_now_ms();
		if (timestamp) {
			clock_gettime(CLOCK_REALTIME, &wall);
			if (!vehicle_frame_timestamp(now, &wall, &received, &frame_time)) {
				decoder.state.dropped_frames++;
				/* no stale queued press as a new action */
				decoder.held = V_ACTION_NONE;
				decoder.long_sent = false;
				continue;
			}
		}
		if (vehicle_frame(&decoder, &frame, frame_time, &e))
			media_key(e.action);
		if (frame.can_id == 0x2f8 && frame.can_dlc == 8) {
			int r = vehicle_sync_system_time(&clock_sync, &decoder.state, vehicle_now_ms());

			if (r < 0)
				fprintf(stderr, "vehicled: setting the clock failed: %s\n", strerror(errno));
			else if (r > 0)
				fprintf(stderr, "vehicled: system time set from CAN (once per boot)\n");
		}
	}
}

int main(int argc, char **argv)
{
	unsigned fuel_litres = 63, speed_clock_hz = 4000;
	uint64_t last_retry = 0, last_publish = 0, published_sequence = 0;

	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--interface") && i + 1 < argc)
			interface = argv[++i];
		else if (!strcmp(argv[i], "--fuel-capacity-litres") && i + 1 < argc)
			fuel_litres = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--speed-clock-hz") && i + 1 < argc)
			speed_clock_hz = atoi(argv[++i]);
		else {
			fprintf(stderr, "usage: vehicled [--interface can0] [--fuel-capacity-litres 63] "
				"[--speed-clock-hz 2000|4000]\n");
			return 2;
		}
	}
	mkdir(RUN_DIR, 0755);
	vehicle_init(&decoder, "hz-b500", false);
	decoder.fuel_capacity_ml = fuel_litres * 1000;
	decoder.speed_clock_hz = speed_clock_hz;
	media_fd = media_open();	/* created early so the AA receiver finds it */
	signal(SIGTERM, on_signal);
	signal(SIGINT, on_signal);
	fprintf(stderr, "vehicled: speed clock %u Hz, fuel capacity %u litres\n", speed_clock_hz, fuel_litres);

	while (!stop) {
		struct pollfd p = { can_fd, POLLIN, 0 };
		struct vehicle_event e;
		uint64_t now;

		if (poll(&p, 1, 100) > 0 && can_fd >= 0)
			receive_can();
		now = vehicle_now_ms();
		if (now - last_retry >= 1000) {
			struct ifreq ifr = { 0 };

			last_retry = now;
			snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", interface);
			if (can_fd < 0)
				open_can();
			else if (ioctl(can_fd, SIOCGIFFLAGS, &ifr) < 0 || !(ifr.ifr_flags & IFF_UP))
				close_can();
		}
		if (vehicle_tick(&decoder, now, &e))
			media_key(e.action);
		/* on every change, at most 5 times a second; refreshed each second */
		if ((decoder.state.sequence != published_sequence && now - last_publish >= 200) ||
		    now - last_publish >= 1000) {
			publish(now);
			published_sequence = decoder.state.sequence;
			last_publish = now;
		}
	}
	if (media_fd >= 0) {
		ioctl(media_fd, UI_DEV_DESTROY);
		close(media_fd);
	}
	return 0;
}
