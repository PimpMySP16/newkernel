// SPDX-License-Identifier: GPL-2.0-only
/* See touch-strip.h and README.md. Built with -D_GNU_SOURCE. */
#include "touch-strip.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/gpio.h>
#include <linux/spi/spidev.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define MS 1000000ll
#define SIGNAL_CHIP "20a8000.gpio"	/* GPIO4 */
#define SIGNAL_LINE 28

enum {
	POWER = 0x00, CALIBRATION = 0x02, SIGNAL_ON = 0x07, LOW = 0x08, HIGH = 0x09, COMPLETE = 0x0a, RESULT = 0x0b, ID = 0x17,
	PADS = 8, LAST_PAD_DONE = 0x80,
};

/* The results in the order in which the next scan replaces them, then what each pad reads without a finger */
static const uint16_t pad_registers[2 * PADS] = {
	RESULT, RESULT + 1, RESULT + 2, RESULT + 3, RESULT + 4, RESULT + 5, RESULT + 6, RESULT + 7,
	0xf1, 0x115, 0x139, 0x15d, 0x181, 0x1a5, 0x1c9, 0x1ed,
};

static int64_t now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000 * MS + t.tv_nsec;
}

/* One 32-bit word for each register, a command and its data. The select has to rise after each word. */
static int transfer(struct touch_strip *s, const uint32_t *tx, uint32_t *rx, int words)
{
	struct spi_ioc_transfer t = {
		.tx_buf = (uintptr_t)tx, .rx_buf = (uintptr_t)rx, .len = 4 * words, .speed_hz = 1500000, .bits_per_word = 32,
	};
	int n = ioctl(s->spi, SPI_IOC_MESSAGE(1), &t);

	return n == 4 * words ? 0 : n < 0 ? -errno : -EIO;
}

static int read_registers(struct touch_strip *s, const uint16_t *registers, uint16_t *values, int n)
{
	uint32_t tx[2 * PADS] = { 0 }, rx[2 * PADS];
	int i, err;

	for (i = 0; i < n; i++)
		tx[i] = (0xe400u | registers[i]) << 16;
	err = transfer(s, tx, rx, n);
	for (i = 0; !err && i < n; i++)
		values[i] = rx[i];
	return err;
}

/* Stock's arithmetic, so that positions and flags stay what they were. */
static uint16_t slider(uint16_t status, uint16_t touched, const uint16_t *pads)
{
	int32_t up = 0, down = 0, sum, position, i;

	if (!touched)
		return status & 0x03ff;
	status = (status & 0x03ff) | TOUCH_STRIP_CONTACT;
	if (__builtin_popcount(touched) >= 4)
		status |= TOUCH_STRIP_BIG;
	if (touched & (touched + (touched & -touched)))
		return status | TOUCH_STRIP_TWO;
	for (i = 0; i < PADS; i++) {
		int32_t v = abs(pads[i] - pads[PADS + i]);

		up += v * (i ? 30 * i : 1);
		down += v * (i < PADS - 1 ? 30 * (PADS - 1 - i) : 1);
	}
	sum = up + down;
	if (!sum)
		position = 0;
	else if (sum <= 0xfffff)
		position = ((up - down) * 1024 / sum * 100 >> 10) + 70;
	else
		position = ((up - down) / (sum >> 10) * 100 >> 10) + 70;
	position = position < 0 ? 0 : position * 868 >> 10;
	return (status & ~0x03ff) | (position > 127 ? 127 : position);
}

/* Pads that stay below their idle value: the chip has learnt that value under a finger, for example. As stock does. */
static int calibrate(struct touch_strip *s)
{
	const uint16_t reg = CALIBRATION;
	uint16_t value;
	uint32_t tx, rx;
	int err = read_registers(s, &reg, &value, 1);

	if (err)
		return err;
	tx = (0xe000u | CALIBRATION) << 16 | value | 0x4000;
	s->settling = 3;
	return transfer(s, &tx, &rx, 1);
}

/* Look at one finished scan. 1: s->status is new. */
static int scan(struct touch_strip *s, uint16_t low, uint16_t high)
{
	uint16_t pads[2 * PADS], status;
	int stays_low = low && s->low[0] && s->low[1], untouched = !high && !s->high[0] && !s->high[1], err = 0;

	s->low[1] = s->low[0];
	s->low[0] = low;
	s->high[1] = s->high[0];
	s->high[0] = high;
	if (s->settling) {
		if (!--s->settling)
			s->status = TOUCH_STRIP_POSITION;
		return 0;
	}
	if (stays_low)
		return untouched ? calibrate(s) : 0;
	if (high)
		err = read_registers(s, pad_registers, pads, 2 * PADS);
	if (err)
		return err;
	status = slider(s->status, high, pads);
	if (status == s->status)
		return 0;
	s->status = status;
	return 1;
}

