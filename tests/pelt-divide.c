// SPDX-License-Identifier: GPL-2.0-only
/* The scheduler's load averages without a division. */
#include <stdint.h>
#include <stdio.h>

typedef uint32_t u32;
typedef uint64_t u64;

#define U32_MAX UINT32_MAX
#define LOAD_AVG_MAX 47742
#define PELT_MIN_DIVIDER (LOAD_AVG_MAX - 1024)
#undef __always_inline
#define __always_inline inline __attribute__((always_inline, unused))
#define likely(x) (x)
#define unlikely(x) (x)
#define IS_ENABLED(option) 1
#define upper_32_bits(n) ((u32)((u64)(n) >> 32))
#define WRITE_ONCE(x, v) (*(volatile __typeof__(x) *)&(x) = (v))

/* As on the SP-16, where a long has 32 bits. */
#define long int
struct sched_avg {
	u64 load_sum, runnable_sum;
	u32 util_sum, period_contrib;
	unsigned long load_avg, runnable_avg, util_avg;
};

static unsigned int divisions;

static u64 div_u64(u64 sum, u32 divider)
{
	divisions++;
	return sum / divider;
}

static u32 get_pelt_divider(struct sched_avg *sa)
{
	return PELT_MIN_DIVIDER + sa->period_contrib;
}

#include "pelt-under-test.h"
#undef long

static u64 seed = 88172645463325252ull;

static u64 rnd(void)
{
	seed ^= seed << 13;
	seed ^= seed >> 7;
	seed ^= seed << 17;
	return seed * 2685821657736338717ull;
}

static int wrong(const char *what, u64 sum, u32 divider)
{
	printf("load averages: %s, sum %llu, divider %u\n", what, (unsigned long long)sum, divider);
	return 1;
}

int main(void)
{
	u64 sums = 0, updates = 0, wide = 0;

	for (u32 divider = PELT_MIN_DIVIDER; divider < LOAD_AVG_MAX; divider++) {
		u32 mult = pelt_mult(divider);

		if (mult != (1ull << 32) / divider)
			return wrong("wrong multiplier", mult, divider);
		for (u64 q = 0; q * divider <= U32_MAX; q++) {
			u64 sum = q * divider, last = sum + divider - 1;

			if (pelt_div(sum, divider, mult) != q)
				return wrong("wrong quotient", sum, divider);
			if (last <= U32_MAX && pelt_div(last, divider, mult) != q)
				return wrong("wrong quotient", last, divider);
			sums += 2;
		}
		if (pelt_div(U32_MAX, divider, mult) != U32_MAX / divider)
			return wrong("wrong quotient", U32_MAX, divider);
	}
	/* No scheduler gets here, but a wrong average must not follow. */
	for (u32 i = 1; i < 4000000; i++) {
		u32 divider = i < 200000 ? i : (u32)rnd() | 1, mult = pelt_mult(divider);

		if (mult && mult != (1ull << 32) / divider)
			return wrong("accepted a wrong multiplier", mult, divider);
	}
	for (int i = 0; i < 20000000; i++) {
		struct sched_avg sa = { .load_sum = rnd() >> (20 + rnd() % 44), .runnable_sum = rnd() >> (28 + rnd() % 36),
					.util_sum = rnd() >> (32 + rnd() % 16), .period_contrib = rnd() % 1024 }, old = sa;
		u32 load = i & 1 ? 1 : 3 + rnd() % 88759, divider = get_pelt_divider(&sa);
		u64 weighted = load * sa.load_sum;
		unsigned int large = !!upper_32_bits(weighted) + !!upper_32_bits(sa.runnable_sum);

		divisions = 0;
		___update_load_avg(&sa, load);
		if (sa.load_avg != (u32)(weighted / divider) || sa.runnable_avg != (u32)(sa.runnable_sum / divider) ||
		    sa.util_avg != sa.util_sum / divider)
			return wrong("wrong average", weighted, divider);
		if (divisions != large)
			return wrong("a division too many", weighted, divider);
		if (sa.load_sum != old.load_sum || sa.runnable_sum != old.runnable_sum || sa.util_sum != old.util_sum ||
		    sa.period_contrib != old.period_contrib)
			return wrong("changed a sum", weighted, divider);
		sa.util_avg = 0;
		___update_util_avg(&sa);
		if (sa.util_avg != sa.util_sum / divider || divisions != large)
			return wrong("wrong use of the processor", sa.util_sum, divider);
		updates++;
		wide += !!large;
	}
	printf("load averages: %llu sums, %llu updates, %llu of them with a large sum: all exact\n",
	       (unsigned long long)sums, (unsigned long long)updates, (unsigned long long)wide);
	return 0;
}
