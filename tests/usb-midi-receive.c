// SPDX-License-Identifier: GPL-2.0-only
/* Random USB MIDI transfers go through the driver's input functions. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

typedef uint8_t u8;
typedef uint32_t u32;
#define PORTS 16
#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif
#define dev_dbg(dev, ...) ((void)(dev))
#define test_bit(n, word) (*(word) >> (n) & 1)

__attribute__((unused)) static u32 get_unaligned_le32(const void *p)
{
	const u8 *b = p;

	return b[0] | b[1] << 8 | b[2] << 16 | (u32)b[3] << 24;
}

__attribute__((unused)) static void put_unaligned_le32(u32 v, void *p)
{
	for (int i = 0; i < 4; i++)
		((u8 *)p)[i] = v >> (8 * i);
}

struct snd_rawmidi_substream {
	int number;
	unsigned int framing;
};
struct snd_usb_midi {
	struct { int dev; } *dev;
	unsigned long input_triggered;
};
struct snd_usb_midi_in_endpoint {
	struct snd_usb_midi *umidi;
	struct usbmidi_in_port {
		struct snd_rawmidi_substream *substream;
	} ports[PORTS];
};

/* What arrived, over all ports in order. */
static struct { u8 port, data; bool first; } got[4096], want[4096];
static int arrived, expected, calls;

static int snd_rawmidi_receive(struct snd_rawmidi_substream *s, const u8 *data, int count)
{
	for (int i = 0; i < count; i++, arrived++) {
		got[arrived].port = s->number;
		got[arrived].data = data[i];
		got[arrived].first = !i;
	}
	calls += count > 0;
	return count;
}

#include "midi-under-test.h"

static uint32_t rnd(void)
{
	static uint32_t seed = 1;

	seed ^= seed << 13;
	seed ^= seed >> 17;
	return seed ^= seed << 5;
}

static void expect(struct snd_usb_midi_in_endpoint *ep, int port, const u8 *data, int count)
{
	struct snd_rawmidi_substream *s = ep->ports[port].substream;

	if (!s || !(ep->umidi->input_triggered >> s->number & 1))
		return;
	for (int i = 0; i < count; i++, expected++) {
		want[expected].port = s->number;
		want[expected].data = data[i];
		want[expected].first = !i;
	}
}

int main(void)
{
	static const u8 size[16] = { 0, 0, 2, 3, 3, 1, 2, 3, 3, 3, 3, 3, 2, 2, 3, 1 };
	struct snd_usb_midi umidi = { .dev = calloc(1, sizeof(*umidi.dev)) };
	struct snd_usb_midi_in_endpoint ep = { .umidi = &umidi };
	struct snd_rawmidi_substream streams[PORTS] = { 0 };
	long bytes = 0, packets = 0, handed = 0, faults = 0, page = sysconf(_SC_PAGESIZE);
	/* Transfers end where the memory ends: a read past the end crashes. */
	u8 *end = mmap(NULL, 2 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

	if (end == MAP_FAILED || mprotect(end + page, page, PROT_NONE))
		return 2;
	end += page;

	for (int round = 0; round < 200000; round++) {
		int length = rnd() % (rnd() % 8 ? rnd() % 4 ? 65 : 9 : 513), port = 0;
		u8 *buffer = end - length;
		bool cme = rnd() % 8 == 0;

		umidi.input_triggered = rnd() | rnd();
		for (int i = 0; i < PORTS; i++) {
			streams[i].number = i;
			streams[i].framing = rnd() % 8 == 0;
			ep.ports[i].substream = rnd() % 8 ? &streams[i] : NULL;
		}
		arrived = expected = calls = 0;
		for (int i = 0; i < length; i++)
			buffer[i] = rnd();
		int used = rnd() % 4 ? length : rnd() % (length + 1);	/* the rest is filled up with zeros */

		for (int i = 0; i + 3 < length; i += 4) {
			int kind = rnd() % 8 ? rnd() % 16 : 0;

			if (i >= used || rnd() % 16 == 0) {	/* an empty packet */
				memset(buffer + i, 0, 4);
				continue;
			}
			if (rnd() % 8 == 0)
				port = rnd() % PORTS;
			buffer[i] = port << 4 | kind;
			if (cme && kind == 15)	/* a real-time message in this protocol */
				buffer[i + 1] = 0xf8 | rnd();
			expect(&ep, port, buffer + i + 1, size[kind]);
			packets += size[kind] > 0;
		}
		if (cme)
			snd_usbmidi_cme_input(&ep, buffer, length);
		else
			snd_usbmidi_standard_input(&ep, buffer, length);
		if (arrived != expected)
			faults++;
		for (int i = 0; i < expected && arrived == expected; i++)
			if (got[i].port != want[i].port || got[i].data != want[i].data ||
			    (streams[got[i].port].framing && got[i].first != want[i].first)) {
				faults++;
				break;
			}
		bytes += expected;
		handed += calls;
	}
	free(umidi.dev);
	printf("%ld bytes in %ld packets, handed over %ld times, %ld transfers wrong\n",
	       bytes, packets, handed, faults);
	return faults != 0;
}
