// SPDX-License-Identifier: GPL-2.0
/*
 * can-fw: firmware update of the ESP32-C3 SLCAN bridge (uart2can) over its
 * UART, protocol in uart2can docs/uart-ota.md (UI/UB/UC/UX, 512-byte
 * CRC-32 frames, new image confirmed within 60 s or rolled back).
 *
 *   can-fw [-b BAUD] TTY info          running slot, state, image ID
 *   can-fw [-b BAUD] TTY update FILE   transfer, check, confirm
 *   can-fw [-b BAUD] TTY sync FILE     service start: confirm or reject a
 *                                      pending image, update if FILE differs
 *
 * Needs the raw tty: can-attach (N_SLCAN) must not hold it (S41can runs
 * sync before starting can-attach).
 */
#include <asm/ioctls.h>
#include <asm/termbits.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define CHUNK 512
#define MAX_IMAGE 0x140000
#define BEL "\a"

static int fd = -1;
static char rx[1024];
static size_t rx_len;

static uint64_t now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void sleep_ms(unsigned ms)
{
	struct timespec t = { ms / 1000, (ms % 1000) * 1000000L };

	nanosleep(&t, NULL);
}

static int open_tty(const char *path, int baud)
{
	struct termios2 t;
	int ldisc = 0;

	fd = open(path, O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (fd < 0 || ioctl(fd, TIOCGETD, &ldisc) || ioctl(fd, TIOCEXCL) || ioctl(fd, TCGETS2, &t)) {
		fprintf(stderr, "can-fw: %s: %s\n", path, strerror(errno));
		return -1;
	}
	if (ldisc != 0) {	/* root gets past TIOCEXCL: N_SLCAN still attached */
		fprintf(stderr, "can-fw: %s is in use by can-attach (/etc/init.d/S41can stop)\n", path);
		return -1;
	}
	t.c_iflag = t.c_oflag = t.c_lflag = 0;
	t.c_cflag = BOTHER | CS8 | CLOCAL | CREAD;	/* raw 8N1, custom rate */
	t.c_ispeed = t.c_ospeed = baud;
	t.c_cc[VMIN] = 1;
	t.c_cc[VTIME] = 0;
	if (ioctl(fd, TCSETS2, &t)) {
		fprintf(stderr, "can-fw: set baud rate: %s\n", strerror(errno));
		return -1;
	}
	return 0;
}

static void flush_input(void)
{
	ioctl(fd, TCFLSH, TCIFLUSH);
	rx_len = 0;
}

static int send_bytes(const void *p, size_t n)
{
	const char *b = p;

	while (n) {
		ssize_t w = write(fd, b, n);

		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0)
			return -1;
		b += w;
		n -= w;
	}
	return 0;
}

/*
 * Next reply token within timeout_ms: a CR-terminated line (without CR) or
 * BEL on its own. Returns its length (0 = bare CR = OK), -1 on timeout.
 */
static int read_token(char *out, size_t size, uint64_t deadline)
{
	for (;;) {
		for (size_t i = 0; i < rx_len; i++) {
			if (rx[i] != '\r' && rx[i] != '\a')
				continue;
			size_t n = rx[i] == '\a' ? 1 : i, used = i + 1;

			if (rx[i] == '\a') {
				/* BEL: drop the partial line before it */
				memcpy(out, BEL, 2);
			} else {
				if (n >= size)
					n = size - 1;
				memcpy(out, rx, n);
				out[n] = 0;
			}
			memmove(rx, rx + used, rx_len - used);
			rx_len -= used;
			return (int)n;
		}
		if (rx_len == sizeof(rx))	/* no line end in 1 KiB: noise */
			rx_len = 0;

		uint64_t now = now_ms();
		struct pollfd p = { fd, POLLIN, 0 };

		if (now >= deadline || poll(&p, 1, (int)(deadline - now)) <= 0)
			return -1;
		ssize_t r = read(fd, rx + rx_len, sizeof(rx) - rx_len);

		if (r > 0)
			rx_len += r;
		else if (r < 0 && errno != EINTR && errno != EAGAIN)
			return -1;
	}
}

