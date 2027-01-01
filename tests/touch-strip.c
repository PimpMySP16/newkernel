// SPDX-License-Identifier: GPL-2.0-only
/*
 * userspace/touch-strip against a model of the AD7147, of its INT line and of spidev, in virtual time.
 * Run by test_touch_strip.py, one case per run.
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/gpio.h>
#include <linux/spi/spidev.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { printf("%s:%d: %s (at %.3f ms)\n", __FILE__, __LINE__, #x, clock_ns / 1e6); exit(1); } } while (0)
#define PAD_NS 768000ll
#define SCAN_NS (8 * PAD_NS)
#define WORD_NS 22000
#define WAKE_NS 90000	/* until a woken thread runs */
#define REACH 200000	/* longer than that and a look at the chip's state take */

enum { SPI_FD = 100, LINE_FD, CHIP_FD };	/* CHIP_FD + n: /dev/gpiochipN */

static int64_t clock_ns = 5000000000ll, next_pad_ns;
static struct {
	uint16_t reg[0x400], over, under;
	int pad, line_low, stopped, absent;
	int64_t ended, touched;		/* the last scan, and the first one with a finger */
	int64_t fell;			/* the scan that pulled the line low */
	int scan, result_scan[8], looked;	/* looked: the last scan before COMPLETE was read */
	/* faults */
	int lose_edge, no_edges, keep_low, line_busy, glitch, interrupt;
	int fail, cut;			/* the next transfer fails, all are a word short */
	/* what the reader did */
	int looks, words, writes, slept, mixed, spi_open, line_open;	/* words: since COMPLETE was read */
	uint32_t mode;
	uint16_t written;
} chip;
static int64_t edges[16];
static int queued;
static int finger[8];	/* what each pad reads above (or below) its idle value */

static const uint16_t idle_register[8] = { 0xf1, 0x115, 0x139, 0x15d, 0x181, 0x1a5, 0x1c9, 0x1ed };

static void run_to(int64_t t)
{
	while (next_pad_ns <= t) {
		int k = chip.pad, idle = chip.reg[idle_register[k]];

		next_pad_ns += PAD_NS;
		chip.pad = (k + 1) % 8;
		if (chip.stopped)
			continue;
		chip.reg[0x0b + k] = 30000 + 100 * k + finger[k];
		chip.result_scan[k] = chip.scan;
		chip.over = (chip.over & ~(1 << k)) | (chip.reg[0x0b + k] > idle + 300) << k;
		chip.under = (chip.under & ~(1 << k)) | (chip.reg[0x0b + k] < idle - 300) << k;
		chip.reg[0x09] |= chip.over;
		chip.reg[0x08] |= chip.under;
		if (k < 7)
			continue;
		chip.ended = next_pad_ns - PAD_NS;
		chip.scan++;
		chip.touched = !chip.over ? 0 : chip.touched ? chip.touched : chip.ended;
		if (chip.reg[2] & 0x4000) {
			for (k = 0; k < 8; k++)
				chip.reg[idle_register[k]] = chip.reg[0x0b + k];
			chip.reg[2] &= ~0x4000;
		}
		chip.reg[0x0a] |= chip.reg[7] & 0x80;
		if (chip.line_low || chip.no_edges)
			continue;
		chip.line_low = 1;
		chip.fell = chip.ended;
		if (chip.lose_edge && chip.scan % chip.lose_edge == 0)
			continue;
		if (chip.line_open && chip.glitch && queued < 16)
			edges[queued++] = chip.ended - 5000;
		if (chip.line_open && queued < 16)
			edges[queued++] = chip.ended;
	}
	clock_ns = t;
}

static uint16_t chip_read(int reg)
{
	uint16_t v = chip.reg[reg];

	if (reg == 0x08)
		chip.reg[reg] = chip.under;
	if (reg == 0x09)
		chip.reg[reg] = chip.over;
	if (reg == 0x0a) {
		chip.looks++;
		chip.words = 0;
		chip.looked = chip.scan;
		chip.reg[reg] = 0;
		if (!chip.keep_low || chip.looks % chip.keep_low)
			chip.line_low = 0;
	}
	chip.words++;
	if (reg >= 0x0b && reg < 0x13)
		chip.mixed += chip.result_scan[reg - 0x0b] != chip.scan - 1;
	return v;
}

