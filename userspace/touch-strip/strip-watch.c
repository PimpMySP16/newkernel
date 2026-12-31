// SPDX-License-Identifier: GPL-2.0-only
/* Read the touch strip on Linux 6.12 for some seconds, then print the reports and what reading cost. See README.md. */
#include "touch-strip.c"

#include <sched.h>
#include <sys/mman.h>
#include <sys/resource.h>

#define MOST 20000

static struct { int64_t time_ns, age_ns; uint16_t status; } reports[MOST];
static int64_t ages[MOST];

static int by_size(const void *a, const void *b)
{
	int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;

	return (x > y) - (x < y);
}

/*
 * The end of the last scan before a look at the chip, for a reader that does not wait for the signal. 0: not known.
 * The next scan can end while the pads are still being read. Its signal is kept for the next look.
 */
static int64_t last_signal(int line, int64_t look)
{
	static int64_t next;
	struct gpio_v2_line_event events[16];
	struct pollfd p = { .fd = line, .events = POLLIN };
	int64_t end = 0;

	if (next && next <= look) {
		end = next;
		next = 0;
	}
	while (line >= 0 && poll(&p, 1, 0) > 0) {
		int i, n = read(line, events, sizeof(events));

		if (n < (int)sizeof(events[0]))
			break;
		for (i = 0; i < n / (int)sizeof(events[0]); i++) {
			if ((int64_t)events[i].timestamp_ns <= look)
				end = events[i].timestamp_ns;
			else
				next = events[i].timestamp_ns;
		}
	}
	return end;
}

/*
 * Does the chip hold a pad's status until it is read? The datasheet leaves that open. If so, the second of two reads
 * shows a lift that the first does not show yet, and a reader that looks once per scan sees a lift late.
 */
static int latch(struct touch_strip *s, int64_t until)
{
	static const uint16_t twice[] = { COMPLETE, HIGH, HIGH };
	unsigned int lifts = 0, held = 0;
	uint16_t v[3], before = 0;

	while (now() < until) {
		struct pollfd p = { .fd = s->signal, .events = POLLIN };
		int err;

		poll(&p, 1, 10);
		last_signal(s->signal, now());
		err = read_registers(s, twice, v, 3);
		if (err)
			return err;
		v[1] &= 0xff;
		v[2] &= 0xff;
		if (before && !v[2]) {
			lifts++;
			held += v[1] != 0;
		}
		before = v[2];
	}
	printf("%u lifts, %u of them only in the second read\n", lifts, held);
	return 0;
}

int main(int argc, char **argv)
{
	const char *mode = argc > 1 ? argv[1] : "";
	int seconds = argc > 2 ? atoi(argv[2]) : 10, line = -1, n = 0, known = 0, i, err;
	struct sched_param priority = { .sched_priority = 65 };
	struct rusage a, b;
	struct touch_strip s;
	cpu_set_t core;
	int64_t start, took;

	if ((strcmp(mode, "signal") && strcmp(mode, "timed") && strcmp(mode, "blind") && strcmp(mode, "latch")) ||
	    seconds < 1 || seconds > 600) {
		fprintf(stderr, "strip-watch signal|timed|blind|latch [SECONDS]\n");
		return 2;
	}
	err = touch_strip_open(&s, "/dev/spidev2.0");
	if (err) {
		fprintf(stderr, "strip-watch: %s\n", strerror(-err));
		return 1;
	}
	if (!strcmp(mode, "timed") || !strcmp(mode, "blind")) {	/* every 3 ms, as stock */
		line = s.signal;
		s.signal = -1;
		s.wait_ns = 3 * MS;
	}
	if (!strcmp(mode, "blind")) {
		close(line);
		line = -1;
	}
	/* As the strip thread of an app */
	CPU_ZERO(&core);
	CPU_SET(2, &core);
	if (sched_setaffinity(0, sizeof(core), &core) || sched_setscheduler(0, SCHED_FIFO, &priority) || mlockall(MCL_CURRENT))
		perror("strip-watch: real-time priority");
	getrusage(RUSAGE_SELF, &a);
	start = now();
	if (!strcmp(mode, "latch"))
		err = latch(&s, start + seconds * 1000 * MS);
	else
		while (now() - start < seconds * 1000 * MS && n < MOST) {
			unsigned int unsignalled = s.unsignalled;
			struct touch_strip_report r;

			err = touch_strip_read(&s, &r, 100);
			if (err < 0)
				break;
			if (!err)
				continue;
			if (s.signal < 0)
				r.time_ns = last_signal(line, s.read_ns);
			else if (s.unsignalled != unsignalled)
				r.time_ns = 0;	/* nobody knows when that scan ended */
			reports[n].time_ns = now() - start;
			reports[n].age_ns = r.time_ns ? now() - r.time_ns : -1;
			reports[n++].status = r.status;
		}
	took = now() - start;
	getrusage(RUSAGE_SELF, &b);
	for (i = 0; i < n; i++) {
		uint16_t v = reports[i].status;

		printf("%10.3f ms  %s %3d%s%s", reports[i].time_ns / 1e6, v & TOUCH_STRIP_CONTACT ? "touch" : "lift ",
		       v & TOUCH_STRIP_POSITION, v & TOUCH_STRIP_BIG ? " big" : "", v & TOUCH_STRIP_TWO ? " two" : "");
		if (reports[i].age_ns >= 0) {
			printf("  %.3f ms after the scan", reports[i].age_ns / 1e6);
			ages[known++] = reports[i].age_ns;
		}
		putchar('\n');
	}
	if (known) {
		qsort(ages, known, sizeof(ages[0]), by_size);
		printf("after the scan: median %.3f, p95 %.3f, p99 %.3f, most %.3f ms\n", ages[known / 2] / 1e6,
		       ages[known * 95 / 100] / 1e6, ages[known * 99 / 100] / 1e6, ages[known - 1] / 1e6);
	}
	printf("%s: %.1f s, %u scans, %u without the signal, %d reports, %ld waits, %.1f ms of CPU time in this program\n", mode,
	       took / 1e9, s.scans, s.unsignalled, n, b.ru_nvcsw - a.ru_nvcsw,
	       (b.ru_utime.tv_sec - a.ru_utime.tv_sec + b.ru_stime.tv_sec - a.ru_stime.tv_sec) * 1e3 +
	       (b.ru_utime.tv_usec - a.ru_utime.tv_usec + b.ru_stime.tv_usec - a.ru_stime.tv_usec) / 1e3);
	if (err < 0)
		fprintf(stderr, "strip-watch: %s\n", strerror(-err));
	return err < 0;
}
