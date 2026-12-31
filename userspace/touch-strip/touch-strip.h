/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * The touch strip on Linux 6.12. Its chip, an AD7147, scans the eight pads every 6.1 ms and pulls its INT line low
 * after each scan. The reader sleeps until then. One thread uses a struct touch_strip.
 */
#ifndef TOUCH_STRIP_H
#define TOUCH_STRIP_H

#include <stdint.h>

/* The status is the word with which stock's /dev/cdc_spi2.0 begins a report. */
#define TOUCH_STRIP_CONTACT	0x8000
#define TOUCH_STRIP_BIG		0x0800	/* four pads or more */
#define TOUCH_STRIP_TWO		0x0400	/* pads with a gap between them: the position is an older one */
#define TOUCH_STRIP_POSITION	0x007f	/* 0 is the upper end. Stays after a lift */

struct touch_strip_report {
	/* CLOCK_MONOTONIC: end of the scan (the first one after the last look). Without a signal, the time of the look */
	int64_t time_ns;
	uint16_t status;
};

struct touch_strip {
	int spi, signal;
	int64_t wait_ns;		/* longest time between two looks at the chip */
	int64_t read_ns, scan_ns;	/* last look at the chip, last scan */
	uint16_t status, low[2], high[2];	/* pads below and above their limits in the last two scans */
	uint16_t idle[8];		/* what the pads read without a finger */
	int idle_due, idle_fresh;	/* to be read before the next wait, read since the last look */
	int settling;			/* scans to ignore after a calibration */
	unsigned int scans, unsignalled;	/* of these, found without the signal */
};

/* 0, or a negative error number. -ENODEV: no AD7147, or not set up as stock's kernel leaves it. */
int touch_strip_open(struct touch_strip *s, const char *spidev);

/*
 * Sleep until the next scan, for at most timeout_ms (negative: no limit), and read it. 1: the status has changed, see
 * *report. 0: it has not, or the time is over. Negative: an error number. -ETIMEDOUT: no scan for a second, or a transfer
 * that did not end, so a contact may have ended.
 */
int touch_strip_read(struct touch_strip *s, struct touch_strip_report *report, int timeout_ms);

void touch_strip_close(struct touch_strip *s);

#endif