static int fake_open(const char *path, int flags, ...)
{
	CHECK(flags & O_CLOEXEC);
	if (!strncmp(path, "/dev/gpiochip", 13) && atoi(path + 13) < 7)
		return CHIP_FD + atoi(path + 13);
	if (strcmp(path, "/dev/spidev2.0")) {
		errno = ENOENT;
		return -1;
	}
	chip.spi_open++;
	return SPI_FD;
}

static int fake_close(int fd)
{
	if (fd == SPI_FD)
		chip.spi_open--;
	if (fd == LINE_FD)
		chip.line_open--;
	return 0;
}

static int fake_ioctl(int fd, unsigned long request, void *arg)
{
	struct spi_ioc_transfer *t = arg;
	unsigned int i;

	if (request == SPI_IOC_WR_MODE32) {
		chip.mode = *(uint32_t *)arg;
	} else if (request == SPI_IOC_MESSAGE(1)) {
		CHECK(fd == SPI_FD && chip.mode == (SPI_MODE_3 | SPI_CS_WORD));
		CHECK(t->speed_hz == 1500000 && t->bits_per_word == 32 && t->len && t->len % 4 == 0 && !t->cs_change);
		if (chip.fail) {
			chip.fail = 0;
			errno = ENXIO;
			return -1;
		}
		for (i = 0; i < t->len / 4; i++) {
			uint32_t tx = ((uint32_t *)(uintptr_t)t->tx_buf)[i], *rx = (uint32_t *)(uintptr_t)t->rx_buf + i;

			CHECK(tx >> 27 == 0x1c);
			run_to(clock_ns + WORD_NS / 2);
			*rx = 0;
			if (chip.absent) {
				*rx = 0xffffffff;
			} else if (tx & 0x04000000) {
				CHECK((tx & 0xffff) == 0);
				*rx = chip_read(tx >> 16 & 0x3ff);
			} else {
				CHECK((tx >> 16 & 0x3ff) == 2);	/* nothing but the calibration is ever written */
				chip.writes++;
				chip.reg[2] = chip.written = tx;
			}
			run_to(clock_ns + WORD_NS / 2);
		}
		return t->len - 4 * chip.cut;
	} else if (request == GPIO_GET_CHIPINFO_IOCTL) {
		struct gpiochip_info *info = arg;

		snprintf(info->label, sizeof(info->label), fd == CHIP_FD + 3 ? "20a8000.gpio" : "20%x000.gpio", 0x9c + fd);
	} else if (request == GPIO_V2_GET_LINE_IOCTL) {
		struct gpio_v2_line_request *r = arg;

		CHECK(fd == CHIP_FD + 3 && r->num_lines == 1 && r->offsets[0] == 28);
		CHECK(r->config.flags == (GPIO_V2_LINE_FLAG_INPUT | GPIO_V2_LINE_FLAG_EDGE_FALLING));
		if (chip.line_busy) {
			errno = EBUSY;
			return -1;
		}
		chip.line_open++;
		r->fd = LINE_FD;
	} else {
		CHECK(!"known ioctl");
	}
	return 0;
}

static int fake_ppoll(struct pollfd *p, int n, const struct timespec *wait, void *mask)
{
	int64_t end = clock_ns + wait->tv_sec * 1000000000ll + wait->tv_nsec;

	CHECK(n == 1 && !mask && p->events == POLLIN && (p->fd == LINE_FD || p->fd == -1));
	CHECK(wait->tv_sec >= 0 && wait->tv_nsec >= 0 && wait->tv_nsec < 1000000000);
	chip.slept += end > clock_ns;
	if (chip.interrupt) {
		errno = EINTR;
		return -1;
	}
	while (p->fd == LINE_FD && !queued && next_pad_ns <= end)
		run_to(next_pad_ns);
	if (p->fd == LINE_FD && queued) {
		run_to(clock_ns + WAKE_NS);
		p->revents = POLLIN;
		return 1;
	}
	run_to(end > clock_ns ? end : clock_ns);
	return 0;
}

static ssize_t fake_read(int fd, void *buf, size_t size)
{
	struct gpio_v2_line_event *e = buf;
	int i, n = size / sizeof(*e);

	CHECK(fd == LINE_FD && queued);	/* it would block */
	n = n < queued ? n : queued;
	for (i = 0; i < n; i++)
		e[i] = (struct gpio_v2_line_event){ .timestamp_ns = edges[i], .id = GPIO_V2_LINE_EVENT_FALLING_EDGE, .offset = 28 };
	memmove(edges, edges + n, (queued - n) * sizeof(edges[0]));
	queued -= n;
	return n * sizeof(*e);
}

