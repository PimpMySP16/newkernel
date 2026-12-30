// SPDX-License-Identifier: GPL-2.0-only
/*
 * Programs and the kernel read MIDI input while more arrives. Whenever the lock is
 * free, also in the middle of a copy, input arrives, or another thread reads, too,
 * or sets a new buffer. Every byte that had room must come out once and in order.
 */
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#undef O_NONBLOCK
#define O_NONBLOCK 04000
#define ERESTARTSYS 512
#define TASK_INTERRUPTIBLE 1
#define __user
#define loff_t long
#define min(a, b) ((a) < (b) ? (a) : (b))
#define min3(a, b, c) min(min((size_t)(a), (size_t)(b)), (size_t)(c))
#define likely(x) (x)
#define spin_lock_irq(l) take(l)
#define spin_unlock_irq(l) drop(l)
#define spin_lock_irqsave(l, f) ((f) = 0, take(l))
#define spin_unlock_irqrestore(l, f) ((void)(f), drop(l))
#define guard(kind) guard_##kind
#define guard_spinlock_irqsave(l) __attribute__((cleanup(unguard), unused)) int *guarded = (take(l), (l))
#define snd_rawmidi_buffer_ref(runtime) ((runtime)->buffer_ref++)
#define snd_rawmidi_buffer_unref(runtime) ((runtime)->buffer_ref--)
#define snd_rawmidi_input_trigger(s, up) ((void)(s), triggers++)
#define wait_queue_entry_t int
#define DEFINE_WAIT(w) int w = 0
#define init_waitqueue_entry(w, task) (*(w) = 0)
#define add_wait_queue(q, w) (*(w) = 1, waiting++)
#define prepare_to_wait(q, w, state) (*(w) = 1, waiting++)
#define set_current_state(state) ((void)0)
#define remove_wait_queue(q, w) (*(w) = 0, waiting--)
#define finish_wait(q, w) (*(w) = 0, waiting--)
#define current 0
#define signal_pending(task) (signalled)

struct snd_rawmidi_runtime {
	unsigned char *buffer;
	size_t buffer_size, appl_ptr, hw_ptr, avail_min, avail;
	int sleep, buffer_ref;
	unsigned int taken;
};
struct snd_rawmidi_substream { struct snd_rawmidi_runtime *runtime; int lock; };
struct snd_card { bool shutdown; };
struct snd_rawmidi { struct snd_card *card; };
struct snd_rawmidi_file { struct snd_rawmidi *rmidi; struct snd_rawmidi_substream *input; };
struct file { void *private_data; int f_flags; };

static int faults, waiting, triggers;
static bool signalled;
static void take(int *l) { if ((*l)++) faults++; }
static void drop(int *l);
static __attribute__((unused)) void unguard(int **l) { drop(*l); }
static void schedule(void);
static void *watched_memcpy(void *to, const void *from, size_t n);
static __attribute__((unused)) unsigned long copy_to_user(void *to, const void *from, unsigned long n);
static __attribute__((unused)) long copy_to_user_nofault(void *to, const void *from, size_t n);

#undef memcpy
#define memcpy watched_memcpy
#include "rawmidi-under-test.h"
#undef memcpy

static uint32_t seed = 11;
static uint32_t rnd(void) { seed = seed * 1103515245 + 12345; return seed >> 8; }
static struct snd_card card;
static struct snd_rawmidi_runtime runtime;
static struct snd_rawmidi_substream in = { .runtime = &runtime };
static unsigned char came[1 << 20];	/* the input that had room */
static size_t ncame, longest;
static bool copying, acting;
static bool missing;	/* a page of the program is not there */
static const unsigned char *bad;	/* the first address that cannot be written */
static int changed, during, missed, shared;

static void input(size_t n)
{
	while (n-- && runtime.avail < runtime.buffer_size) {
		unsigned char c = rnd();

		runtime.buffer[runtime.hw_ptr++] = c;
		if (runtime.hw_ptr == runtime.buffer_size)
			runtime.hw_ptr = 0;
		runtime.avail++;
		came[ncame++] = c;
	}
}

/* The lock is free: input may arrive, and another thread may read or set a new buffer. */
static void others(void)
{
	if (acting || in.lock)
		return;
	acting = true;
	if (rnd() % 3 == 0) {
		input(1 + rnd() % (rnd() % 4 ? 48 : 2 * runtime.buffer_size));
		during++;
	}
	if (rnd() % 16 == 0) {
		static unsigned char theirs[4096];
		size_t start = ncame - runtime.avail;
		long r = snd_rawmidi_kernel_read(&in, theirs, 1 + rnd() % (rnd() % 2 ? 16 : sizeof(theirs)));

		if (r < 0 || memcmp(theirs, came + start, r))
			faults++;
		memmove(came + start, came + start + r, ncame - start - r);
		ncame -= r;
		changed += r > 0;
		shared += r > 0;
	}
	if (rnd() % 64 == 0) {	/* the input is discarded */
		ncame -= runtime.avail;
		runtime.appl_ptr = runtime.hw_ptr = runtime.avail = 0;
		runtime.taken++;
		changed++;
	}
	if (!runtime.buffer_ref && rnd() % 64 == 0) {
		if (copying)	/* from the old one */
			faults++;
		ncame -= runtime.avail;	/* a new buffer starts empty */
		free(runtime.buffer);
		runtime.buffer_size = 32 << rnd() % 7;
		runtime.buffer = malloc(runtime.buffer_size);
		runtime.appl_ptr = runtime.hw_ptr = runtime.avail = 0;
		runtime.avail_min = 1 + rnd() % (rnd() % 2 ? 1 : 32);
		runtime.taken++;
		changed++;
	}
	acting = false;
}