/* reply token, skipping SLCAN frame records (t T r R) */
static int read_reply(char *out, size_t size, unsigned timeout_ms)
{
	uint64_t deadline = now_ms() + timeout_ms;
	int n;

	while ((n = read_token(out, size, deadline)) > 0 && strchr("tTrR", out[0]))
		;
	return n;
}

static int command(const char *cmd, char *reply, size_t size, unsigned timeout_ms)
{
	char line[32];
	int n = snprintf(line, sizeof(line), "%s\r", cmd);

	if (send_bytes(line, n))
		return -1;
	return read_reply(reply, size, timeout_ms);
}

struct info {
	char slot, state, sha[65];
};

static int get_info(struct info *i)
{
	char r[128];

	if (command("UI", r, sizeof(r), 1000) < 0)
		return -1;
	if (!strcmp(r, BEL)) {
		fprintf(stderr, "can-fw: adapter firmware has no UART update (flash it once over USB)\n");
		return -2;
	}
	if (sscanf(r, "UI%c,%c,%64[0-9a-f]", &i->slot, &i->state, i->sha) != 3 || strlen(i->sha) != 64)
		return -1;
	return 0;
}

static uint32_t crc32(const uint8_t *p, size_t n)
{
	uint32_t c = 0xFFFFFFFF;

	while (n--) {
		c ^= *p++;
		for (int k = 0; k < 8; k++)
			c = (c >> 1) ^ (0xEDB88320 & (0 - (c & 1)));
	}
	return ~c;
}

struct image {
	uint8_t *data;
	size_t size;
	char id[65];	/* last 32 bytes (SHA-256 appended by the build), hex */
};

static int load_image(const char *path, struct image *img)
{
	FILE *f = fopen(path, "rb");
	struct stat st;

	if (!f || fstat(fileno(f), &st)) {
		fprintf(stderr, "can-fw: %s: %s\n", path, strerror(errno));
		return -1;
	}
	img->size = st.st_size;
	img->data = malloc(img->size ? img->size : 1);
	if (!img->data || fread(img->data, 1, img->size, f) != img->size) {
		fprintf(stderr, "can-fw: %s: read failed\n", path);
		fclose(f);
		return -1;
	}
	fclose(f);
	if (img->size <= 32 || img->size > MAX_IMAGE || img->data[0] != 0xE9) {
		fprintf(stderr, "can-fw: %s: not an ESP32 application image\n", path);
		return -1;
	}
	for (int i = 0; i < 32; i++)
		sprintf(img->id + 2 * i, "%02x", img->data[img->size - 32 + i]);
	return 0;
}

static int send_frame(const struct image *img, unsigned seq)
{
	size_t off = (size_t)seq * CHUNK, len = img->size - off < CHUNK ? img->size - off : CHUNK;
	uint8_t f[5 + CHUNK + 4];
	uint32_t crc;

	f[0] = 0xA5;
	f[1] = seq;
	f[2] = seq >> 8;
	f[3] = len;
	f[4] = len >> 8;
	memcpy(f + 5, img->data + off, len);
	crc = crc32(f + 1, 4 + len);
	for (int i = 0; i < 4; i++)
		f[5 + len + i] = crc >> (8 * i);
	return send_bytes(f, 9 + len);
}

/* binary transfer after UB; 0 when the adapter answered UD */
static int transfer(const struct image *img)
{
	unsigned next = 0, chunks = (img->size + CHUNK - 1) / CHUNK, timeouts = 0, shown = 0;
	char r[64];

	snprintf(r, sizeof(r), "UB%zu", img->size);
	flush_input();
	if (command(r, r, sizeof(r), 1000) != 0) {
		fprintf(stderr, "can-fw: transfer refused (%s)\n", strcmp(r, BEL) ? "no reply" : "BEL");
		return -1;
	}
	while (timeouts < 10) {
		if (next >= chunks || send_frame(img, next))
			return -1;
		if (read_reply(r, sizeof(r), 1000) < 0) {
			timeouts++;
			continue;
		}
		timeouts = 0;
		if (!strcmp(r, "UD")) {
			fprintf(stderr, "\rcan-fw: %zu bytes sent, image verified\n", img->size);
			return 0;
		}
		if (!strncmp(r, "UF", 2)) {
			fprintf(stderr, "\ncan-fw: transfer failed: %s\n",
				r[2] == 'W' ? "flash write" : r[2] == 'V' ? "image verification" :
				r[2] == 'T' ? "adapter timeout" : r);
			return -1;
		}
		if (!strncmp(r, "UK", 2) && strlen(r) == 6)
			next = strtoul(r + 2, NULL, 16);
		if (next * 100 / chunks >= shown + 10 || next == chunks) {
			shown = next * 100 / chunks;
			fprintf(stderr, "\rcan-fw: %u%%", shown);
		}
	}
	fprintf(stderr, "\ncan-fw: no reply from the adapter\n");
	return -1;
}