static int fake_clock_gettime(clockid_t id, struct timespec *t)
{
	CHECK(id == CLOCK_MONOTONIC);
	t->tv_sec = clock_ns / 1000000000;
	t->tv_nsec = clock_ns % 1000000000;
	return 0;
}

#define open fake_open
#define close fake_close
#define ioctl fake_ioctl
#define ppoll fake_ppoll
#define read fake_read
#define clock_gettime fake_clock_gettime
#include "../userspace/touch-strip/touch-strip.c"
#undef open
#undef close
#undef ioctl
#undef ppoll
#undef read
#undef clock_gettime

static struct touch_strip s;
static struct touch_strip_report r;

static void start(void)
{
	int k;

	next_pad_ns = clock_ns + PAD_NS;
	chip.reg[0x00] = 0x0270;
	chip.reg[0x02] = 0x32f2;
	chip.reg[0x07] = 0x0080;
	chip.reg[0x17] = 0x1471;
	for (k = 0; k < 8; k++)
		chip.reg[idle_register[k]] = chip.reg[0x0b + k] = 30000 + 100 * k;
	run_to(clock_ns + 3 * SCAN_NS);	/* stock has left it running, with INT low */
	CHECK(chip.line_low);
}

static void begin(void)
{
	start();
	CHECK(touch_strip_open(&s, "/dev/spidev2.0") == 0);
	CHECK(touch_strip_read(&s, &r, 100) == 0);	/* reads at once, which lets INT rise */
	CHECK(!chip.line_low && !chip.slept && s.scans == 1 && s.unsignalled == 1);
}

static void touch(int pad, int value)
{
	memset(finger, 0, sizeof(finger));
	if (value) {
		finger[pad] = value;
		if (pad)
			finger[pad - 1] = value / 3;
		if (pad < 7)
			finger[pad + 1] = value / 3;
	}
}

/* Read until the status changes. */
static int changed(int scans)
{
	int n;

	while (scans--) {
		n = touch_strip_read(&s, &r, 100);
		CHECK(n >= 0);
		if (n)
			return 1;
	}
	return 0;
}

static void check_arithmetic(void)
{
	/* what stock's published code answers, fed with the same registers */
	static const struct { uint16_t before, touched; int v[8]; uint16_t status; } known[] = {
		{ 0x007f, 0x01, { 1500, 200, 0, 5, 3, 0, 4, 2 }, 0x8000 },
		{ 0x8000, 0x03, { 900, 1100, 90, 3, 0, 6, 2, 1 }, 0x8000 },
		{ 0x8000, 0x0c, { 2, 40, 1300, 1250, 60, 0, 3, 5 }, 0x8022 },
		{ 0x8022, 0x18, { 0, 3, 210, 1800, 1700, 180, 4, 0 }, 0x803a },
		{ 0x803a, 0x60, { 5, 0, 2, 1, 160, 1400, 900, 30 }, 0x8066 },
		{ 0x8066, 0x80, { 1, 4, 0, 2, 0, 9, 350, 1900 }, 0x807f },
		{ 0x807f, 0x10, { -6, 3, -2, 5, 310, -4, 1, 0 }, 0x8044 },
		{ 0x8044, 0x3c, { 0, 80, 900, 1600, 1700, 1000, 70, 2 }, 0x883b },
		{ 0x883b, 0x22, { 100, 1200, 90, 3, 120, 1300, 110, 0 }, 0x843b },
		{ 0x843b, 0xe7, { 900, 1500, 800, 60, 50, 700, 1600, 1000 }, 0x8c3b },
		{ 0x8c3b, 0xff, { 9000, 9500, 9800, 9900, 9900, 9700, 9400, 9000 }, 0x883a },
		{ 0x883a, 0x40, { 0, 0, 0, 0, 0, 90, 20000, 400 }, 0x8077 },
		{ 0x8077, 0x08, { 0, 0, 0, 0, 0, 0, 0, 0 }, 0x8000 },
		{ 0x8000, 0x00, { 3, 1, 4, 1, 5, 2, 6, 5 }, 0x0000 },
	};
	unsigned int i, k;

	for (i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
		uint16_t pads[8], idle[8], status;

		for (k = 0; k < 8; k++) {
			pads[k] = 30000 + known[i].v[k];
			idle[k] = 30000;
		}
		status = slider(known[i].before, known[i].touched, pads, idle);
		if (status != known[i].status)
			printf("case %u: 0x%04x, stock 0x%04x\n", i, status, known[i].status);
		CHECK(status == known[i].status);
	}
}

