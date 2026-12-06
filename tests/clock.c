#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <clock.h>

#define DEVICES 7
#define PASSES 10000

struct test_state {
	struct clock clocks[DEVICES];
	unsigned int trace[PASSES * (DEVICES + 1)];
	unsigned int len;
	uint32_t random;
	bool grouped;
};

struct test_device {
	struct test_state *state;
	int index;
};

static bool periodic(int index)
{
	return index == 1 || index == 4 || index == 6;
}

static void tick(clock_data_t *data)
{
	struct test_device *device = data;
	struct test_state *s = device->state;
	unsigned int action;
	int target;

	s->trace[s->len++] = device->index;
	s->random = s->random * 1664525u + 1013904223u;
	action = s->random >> 16;
	target = (action >> 3) % DEVICES;

	if (!periodic(target)) {
		if ((action & 7) == 1)
			s->clocks[target].enabled = true;
		if ((action & 7) == 2)
			s->clocks[target].enabled = false;
	}

	if (periodic(device->index)) {
		if (!s->grouped)
			clock_consume(1);
	} else
		clock_consume((action >> 8) % 11 + 1);
}

static void run(struct test_state *s, bool grouped)
{
	struct test_device devices[DEVICES];
	int i;

	s->random = 17;
	s->grouped = grouped;
	for (i = 0; i < DEVICES; i++) {
		devices[i].state = s;
		devices[i].index = i;
		s->clocks[i].enabled = true;
		s->clocks[i].rate = periodic(i) ? 33868800.0f : 53222400.0f;
		s->clocks[i].tick = tick;
		s->clocks[i].data = &devices[i];
		if (grouped && periodic(i))
			clock_add_periodic(&s->clocks[i]);
		else
			clock_add(&s->clocks[i]);
	}
	clock_reset();

	for (i = 0; i < PASSES; i++) {
		if (i % 79 == 0)
			s->clocks[2].enabled = i % 2 == 0;
		s->trace[s->len++] = DEVICES;
		clock_tick_all(false);
	}
	clock_remove_all();
}

int main(void)
{
	static struct test_state scalar;
	static struct test_state grouped;

	run(&scalar, false);
	run(&grouped, true);
	assert(scalar.len == grouped.len);
	assert(!memcmp(scalar.trace, grouped.trace,
		scalar.len * sizeof(scalar.trace[0])));
	return 0;
}
