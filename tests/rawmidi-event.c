// SPDX-License-Identifier: GPL-2.0-only
/* MIDI input passes to an event handler through two threads. */
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define ROUNDS 3000
#define READ_ONCE(x) (*(volatile __typeof__(x) *)&(x))
#define container_of(p, type, member) ((type *)((char *)(p) - offsetof(type, member)))
#define CHECK(ok, text) do { if (!(ok)) fail(text); } while (0)

typedef pthread_mutex_t spinlock_t;

static void fail(const char *text)
{
	printf("MIDI events: %s\n", text);
	fflush(stdout);
	_exit(1);
}

static spinlock_t *lock_in(spinlock_t *lock)
{
	pthread_mutex_lock(lock);
	return lock;
}

static void lock_out(spinlock_t **lock)
{
	pthread_mutex_unlock(*lock);
}

#define HELD __attribute__((unused, cleanup(lock_out)))
#define guard(type) spinlock_t *held HELD = lock_in
#define scoped_guard(type, lock) \
	for (spinlock_t *held HELD = lock_in(lock), *once = held; once; once = NULL)

/* Both kinds of deferred work: one item each, with a thread of its own. */
struct work {
	bool pending, running, cancelled;
};
struct kthread_work { struct work w; };
struct work_struct { struct work w; };
struct kthread_worker { int unused; };

static pthread_mutex_t works = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t change = PTHREAD_COND_INITIALIZER;

static void queue(struct work *w)
{
	pthread_mutex_lock(&works);
	if (!w->cancelled)
		w->pending = true;
	pthread_cond_broadcast(&change);
	pthread_mutex_unlock(&works);
}

static void cancel(struct work *w)
{
	pthread_mutex_lock(&works);
	w->cancelled = true;
	w->pending = false;
	while (w->running)
		pthread_cond_wait(&change, &works);
	w->cancelled = false;
	pthread_mutex_unlock(&works);
}

static struct kthread_worker *snd_rawmidi_worker;

#define kthread_queue_work(worker, work) ((void)(worker), queue(&(work)->w))
#define schedule_work(work) queue(&(work)->w)
#define kthread_cancel_work_sync(work) (cancel(&(work)->w), cancelled())
#define cancel_work_sync(work) (cancel(&(work)->w), cancelled())
static void cancelled(void);

struct snd_rawmidi_substream {
	spinlock_t lock;
};
struct snd_rawmidi_runtime {
	struct snd_rawmidi_substream *substream;
	size_t avail;
	void (*event)(struct snd_rawmidi_substream *substream, size_t count);
	struct kthread_work event_work;
	struct work_struct event_long_work;
	bool event_busy, event_again, event_stop;
};

#include "rawmidi-under-test.h"

static struct snd_rawmidi_substream stream = { .lock = PTHREAD_MUTEX_INITIALIZER };
static struct snd_rawmidi_runtime runtime = { .substream = &stream };
static __thread unsigned int seed;
static __thread bool first;	/* this is the thread for short input */
static atomic_int inside;
static atomic_ulong taken[2];
static unsigned long cancels;

static unsigned int rnd(unsigned int n)
{
	seed ^= seed << 13;
	seed ^= seed >> 17;
	seed ^= seed << 5;
	return seed % n;
}

static void dawdle(void)
{
	unsigned int r = rnd(64);

	if (r == 0)
		usleep(rnd(50));
	else if (r < 8)
		sched_yield();
	else
		for (volatile unsigned int i = rnd(200); i; i--)
			;
}

/* The handler of the sequencer takes up to 64 bytes at a time. */
static void event(struct snd_rawmidi_substream *substream, size_t count)
{
	size_t all = 0;

	CHECK(substream == &stream, "wrong stream");
	CHECK(!atomic_fetch_add(&inside, 1), "two threads have the input at once");
	while (count > 0) {
		size_t n;

		pthread_mutex_lock(&stream.lock);
		n = runtime.avail < 64 ? runtime.avail : 64;
		n = n < count ? n : count;
		runtime.avail -= n;
		pthread_mutex_unlock(&stream.lock);
		if (!n)
			break;
		all += n;
		count -= n;
		dawdle();
	}
	CHECK(!first || all <= 16, "long input in the thread for short input");
	atomic_fetch_add(&taken[first], all);
	atomic_fetch_sub(&inside, 1);
}

static void *work_thread(void *arg)
{
	struct work *w = arg;

	first = w == &runtime.event_work.w;
	seed = 77 + first;
	pthread_mutex_lock(&works);
	for (;;) {
		while (!w->pending)
			pthread_cond_wait(&change, &works);
		w->pending = false;
		w->running = true;
		pthread_mutex_unlock(&works);
		dawdle();
		if (first)
			snd_rawmidi_input_event_work(&runtime.event_work);
		else
			snd_rawmidi_input_event_long_work(&runtime.event_long_work);
		pthread_mutex_lock(&works);
		w->running = false;
		pthread_cond_broadcast(&change);
	}
	return NULL;
}

/* Runs at the end of each of the two cancellations, before input is let in again. */
static void cancelled(void)
{
	struct work *a = &runtime.event_work.w, *b = &runtime.event_long_work.w;

	if (!(++cancels & 1)) {
		pthread_mutex_lock(&works);
		CHECK(!a->pending && !a->running && !b->pending && !b->running, "work is left after a cancellation");
		pthread_mutex_unlock(&works);
	}
	dawdle();
}

static void receive(size_t n)
{
	pthread_mutex_lock(&stream.lock);
	runtime.avail += n;
	snd_rawmidi_queue_event(&runtime);
	pthread_mutex_unlock(&stream.lock);
}

static void settle(void)
{
	for (int i = 0; i < 20000; i++) {
		bool idle;

		pthread_mutex_lock(&stream.lock);
		idle = !runtime.avail && !runtime.event_busy;
		pthread_mutex_unlock(&stream.lock);
		if (idle)
			return;
		usleep(100);
	}
	fail("input stays behind");
}

static atomic_int go, finished;

static void *receiver(void *arg)
{
	(void)arg;
	seed = 5;
	for (int round = 1; round <= ROUNDS; round++) {
		while (atomic_load(&go) < round)
			sched_yield();
		for (int i = rnd(60); i; i--) {
			receive(rnd(4) ? 1 + rnd(3) : 1 + rnd(48));
			dawdle();
		}
		atomic_store(&finished, round);
	}
	return NULL;
}

int main(void)
{
	pthread_t threads[3];

	seed = 9;
	runtime.event = event;
	pthread_create(&threads[0], NULL, work_thread, &runtime.event_work.w);
	pthread_create(&threads[1], NULL, work_thread, &runtime.event_long_work.w);
	pthread_create(&threads[2], NULL, receiver, NULL);
	for (int round = 1; round <= ROUNDS; round++) {
		unsigned long before[2];

		atomic_store(&go, round);
		while (atomic_load(&finished) < round) {
			if (round & 1)
				snd_rawmidi_cancel_event(&runtime);
			dawdle();
		}
		/* What a cancellation left goes with the next input. */
		receive(1);
		settle();
		for (int i = 0; i < 2; i++)
			before[i] = atomic_load(&taken[i]);
		receive(16);
		settle();
		CHECK(atomic_load(&taken[1]) == before[1] + 16, "short input took the long way");
		receive(17);
		settle();
		CHECK(atomic_load(&taken[0]) == before[0] + 17, "long input took the short way");
	}
	printf("MIDI events: %lu bytes of short and %lu of long input, %lu cancellations\n",
	       atomic_load(&taken[1]), atomic_load(&taken[0]), cancels / 2);
	return 0;
}