static void check_signal(void)
{
	int i, scan, looks;

	begin();
	scan = chip.scan;
	looks = chip.looks;
	for (i = 0; i < 1000; i++) {
		CHECK(touch_strip_read(&s, &r, 100) == 0);
		CHECK(clock_ns - chip.ended < REACH);	/* right after the scan */
	}
	CHECK(chip.scan - scan == 1000 && chip.looks - looks == 1000 && chip.slept == 1000);
	CHECK(s.unsignalled == 1 && chip.writes == 0);
	for (i = 0; i < 200; i++) {
		/* the contact, a move and the lift, each at another point of the scan */
		run_to(clock_ns + i * 31000);
		touch(2, 1500);
		CHECK(changed(2) && (r.status & TOUCH_STRIP_CONTACT) && r.time_ns == chip.ended && clock_ns > r.time_ns);
		changed(1);	/* a finger that came during a scan */
		CHECK(s.status == (TOUCH_STRIP_CONTACT | 0x16));
		touch(6, 1500);
		CHECK(changed(2) && r.time_ns == chip.ended);
		changed(1);
		CHECK(s.status == (TOUCH_STRIP_CONTACT | 0x77));
		touch(0, 0);
		while (s.status & TOUCH_STRIP_CONTACT)
			CHECK(changed(3) && r.time_ns == chip.ended);
		CHECK((r.status & ~TOUCH_STRIP_POSITION) == 0);
	}
	CHECK(chip.mixed == 0 && s.unsignalled == 1 && chip.writes == 0);
}

static void check_late(void)
{
	int i, looks, scan;
	int64_t t;

	begin();
	for (i = 1; i < 3000; i++) {
		run_to(clock_ns + i * 10007ll);	/* the thread did not get its core, for up to 30 ms */
		t = clock_ns;
		CHECK(touch_strip_read(&s, &r, 100) == 0);
		CHECK(chip.ended <= t || clock_ns - chip.ended < REACH);
		CHECK(clock_ns - t < SCAN_NS + REACH);
		t = clock_ns;
		CHECK(touch_strip_read(&s, &r, 100) == 0);
		CHECK(clock_ns - t < 10 * MS + REACH);
	}
	/* The signal waits for a late reader: its report has the time of the scan, and the next read sleeps again */
	s.unsignalled = 0;
	for (i = 1; i < 300; i++) {
		touch(3, i % 2 ? 1500 : 0);
		run_to(clock_ns + 2 * SCAN_NS + i * 100003ll);
		t = chip.fell;
		looks = chip.looks;
		if (touch_strip_read(&s, &r, 100))
			CHECK(r.time_ns == t);
		CHECK(chip.looks == looks + 1);
		scan = chip.looked;
		CHECK(touch_strip_read(&s, &r, 100) >= 0 && chip.looks == looks + 2 && chip.looked == scan + 1);
		changed(2);
	}
	CHECK(s.unsignalled == 0);
	chip.glitch = 1;	/* two signals: the last one is that of the scan */
	touch(5, 1500);
	CHECK(changed(4) && r.time_ns == chip.fell);
}

/* The line does not fall, or stays low: the next look comes 10 ms after the last one. */
static void check_faults(void)
{
	int fault, i;
	int64_t t;

	begin();
	for (fault = 0; fault < 3; fault++) {
		chip.lose_edge = fault == 0 ? 7 : 0;
		chip.keep_low = fault == 1 ? 5 : 0;
		chip.no_edges = fault == 2;
		for (i = 0; i < 2000; i++) {
			unsigned int scans = s.scans;

			t = s.read_ns;
			CHECK(touch_strip_read(&s, &r, 100) == 0);
			CHECK(s.scans == scans + 1 && s.read_ns - t <= 10 * MS);
		}
		touch(3, 1500);
		CHECK(changed(3) && (r.status & TOUCH_STRIP_CONTACT));
		touch(0, 0);
		while (s.status & TOUCH_STRIP_CONTACT)
			CHECK(changed(4));
		CHECK(s.unsignalled > 100);
		s.unsignalled = 0;
	}
	chip.no_edges = 0;
	for (i = 0; i < 100; i++)
		CHECK(touch_strip_read(&s, &r, 100) == 0);
	CHECK(s.unsignalled <= 1);	/* and back to the signal */
	CHECK(chip.writes == 0);
}