int touch_strip_read(struct touch_strip *s, struct touch_strip_report *report, int timeout_ms)
{
	/* COMPLETE first: a scan that ends during this read then sets it again, and its pads are not missed */
	static const uint16_t state[] = { COMPLETE, LOW, HIGH };
	struct pollfd p = { .fd = s->signal, .events = POLLIN };
	struct gpio_v2_line_event events[4];
	int64_t t = now(), due = s->read_ns + s->wait_ns, end = 0;
	uint16_t v[3];
	int err;

	/*
	 * The signal is a falling edge, and the line stays low until COMPLETE has been read. So a scan that nobody
	 * read, or a read that failed, would be the last signal. Look at the chip after wait_ns without one.
	 */
	if (t < due) {
		struct timespec ts = { .tv_nsec = due - t < timeout_ms * MS ? due - t : timeout_ms * MS };
		int n = ppoll(&p, 1, &ts, NULL);

		if (n < 0)
			return errno == EINTR ? 0 : -errno;
		if (n) {
			n = read(s->signal, events, sizeof(events));
			if (n < (int)sizeof(events[0]))
				return n < 0 ? -errno : -EIO;
			end = events[n / sizeof(events[0]) - 1].timestamp_ns;
		}
		t = now();
		if (!end && t < due)
			return 0;
	}
	s->read_ns = t;
	err = read_registers(s, state, v, 3);
	if (err)
		return err;
	if (v[0] == 0xffff)	/* nothing drives the line */
		return -EIO;
	if (!(v[0] & LAST_PAD_DONE))
		return t - s->scan_ns > 1000 * MS ? -ETIMEDOUT : 0;
	s->scan_ns = t;
	s->scans++;
	s->unsignalled += !end;
	err = scan(s, v[1] & 0xff, v[2] & 0xff);
	if (err > 0) {
		report->time_ns = end ? end : t;
		report->status = s->status;
	}
	return err;
}

static int signal_line(void)
{
	struct gpio_v2_line_request request = {
		.offsets = { SIGNAL_LINE }, .num_lines = 1, .consumer = "touch-strip",
		.config.flags = GPIO_V2_LINE_FLAG_INPUT | GPIO_V2_LINE_FLAG_EDGE_FALLING,
	};
	struct gpiochip_info info;
	char path[32];
	int i, fd, err = -ENODEV;

	for (i = 0; i < 16; i++) {
		snprintf(path, sizeof(path), "/dev/gpiochip%d", i);
		fd = open(path, O_RDONLY | O_CLOEXEC);
		if (fd < 0)
			continue;
		if (!ioctl(fd, GPIO_GET_CHIPINFO_IOCTL, &info) && !strcmp(info.label, SIGNAL_CHIP)) {
			err = ioctl(fd, GPIO_V2_GET_LINE_IOCTL, &request) < 0 ? -errno : request.fd;
			i = 16;
		}
		close(fd);
	}
	return err;
}

int touch_strip_open(struct touch_strip *s, const char *spidev)
{
	static const uint16_t setup[] = { ID, POWER, SIGNAL_ON };
	uint32_t mode = SPI_MODE_3 | SPI_CS_WORD;
	uint16_t v[3];
	int err;

	*s = (struct touch_strip){ .signal = -1, .wait_ns = 10 * MS, .scan_ns = now(), .status = TOUCH_STRIP_POSITION };
	s->spi = open(spidev, O_RDWR | O_CLOEXEC);
	if (s->spi < 0)
		return -errno;
	err = ioctl(s->spi, SPI_IOC_WR_MODE32, &mode) < 0 ? -errno : read_registers(s, setup, v, 3);
	/* No reset and no setup here: that is for whoever starts the chip */
	if (!err && ((v[0] & 0xfff0) != 0x1470 || v[1] != 0x0270 || v[2] != LAST_PAD_DONE))
		err = -ENODEV;
	if (!err) {
		s->signal = signal_line();
		if (s->signal < 0)
			err = s->signal;
	}
	if (err)
		touch_strip_close(s);
	return err;
}

void touch_strip_close(struct touch_strip *s)
{
	if (s->spi >= 0)
		close(s->spi);
	if (s->signal >= 0)
		close(s->signal);
	s->spi = s->signal = -1;
}
