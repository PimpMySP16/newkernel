// SPDX-License-Identifier: GPL-2.0-only
/* Countdown input uses raw panel frames. Exercise the same gate without hardware. */
#include <assert.h>
#include <stdio.h>
#include "../boot/notice_gate.h"

int main(void)
{
    ng_t g;
    unsigned char held = 1;
    long start = 1000, ready = start + NG_GRACE_MS;

    ng_start(&g, start);
    for (long t = start; t < ready + 100; ++t)
        assert(!ng_touch(&g, t, 4, 3));
    assert(g.have_first && g.first_x == 4 && g.first_y == 3);

    /* A press during grace must lift before it can cancel. */
    assert(!ng_touch(&g, ready - 1, 20, 40));
    for (int i = 0; i <= NG_TOUCH_RUN; ++i)
        assert(!ng_touch(&g, ready + i, 20, 40));
    assert(!ng_touch(&g, ready + 10, 9, 40));
    for (int i = 1; i < NG_TOUCH_RUN; ++i)
        assert(!ng_touch(&g, ready + 10 + i, 10, 1000));
    assert(!ng_touch(&g, ready + 20, 10, 1001));
    for (int i = 1; i <= NG_TOUCH_RUN; ++i)
        assert(ng_touch(&g, ready + 20 + i, 10, 1000) == (i == NG_TOUCH_RUN));

    ng_start(&g, start);
    assert(!ng_button(&g, ready, 1, &held));
    assert(!ng_button(&g, ready + 1, 0, &held));
    assert(ng_button(&g, ready + 2, 1, &held));
    held = 0;
    assert(!ng_button(&g, ready - 1, 1, &held));
    assert(!ng_button(&g, ready, 1, &held));
    assert(!ng_button(&g, ready + 1, 0, &held));
    assert(ng_button(&g, ready + 2, 1, &held));
    puts("notice_gate_test: passed");
    return 0;
}