static void check_stopped(void)
{
	int64_t t;
	int n;

	begin();
	touch(3, 1500);
	CHECK(changed(3));
	t = chip.ended;
	chip.stopped = 1;
	while ((n = touch_strip_read(&s, &r, 100)) >= 0)
		CHECK(clock_ns - t < 1100 * MS);
	CHECK(n == -ETIMEDOUT && clock_ns - t > 1000 * MS && chip.writes == 0);
	chip.stopped = 0;
	touch(0, 0);
	while (s.status & TOUCH_STRIP_CONTACT)
		CHECK(changed(20));
	chip.absent = 1;
	while ((n = touch_strip_read(&s, &r, 100)) == 0)
		;
	CHECK(n == -EIO && chip.writes == 0);
	chip.absent = 0;
	chip.cut = 1;
	CHECK(touch_strip_read(&s, &r, 100) == -EIO);
	CHECK(touch_strip_open(&(struct touch_strip){ 0 }, "/dev/spidev2.0") == -EIO && chip.spi_open == 1);
	chip.cut = 0;
	chip.fail = 1;
	CHECK(touch_strip_read(&s, &r, 100) == -ENXIO);
	CHECK(touch_strip_read(&s, &r, 100) == 0);
	chip.absent = 1;
	touch_strip_close(&s);
	CHECK(!chip.spi_open && !chip.line_open);
	CHECK(touch_strip_open(&s, "/dev/spidev2.0") == -ENODEV && !chip.spi_open && !chip.line_open);
	chip.absent = 0;
	CHECK(touch_strip_open(&s, "/dev/spidev9.9") == -ENOENT);
	chip.line_busy = 1;
	CHECK(touch_strip_open(&s, "/dev/spidev2.0") == -EBUSY && !chip.spi_open && !chip.line_open);
	chip.line_busy = 0;
	chip.reg[0x07] = 0;	/* not set up: the reader must not do it */
	CHECK(touch_strip_open(&s, "/dev/spidev2.0") == -ENODEV && !chip.spi_open && chip.writes == 0);
}

static void check_calibration(void)
{
	int i;

	begin();
	for (i = 0; i < 8; i++)
		finger[i] = -600;	/* learnt under a finger that is gone */
	for (i = 0; i < 2; i++)
		CHECK(touch_strip_read(&s, &r, 100) == 0 && chip.writes == 0);
	while (!chip.writes && i++ < 5)
		CHECK(touch_strip_read(&s, &r, 100) == 0);
	CHECK(chip.writes == 1 && chip.written == (0x32f2 | 0x4000));
	for (i = 0; i < 100; i++)
		CHECK(touch_strip_read(&s, &r, 100) == 0);
	CHECK(chip.writes == 1);
	finger[4] = 900;	/* the new idle value is used */
	CHECK(changed(2) && (r.status & TOUCH_STRIP_CONTACT));
	finger[1] = -1200;	/* a pad below its idle value, with a finger elsewhere */
	for (i = 0; i < 100; i++)
		CHECK(touch_strip_read(&s, &r, 100) >= 0);
	CHECK(chip.writes == 1 && (r.status & TOUCH_STRIP_CONTACT));
	finger[4] = -600;	/* nothing is reported while the pad stays low, so the lift comes after the calibration */
	finger[6] = 900;
	for (i = 0; i < 20; i++)
		CHECK(touch_strip_read(&s, &r, 100) == 0);
	CHECK(chip.writes == 1);
	finger[6] = -600;
	for (i = 0; i < 2; i++)
		CHECK(touch_strip_read(&s, &r, 100) == 0 && chip.writes == 1);
	CHECK(changed(8) && r.status == TOUCH_STRIP_POSITION && chip.writes == 2);
	CHECK(changed(100) == 0 && chip.writes == 2);
}

/* What the chip's registers mean now */
static uint16_t current(void)
{
	uint16_t idle[8];
	int k;

	for (k = 0; k < 8; k++)
		idle[k] = chip.reg[idle_register[k]];
	return slider(s.status, chip.over, chip.reg + 0x0b, idle);
}

/* The chip calibrates itself under the finger. */
static void other_idle_values(int i)
{
	int k;

	for (k = 0; k < 8; k++)
		chip.reg[idle_register[k]] = 30000 + 100 * k + (i * 37 + k * 71) % 280;
}