static void drop(int *l)
{
	if (--(*l))
		faults++;
	others();
}

static void schedule(void)
{
	if (in.lock || !waiting)
		faults++;
	signalled = rnd() % 64 == 0;
	card.shutdown = rnd() % 256 == 0;
	if (rnd() % 16)
		input(1 + rnd() % 64);
}

static void *watched_memcpy(void *to, const void *from, size_t n)
{
	others();
	memcpy(to, from, n / 2);
	others();
	return memcpy((char *)to + n / 2, (const char *)from + n / 2, n - n / 2);
}

static size_t writable(const unsigned char *to, size_t n)
{
	return !bad || to + n <= bad ? n : to < bad ? (size_t)(bad - to) : 0;
}

static unsigned long copy_to_user(void *to, const void *from, unsigned long n)
{
	size_t ok = writable(to, n);

	if (in.lock)	/* may sleep */
		faults++;
	copying = true;
	watched_memcpy(to, from, ok);
	copying = false;
	return n - ok;
}

static long copy_to_user_nofault(void *to, const void *from, size_t n)
{
	size_t ok = missing ? rnd() % n : writable(to, n);

	if (n > longest)
		longest = n;
	watched_memcpy(to, from, ok);
	missed += missing;
	missing = false;
	return ok == n ? 0 : -EFAULT;
}

int main(void)
{
	struct snd_rawmidi rmidi = { .card = &card };
	struct snd_rawmidi_file rfile = { .rmidi = &rmidi, .input = &in };
	struct file file = { .private_data = &rfile };
	static unsigned char got[8192 + 64];
	unsigned long long bytes = 0;
	int reads = 0, refused = 0;

	runtime.buffer_size = 4096;
	runtime.buffer = malloc(4096);
	runtime.avail_min = 1;
	for (int i = 0; i < 1000000; i++) {
		size_t count = rnd() % 8 ? rnd() % 64 : rnd() % 8192, before, start;
		bool kernel = rnd() % 8 == 0, wrong = !kernel && rnd() % 16 == 0;
		long r;

		if (ncame > sizeof(came) / 2) {	/* keep what is still unread */
			memmove(came, came + ncame - runtime.avail, runtime.avail);
			ncame = runtime.avail;
		}
		others();
		start = ncame - runtime.avail;
		before = runtime.avail;
		file.f_flags = rnd() % 2 ? O_NONBLOCK : 0;
		missing = rnd() % 8 == 0;
		bad = wrong ? got + rnd() % (count + 1) : NULL;
		signalled = card.shutdown = false;
		memset(got + count, 0xa5, 64);
		r = kernel ? snd_rawmidi_kernel_read(&in, got, count) : snd_rawmidi_read(&file, (void *)got, count, NULL);
		if (in.lock || waiting || runtime.buffer_ref) {
			printf("MIDI read: lock %d, waiting %d, references %d\n", in.lock, waiting, runtime.buffer_ref);
			return 1;
		}
		for (int k = 0; k < 64; k++)
			if (got[count + k] != 0xa5)
				faults++;
		if (r > (long)count || (!r && count && !kernel) || (r == -EFAULT && !wrong) ||
		    (r < 0 && r != -EFAULT && r != -EAGAIN && r != -EIO && r != -ENODEV && r != -ERESTARTSYS) ||
		    (r == -EAGAIN && before >= runtime.avail_min && !changed))
			faults++;
		if (r > 0 && memcmp(got, came + start, r)) {
			printf("MIDI read: %zu bytes wanted, %ld returned, not what came in\n", count, r);
			return 1;
		}
		if (ncame - runtime.avail != start + (r > 0 ? r : 0)) {
			printf("MIDI read: %zu bytes wanted, %ld returned, but %zu taken\n", count, r, ncame - runtime.avail - start);
			return 1;
		}
		if (faults) {
			printf("MIDI read: %d faults after %d reads, last one %ld of %zu\n", faults, i + 1, r, count);
			return 1;
		}
		changed = 0;
		reads++;
		refused += r == -EFAULT;
		bytes += r > 0 ? r : 0;
	}
	free(runtime.buffer);
	if (longest > 256) {
		printf("MIDI read: %zu bytes copied with interrupts off\n", longest);
		return 1;
	}
	printf("MIDI read: %d reads, %llu bytes, input %d times in between, %d reads by others, %d missing pages, %d bad addresses: all in order\n",
	       reads, bytes, during, shared, missed, refused);
	return 0;
}
