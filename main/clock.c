#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>
#include <time.h>
#include <clock.h>
#include <log.h>

#define NS_PER_SEC 1000000000LL
#define PACE_INTERVAL_NS 500000

static struct clock **clocks;
static int num_clocks;
static bool fast_eight_layout;
static unsigned int slow_slot_mask;
static float machine_clock_rate;
static double mach_delay;
static double current_cycle;
static float num_remaining_cycles;
static int64_t start_time;
static double pace_interval;
static double next_pace_cycle;
struct clock *current_clock;

static int64_t clock_now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * NS_PER_SEC + ts.tv_nsec;
}

#ifdef EMUX_PSX_FAST_TICKS
extern void emux_r3051_tick(void *);
extern void emux_gpu_tick(void *);
extern void emux_spu_tick(void *);
extern void emux_psx_ctrl_tick(void *);
extern void emux_timer_tick(void *);
static bool fast_direct_layout;
#endif

static void clock_register(struct clock *clock)
{
	int i;

	/* A new registration invalidates any optimized layout. */
	fast_eight_layout = false;
	clock->enable_watch = NULL;
	clock->watchable_enable = false;

	/* Grow clocks array and insert clock */
	clocks = realloc(clocks, ++num_clocks * sizeof(struct clock *));
	clocks[num_clocks - 1] = clock;

	/* Update machine rate/delay if needed */
	if (clock->rate > machine_clock_rate) {
		machine_clock_rate = clock->rate;
		mach_delay = (double)NS_PER_SEC / machine_clock_rate;
		pace_interval = machine_clock_rate *
			((double)PACE_INTERVAL_NS / NS_PER_SEC);
	}

	/* Set clock dividers */
	for (i = 0; i < num_clocks; i++)
		clocks[i]->div = machine_clock_rate / clocks[i]->rate;
}

void clock_add(struct clock *clock)
{
	clock->periodic_master = NULL;
	clock_register(clock);
}

void clock_add_periodic(struct clock *clock)
{
	int i;

	clock->periodic_master = clock;
	for (i = 0; i < num_clocks; i++) {
		if (clocks[i]->periodic_master && clocks[i]->rate == clock->rate) {
			clock->periodic_master = clocks[i]->periodic_master;
			break;
		}
	}
	clock_register(clock);
}

static bool has_fast_eight_layout(void)
{
	/* One common registered layout has the periodic master fourth
	 * and its sole follower eighth. Match the structure, not a machine
	 * name, and fall back whenever a registration changes it.
	 */
	if (num_clocks != 8 || clocks[3]->periodic_master != clocks[3] ||
		clocks[7]->periodic_master != clocks[3])
		return false;
	return !clocks[0]->periodic_master && !clocks[1]->periodic_master &&
		!clocks[2]->periodic_master && !clocks[4]->periodic_master &&
		!clocks[5]->periodic_master && !clocks[6]->periodic_master;
}

void clock_reset()
{
	int i;

	fast_eight_layout = has_fast_eight_layout();
#ifdef EMUX_PSX_FAST_TICKS
	fast_direct_layout = fast_eight_layout &&
		clocks[0]->tick == emux_r3051_tick &&
		clocks[3]->tick == emux_psx_ctrl_tick &&
		clocks[5]->tick == emux_gpu_tick &&
		clocks[6]->tick == emux_spu_tick &&
		clocks[7]->tick == emux_timer_tick;
#endif
	slow_slot_mask = 0;
	for (i = 0; i < num_clocks; i++)
		clocks[i]->enable_watch = NULL;
	if (fast_eight_layout) {
		for (i = 1; i <= 4; i++) {
			struct clock *clock = clocks[i];
			/* Only clocks opting into watched enable transitions can
			 * participate. Other members always take the scalar branch. */
			if (i == 3)
				continue;
			if (!clock->watchable_enable) {
				slow_slot_mask |= 1u << i;
				continue;
			}
			clock->enable_bit = 1u << i;
			clock->enable_watch = &slow_slot_mask;
			clock_set_enabled(clock, clock->enabled);
		}
	}

	/* Initialize current cycle and start time */
	current_cycle = 0.0f;
	start_time = clock_now();
	next_pace_cycle = pace_interval;
	num_remaining_cycles = 0.0f;

	/* Reset all clock remaining cycles */
	for (i = 0; i < num_clocks; i++) {
		clocks[i]->num_remaining_cycles = 0.0f;
		clocks[i]->periodic_ticks = 0;
	}
}

