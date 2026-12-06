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

static void clock_register(struct clock *clock)
{
	int i;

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

void clock_reset()
{
	int i;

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

static inline float clock_tick_one(struct clock *clock, float elapsed,
	float earliest)
{
	float remaining;

	if (clock->periodic_master) {
		if (clock->periodic_master != clock) {
			if (clock->periodic_master->periodic_due && clock->enabled)
				clock->tick(clock->data);
			return earliest;
		}
		remaining = clock->num_remaining_cycles - elapsed;
		clock->periodic_due = remaining <= 0.0f;
		if (clock->periodic_due) {
			remaining += clock->div;
			clock->periodic_ticks++;
			if (clock->enabled)
				clock->tick(clock->data);
		}
		clock->num_remaining_cycles = remaining;
		return (remaining < earliest) ? remaining : earliest;
	}

	if (!clock->enabled)
		return earliest;

	remaining = clock->num_remaining_cycles - elapsed;
	clock->num_remaining_cycles = remaining;
	if (remaining <= 0.0f) {
		current_clock = clock;
		clock->tick(clock->data);
		if (!clock->enabled)
			return earliest;
		remaining = clock->num_remaining_cycles;
	}

	return (remaining < earliest) ? remaining : earliest;
}

void clock_tick_all(bool handle_delay)
{
	float elapsed = num_remaining_cycles;
	float num_cycles = machine_clock_rate;
	int64_t delay;
	int i = 0;
	int count = num_clocks;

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

void clock_remove_all()
{
	free(clocks);
	clocks = NULL;
	num_clocks = 0;
	machine_clock_rate = 0.0f;
}