/* the new image's command path, version reply and SLCAN/gear output work */
static int healthy(void)
{
	uint64_t deadline;
	char r[128];

	if (command("V", r, sizeof(r), 1000) < 1 || r[0] != 'V')
		return 0;
	deadline = now_ms() + 1500;	/* gear record every 200 ms */
	while (read_token(r, sizeof(r), deadline) >= 0)
		if (!strncmp(r, "t1D21", 5))
			return 1;
	return 0;
}

/* pending image: confirm it when it is `id` and healthy, else reject it */
static int settle(const struct info *i, const char *id)
{
	char r[16];

	if (!strcmp(i->sha, id) && healthy()) {
		if (command("UC", r, sizeof(r), 1000) == 0) {
			fprintf(stderr, "can-fw: new firmware confirmed (slot %c)\n", i->slot);
			return 0;
		}
		fprintf(stderr, "can-fw: confirm failed\n");
		return -1;
	}
	fprintf(stderr, "can-fw: rejecting pending image %.12s, back to the previous one\n", i->sha);
	command("UX", r, sizeof(r), 1000);
	return -1;
}

static int update(const struct image *img, const struct info *before)
{
	struct info now;
	uint64_t deadline;

	fprintf(stderr, "can-fw: updating %.12s -> %.12s (%zu bytes)\n", before->sha, img->id, img->size);
	if (transfer(img))
		return -1;
	sleep_ms(2000);	/* adapter reboots into the new image */
	deadline = now_ms() + 15000;
	for (;;) {
		flush_input();
		if (get_info(&now) == 0)
			break;
		if (now_ms() >= deadline) {
			fprintf(stderr, "can-fw: no answer after the reboot; the adapter rolls back itself\n");
			return -1;
		}
		sleep_ms(500);
	}
	if (now.state == 'P' && !strcmp(now.sha, img->id))
		return settle(&now, img->id);
	fprintf(stderr, "can-fw: the new image did not start (running %.12s, state %c): rolled back\n",
		now.sha, now.state);
	return -1;
}

int main(int argc, char **argv)
{
	int baud = 750000, opt, ret, file;
	struct image img = { 0 };
	struct info info;
	const char *cmd;

	while ((opt = getopt(argc, argv, "b:")) != -1) {
		if (opt != 'b')
			goto usage;
		baud = atoi(optarg);
	}
	if (argc - optind < 2 || baud <= 0)
		goto usage;
	cmd = argv[optind + 1];
	file = strcmp(cmd, "info") != 0;	/* update and sync take FILE */
	if ((file && strcmp(cmd, "update") && strcmp(cmd, "sync")) || argc - optind != 2 + file)
		goto usage;
	if (file && load_image(argv[optind + 2], &img))
		return 1;
	if (open_tty(argv[optind], baud))
		return 1;
	flush_input();
	ret = get_info(&info);
	if (ret == -1)
		fprintf(stderr, "can-fw: no valid UI reply from the adapter\n");
	if (ret)
		return 1;

	if (!strcmp(cmd, "info")) {
		printf("slot=%c\nstate=%c\nimage=%s\n", info.slot, info.state, info.sha);
		return 0;
	}
	if (info.state == 'P')	/* service start rule; update refuses UB while pending */
		return settle(&info, img.id) ? 1 : 0;
	if (!strcmp(cmd, "sync") && !strcmp(info.sha, img.id))
		return 0;	/* up to date */
	return update(&img, &info) ? 1 : 0;
usage:
	fprintf(stderr, "usage: can-fw [-b BAUD] TTY info|update FILE|sync FILE\n");
	return 2;
}