static inline float clock_tick_regular_with(struct clock *clock, float elapsed,
	float earliest, clock_tick_t callback)
{
	float remaining;
	if (!clock->enabled)
		return earliest;
	remaining = clock->num_remaining_cycles - elapsed;
	clock->num_remaining_cycles = remaining;
	if (remaining <= 0.0f) {
		current_clock = clock;
		callback(clock->data);
		if (!clock->enabled)
			return earliest;
		remaining = clock->num_remaining_cycles;
	}
	return (remaining < earliest) ? remaining : earliest;
}

static inline float clock_tick_regular(struct clock *clock, float elapsed, float earliest)
{
	return clock_tick_regular_with(clock, elapsed, earliest, clock->tick);
}

static inline float clock_tick_master_with(struct clock *clock, float elapsed,
	float earliest, clock_tick_t callback)
{
	float remaining = clock->num_remaining_cycles - elapsed;
	clock->periodic_due = remaining <= 0.0f;
	if (clock->periodic_due) {
		remaining += clock->div;
		clock->periodic_ticks++;
		if (clock->enabled)
			callback(clock->data);
	}
	clock->num_remaining_cycles = remaining;
	return (remaining < earliest) ? remaining : earliest;
}

static inline float clock_tick_master(struct clock *clock, float elapsed, float earliest)
{
	return clock_tick_master_with(clock, elapsed, earliest, clock->tick);
}

static inline void clock_tick_follower(struct clock *clock, struct clock *master)
{
	if (clock->enabled && master->periodic_due)
		clock->tick(clock->data);
}

static inline float clock_tick_one(struct clock *clock, float elapsed,
	float earliest)
{
	struct clock *master = clock->periodic_master;
	if (!master)
		return clock_tick_regular(clock, elapsed, earliest);
	if (master == clock)
		return clock_tick_master(clock, elapsed, earliest);
	clock_tick_follower(clock, master);
	return earliest;
}

static inline float clock_tick_eight(float elapsed, float earliest)
{
	struct clock **c = clocks;
	earliest = clock_tick_regular(c[0], elapsed, earliest);
	if (__builtin_expect((slow_slot_mask & 0x16u) == 0 &&
		!c[3]->enabled, true)) {
		/* These callbacks cannot change any tracked enables here:
		 * slots 1/2/4 are off and the master only records phase. */
		earliest = clock_tick_master(c[3], elapsed, earliest);
	} else {
		earliest = clock_tick_regular(c[1], elapsed, earliest);
		earliest = clock_tick_regular(c[2], elapsed, earliest);
		earliest = clock_tick_master(c[3], elapsed, earliest);
		earliest = clock_tick_regular(c[4], elapsed, earliest);
	}
	earliest = clock_tick_regular(c[5], elapsed, earliest);
	earliest = clock_tick_regular(c[6], elapsed, earliest);
	clock_tick_follower(c[7], c[3]);
	return earliest;
}

#ifdef EMUX_PSX_FAST_TICKS
/* Private countdown cache for the built-in PSX field runner.
 * Other devices do not access these countdowns. Publish them before
 * their callbacks and at the end of the field; each subtraction,
 * addition and ordered dispatch is otherwise identical.
 */
static inline float clock_tick_cached(struct clock *clock, float elapsed,
	float earliest, float *countdown, clock_tick_t callback)
{
	if (!clock->enabled)
		return earliest;
	float remaining = *countdown - elapsed;
	if (remaining <= 0.0f) {
		clock->num_remaining_cycles = remaining;
		current_clock = clock;
		callback(clock->data);
		remaining = clock->num_remaining_cycles;
		if (!clock->enabled) {
			*countdown = remaining;
			return earliest;
		}
	}
	*countdown = remaining;
	return (remaining < earliest) ? remaining : earliest;
}