/* No report of a moving finger waits for the values without a finger, and those in use are from the last look. */
static void check_idle(void)
{
	int i, k, pad, scan;

	begin();
	for (i = 0; i < 1000; i++) {	/* a fifth of them without a fault */
		pad = 2 + i % 4;
		touch(pad, 3000);
		CHECK(changed(3) && chip.words == 3 + 16);	/* the contact */
		for (k = 0; k < 3; k++)
			CHECK(touch_strip_read(&s, &r, 100) >= 0);
		CHECK(s.status == current());
		touch(pad + 1, 3000);
		CHECK(changed(2) && chip.words == 3 + 8);
		CHECK(chip.mixed == 0);
		run_to(clock_ns + i * 7000);
		other_idle_values(i);
		if (i % 5 == 0) {	/* one transfer fails while they are read */
			chip.fail = 1;
			CHECK(touch_strip_read(&s, &r, 100) == -ENXIO);
		} else if (i % 5 == 1) {	/* nothing answers for a while */
			chip.absent = 1;
			CHECK(touch_strip_read(&s, &r, 100) == -EIO);
			chip.absent = 0;
		} else if (i % 5 == 2) {	/* pads below their limits: nothing is read for a while */
			finger[pad - 2] = -1500;
			for (k = 0; k < 6; k++)
				CHECK(touch_strip_read(&s, &r, 100) >= 0);
			other_idle_values(i + 500);
			finger[pad - 2] = 0;
		} else if (i % 5 == 3) {	/* the chip pauses */
			chip.stopped = 1;
			for (k = 0; k < 20; k++)
				CHECK(touch_strip_read(&s, &r, 100) >= 0);
			other_idle_values(i + 500);
			chip.stopped = 0;
		}
		for (scan = chip.looked; chip.looked < scan + 2;)
			CHECK(touch_strip_read(&s, &r, 100) >= 0);
		if (i % 5 == 2)	/* until the last of the low pads is forgotten */
			CHECK(touch_strip_read(&s, &r, 100) >= 0);
		CHECK(s.status == current());
		touch(0, 0);
		while (s.status & TOUCH_STRIP_CONTACT)
			CHECK(changed(3));
		chip.mixed = 0;		/* the reader was late on purpose */
	}
	CHECK(chip.writes == 0);
}

static void check_timeout(void)
{
	int64_t t;
	int looks, i;

	begin();
	looks = chip.looks;
	t = clock_ns;
	CHECK(touch_strip_read(&s, &r, 0) == 0 && clock_ns == t);
	CHECK(touch_strip_read(&s, &r, 2) == 0 && clock_ns == t + 2 * MS);
	CHECK(chip.looks == looks);
	CHECK(touch_strip_read(&s, &r, 100) == 0 && chip.looks == looks + 1);
	CHECK(touch_strip_read(&s, &r, -1) == 0 && chip.looks == looks + 2);	/* no limit, as for poll() */
	chip.interrupt = 1;
	CHECK(touch_strip_read(&s, &r, 100) == 0 && chip.looks == looks + 2);
	chip.interrupt = 0;
	/* without the line, wait_ns makes it a timed reader */
	touch_strip_close(&s);
	CHECK(touch_strip_open(&s, "/dev/spidev2.0") == 0);
	close(s.signal);
	s.signal = -1;
	s.wait_ns = 3 * MS;
	touch(2, 1500);
	CHECK(changed(6) && (r.status & TOUCH_STRIP_CONTACT));
	t = s.read_ns;
	CHECK(touch_strip_read(&s, &r, 100) >= 0 && s.read_ns == t + 3 * MS);
	s.wait_ns = 1500 * MS;
	t = s.read_ns;
	CHECK(touch_strip_read(&s, &r, 2000) >= 0 && s.read_ns == t + 1500 * MS);
	/* also when a scan ends while its state is being read */
	s.wait_ns = MS;
	for (i = 0; i < 1000; i++) {
		touch(0, 0);
		while (s.status & TOUCH_STRIP_CONTACT)
			CHECK(changed(30));
		run_to(clock_ns + SCAN_NS + i * 7000);
		finger[7] = 1500;	/* the last pad alone: its bit and COMPLETE come together */
		CHECK(changed(30) && (r.status & TOUCH_STRIP_CONTACT) && clock_ns - chip.touched < 2 * MS);
	}
}

int main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); } cases[] = {
		{ "arithmetic", check_arithmetic }, { "signal", check_signal }, { "late", check_late }, { "faults", check_faults },
		{ "stopped", check_stopped }, { "calibration", check_calibration }, { "idle", check_idle },
		{ "timeout", check_timeout },
	};
	unsigned int i;

	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
		if (argc == 2 && !strcmp(argv[1], cases[i].name)) {
			cases[i].run();
			printf("OK %s\n", argv[1]);
			return 0;
		}
	return 2;
}
