// SPDX-License-Identifier: GPL-2.0-only
/* Host check of f_uac2.c's bandwidth, bInterval and feature-unit channel math. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef int16_t s16;
typedef uint32_t u32;
#define DIV_ROUND_UP(a, b) (((a) + (b) - 1) / (b))
#define UAC_MAX_RATES 10
#define GFP_KERNEL 0
#define dev_dbg(...) ((void)0)
#define dev_warn(...) ((void)0)
#define dev_err(...) ((void)0)
#define kzalloc(size, flag) calloc(1, size)

enum usb_device_speed { USB_SPEED_UNKNOWN, USB_SPEED_LOW, USB_SPEED_FULL, USB_SPEED_HIGH,
			USB_SPEED_WIRELESS, USB_SPEED_SUPER, USB_SPEED_SUPER_PLUS };
#define USB_ENDPOINT_SYNC_ASYNC 1

static const char *const speed_names[] __attribute__((unused)) = {
	"unknown", "low", "full", "high", "wireless", "super", "super-plus",
};

struct device { int unused; };
struct usb_endpoint_descriptor { uint16_t wMaxPacketSize; uint8_t bInterval; };
static uint16_t cpu_to_le16(unsigned int v) { return (uint16_t)v; }

struct usb_function_instance { int unused; };
struct mutex { int unused; };
#define USB_MAX_STRING_LEN 126
#define EINVAL 22
#include "uac2-opts.h"

static int num_channels(unsigned int chmask)
{
	int n = 0;

	while (chmask) {
		n += chmask & 1;
		chmask >>= 1;
	}
	return n;
}

struct uac2_feature_unit_descriptor {
	uint8_t bLength, bDescriptorType, bDescriptorSubtype;
	uint8_t bUnitID, bSourceID;
	uint32_t bmaControls[];
};
#define USB_DT_CS_INTERFACE 0x24
#define UAC_FEATURE_UNIT 0x06
#define UAC2_DT_FEATURE_UNIT_SIZE(ch) (6 + ((ch) + 1) * 4)

struct g_audio { struct f_uac2_opts *opts; };
static struct f_uac2_opts *g_audio_to_uac2_opts(struct g_audio *agdev) { return agdev->opts; }

#include "uac2-under-test.h"

static int failures;
#define check(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } } while (0)

static void basic_opts(struct f_uac2_opts *o)
{
	memset(o, 0, sizeof(*o));
	o->p_chmask = 1;
	o->c_chmask = 1;
	o->p_srates[0] = 48000;
	o->c_srates[0] = 48000;
	o->p_ssize = 2;
	o->c_ssize = 2;
	o->c_sync = USB_ENDPOINT_SYNC_ASYNC;
	o->fb_max = 5; /* the driver's default */
	o->p_hs_bint = 1;
	o->c_hs_bint = 1;
	o->p_volume_max = 0;
	o->p_volume_min = -6000;
	o->p_volume_res = 3;
	o->c_volume_max = 0;
	o->c_volume_min = -6000;
	o->c_volume_res = 3;
}

int main(void)
{
	struct device dev;
	struct usb_endpoint_descriptor ep;
	struct f_uac2_opts o;
	unsigned int bw;

	/*
	 * 85 channels of 4 bytes at 192 kHz: 85 * 4 * 193 = 65620 bytes at
	 * bInterval 4. In 16 bits that is 84, less than one frame (340).
	 */
	basic_opts(&o);
	o.p_nchannels = 85;
	o.p_ssize = 4;
	o.p_srates[0] = 192000;
	o.p_hs_bint = 0; /* auto */
	bw = get_max_bw_for_bint(&o, 4, 8000, true);
	check(bw == 65620u, "85 channels need 65620 bytes at bInterval 4");
	memset(&ep, 0, sizeof(ep));
	check(set_ep_max_packet_size_bint(&dev, &o, &ep, USB_SPEED_HIGH, true) == 0, "must succeed");
	check(ep.wMaxPacketSize >= 340, "a packet must hold at least one frame of 85 channels");

	/* auto bInterval: nothing fits -> bInterval must end at 1, never 0 */
	basic_opts(&o);
	o.p_chmask = 1;
	o.p_nchannels = 200;
	o.p_ssize = 4;
	o.p_srates[0] = 192000;
	o.p_hs_bint = 0; /* auto */
	memset(&ep, 0, sizeof(ep));
	ep.bInterval = 1;
	check(set_ep_max_packet_size_bint(&dev, &o, &ep, USB_SPEED_HIGH, true) == 0, "must succeed");
	check(ep.bInterval >= 1, "bInterval must be legal (>=1) when nothing fits");
	check(ep.wMaxPacketSize <= 1024, "must be clamped to the endpoint's limit");

	/* a config that fits must be unaffected */
	basic_opts(&o);
	memset(&ep, 0, sizeof(ep));
	ep.bInterval = 1;
	check(set_ep_max_packet_size_bint(&dev, &o, &ep, USB_SPEED_HIGH, true) == 0, "must succeed");
	check(ep.wMaxPacketSize > 0 && ep.wMaxPacketSize <= 1024, "normal stereo case fits");
	check(ep.bInterval == 1, "fixed bInterval kept");

	/* feature unit descriptor: 61 channels is the most one bLength byte can hold */
	{
		struct uac2_feature_unit_descriptor *fu = build_fu_desc(61);

		check(fu && fu->bLength == (uint8_t)UAC2_DT_FEATURE_UNIT_SIZE(61), "61 channels fits in bLength");
		check((unsigned)UAC2_DT_FEATURE_UNIT_SIZE(61) <= 255u, "61 channels must not overflow bLength");
		free(fu);
	}

	/* validate: 62+ channels with volume/mute must be refused */
	{
		struct g_audio ag;

		basic_opts(&o);
		o.p_chmask = 1;
		o.p_nchannels = 62;
		o.p_mute_present = true;
		ag.opts = &o;
		check(afunc_validate_opts(&ag, &dev) != 0, "62 channels with mute must be refused");

		o.p_nchannels = 61;
		check(afunc_validate_opts(&ag, &dev) == 0, "61 channels with mute must be accepted");

		o.p_nchannels = 255;
		o.p_mute_present = false;
		o.p_volume_present = false;
		check(afunc_validate_opts(&ag, &dev) == 0,
		      "255 channels without volume/mute must still be accepted");
	}

	if (failures == 0)
		printf("ok\n");
	return failures == 0 ? 0 : 1;
}