static inline float clock_tick_direct(struct clock *const *c, float elapsed,
	float earliest, float *pad, float *gpu, float *spu, bool *due)
{
	earliest = clock_tick_regular_with(c[0], elapsed, earliest, emux_r3051_tick);
	bool visit_slow = (slow_slot_mask & 0x16u) != 0 || c[3]->enabled;
	if (visit_slow) {
		earliest = clock_tick_regular(c[1], elapsed, earliest);
		earliest = clock_tick_regular(c[2], elapsed, earliest);
	}
	float p = *pad - elapsed;
	*due = p <= 0.0f;
	if (*due) {
		p += c[3]->div;
		c[3]->periodic_ticks++;
		if (c[3]->enabled)
			emux_psx_ctrl_tick(c[3]->data);
	}
	*pad = p;
	earliest = (p < earliest) ? p : earliest;
	if (visit_slow)
		earliest = clock_tick_regular(c[4], elapsed, earliest);
	earliest = clock_tick_cached(c[5], elapsed, earliest, gpu, emux_gpu_tick);
	earliest = clock_tick_cached(c[6], elapsed, earliest, spu, emux_spu_tick);
	if (c[7]->enabled && *due)
		emux_timer_tick(c[7]->data);
	return earliest;
}

#endif

void clock_tick_all(bool handle_delay)
{
	float elapsed = num_remaining_cycles;
	float num_cycles = machine_clock_rate;
	int64_t delay;
	int i = 0;
	int count = num_clocks;

	if (fast_eight_layout)
		num_cycles = clock_tick_eight(elapsed, num_cycles);
	else {
		/* Unroll the registered order in groups of four. Each clock still
		 * observes enable/disable changes by every preceding callback.
		 */
		for (; i + 3 < count; i += 4) {
			num_cycles = clock_tick_one(clocks[i], elapsed, num_cycles);
			num_cycles = clock_tick_one(clocks[i + 1], elapsed, num_cycles);
			num_cycles = clock_tick_one(clocks[i + 2], elapsed, num_cycles);
			num_cycles = clock_tick_one(clocks[i + 3], elapsed, num_cycles);
		}
		for (; i < count; i++)
			num_cycles = clock_tick_one(clocks[i], elapsed, num_cycles);
	}

	num_remaining_cycles = num_cycles;
	if (!handle_delay)
		return;

	/* Keep pacing separate from device countdowns. A float epoch would
	 * lose single-cycle increments long before the end of a PSX second.
	 */
	current_cycle += num_cycles;
	if (current_cycle >= next_pace_cycle ||
		current_cycle >= machine_clock_rate) {
		delay = (int64_t)(current_cycle * mach_delay) -
			(clock_now() - start_time);
		if (delay >= 1000)
			usleep(delay / 1000);
		next_pace_cycle = current_cycle + pace_interval;
	}

	/* Start a new pacing epoch after one emulated second. */
	if (current_cycle >= machine_clock_rate) {
		start_time = clock_now();
		next_pace_cycle = pace_interval;
		current_cycle -= machine_clock_rate;
	}
}

/* Avoid returning to the frontend for every scheduler step. The stop
 * predicate is still checked at the same boundaries as individual steps.
 */
void clock_run_until(bool (*stop)(void))
{
#ifdef EMUX_PSX_FAST_TICKS
	if (fast_eight_layout && fast_direct_layout) {
		struct clock **c = clocks;
		float elapsed = num_remaining_cycles;
		const float rate = machine_clock_rate;
		float pad = c[3]->num_remaining_cycles;
		float gpu = c[5]->num_remaining_cycles;
		float spu = c[6]->num_remaining_cycles;
		bool due = c[3]->periodic_due;
		while (!stop())
			elapsed = clock_tick_direct(c, elapsed, rate, &pad, &gpu, &spu, &due);
		c[3]->num_remaining_cycles = pad;
		c[3]->periodic_due = due;
		c[5]->num_remaining_cycles = gpu;
		c[6]->num_remaining_cycles = spu;
		num_remaining_cycles = elapsed;
		return;
	}
#endif
	if (fast_eight_layout) {
		float elapsed = num_remaining_cycles;
		float rate = machine_clock_rate;
		while (!stop())
			elapsed = clock_tick_eight(elapsed, rate);
		num_remaining_cycles = elapsed;
	} else {
		while (!stop())
			clock_tick_all(false);
	}
}

void clock_remove_all()
{
	free(clocks);
	clocks = NULL;
	num_clocks = 0;
	fast_eight_layout = false;
	machine_clock_rate = 0.0f;
}

