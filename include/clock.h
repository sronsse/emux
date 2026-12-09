#ifndef _CLOCK_H
#define _CLOCK_H

#include <stdbool.h>
#include <stdint.h>

typedef void clock_data_t;
typedef void (*clock_tick_t)(clock_data_t *data);

struct clock {
	float rate;
	float div;
	float num_remaining_cycles;
	bool enabled;
	unsigned int *enable_watch;
	unsigned int enable_bit;
	bool watchable_enable;
	struct clock *periodic_master;
	bool periodic_due;
	uint64_t periodic_ticks;
	clock_data_t *data;
	clock_tick_t tick;
};

/* Notify a clock's optional enable watcher without changing timing. */
static inline void clock_set_enabled(struct clock *clock, bool enabled)
{
	clock->enabled = enabled;
	if (clock->enable_watch) {
		if (enabled)
			*clock->enable_watch |= clock->enable_bit;
		else
			*clock->enable_watch &= ~clock->enable_bit;
	}
}

void clock_add(struct clock *clock);
/* Fixed period: callback must not consume cycles. Same-rate clocks share
 * a countdown without changing order. Disable a callback to skip delivery
 * without stopping the cadence or its tick count.
 */
void clock_add_periodic(struct clock *clock);

static inline uint64_t clock_periodic_ticks(struct clock *clock)
{
	return clock->periodic_master->periodic_ticks;
}
void clock_reset();
void clock_tick_all(bool handle_delay);
void clock_run_until(bool (*stop)(void));
void clock_remove_all();

extern struct clock *current_clock;

static inline void clock_consume(int num_cycles)
{
	/* Increase number of remaining clock cycles by desired amount */
	current_clock->num_remaining_cycles += num_cycles * current_clock->div;
}

#endif

