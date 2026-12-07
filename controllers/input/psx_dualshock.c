#include <clock.h>
#include <controller.h>
#include <input.h>
#include <psx_pad.h>
#include <string.h>
#ifdef __LIBRETRO__
#include <libretro.h>
#endif
#include <util.h>
#include "psx_controller.h"

struct psx_dualshock {
	uint8_t counter;
	bool active;
	bool address_seen;
	bool analog_pad;
	bool analog_mode;
	bool config_mode;
	uint8_t command;
	uint8_t length;
	uint8_t reply[6];
	uint8_t rumble_map[6];
	uint8_t physical_stick[4];
	uint16_t physical_buttons;
	uint8_t stick[4]; /* Right X/Y, then left X/Y. */
	uint8_t keys;
	struct input_config stick_config;
	uint16_t state;
	struct input_config input_config;
};

static bool psx_dualshock_init(struct controller_instance *instance);
static void psx_dualshock_reset(struct controller_instance *instance);
static void psx_dualshock_deinit(struct controller_instance *instance);
static bool psx_dualshock_send(struct psx_peripheral *p, uint8_t *data);
static void psx_dualshock_receive(struct psx_peripheral *p, uint8_t data);
static void psx_dualshock_event(int, enum input_type, struct psx_dualshock *);

static struct input_desc input_descs[] = {
#ifndef __LIBRETRO__
	{ "Select Button", DEVICE_KEYBOARD, KEY_o },
	{ "L3/Joy-button", DEVICE_KEYBOARD, KEY_u },
	{ "R3/Joy-button", DEVICE_KEYBOARD, KEY_i },
	{ "Start Button", DEVICE_KEYBOARD, KEY_p },
	{ "Joypad Up", DEVICE_KEYBOARD, KEY_UP },
	{ "Joypad Right", DEVICE_KEYBOARD, KEY_RIGHT },
	{ "Joypad Down", DEVICE_KEYBOARD, KEY_DOWN },
	{ "Joypad Left", DEVICE_KEYBOARD, KEY_LEFT },
	{ "L2 Button", DEVICE_KEYBOARD, KEY_q },
	{ "R2 Button", DEVICE_KEYBOARD, KEY_e },
	{ "L1 Button", DEVICE_KEYBOARD, KEY_z },
	{ "R1 Button", DEVICE_KEYBOARD, KEY_x },
	{ "Triangle Button", DEVICE_KEYBOARD, KEY_w },
	{ "Circle Button", DEVICE_KEYBOARD, KEY_d },
	{ "X Button", DEVICE_KEYBOARD, KEY_s },
	{ "Square Button", DEVICE_KEYBOARD, KEY_a }
#else
	{ NULL, RETRO_DEVICE_JOYPAD, PRT(0) | RETRO_DEVICE_ID_JOYPAD_SELECT },
	{ NULL, RETRO_DEVICE_JOYPAD, PRT(0) | RETRO_DEVICE_ID_JOYPAD_L3 },
	{ NULL, RETRO_DEVICE_JOYPAD, PRT(0) | RETRO_DEVICE_ID_JOYPAD_R3 },
	{ NULL, RETRO_DEVICE_JOYPAD, PRT(0) | RETRO_DEVICE_ID_JOYPAD_START },
	{ NULL, RETRO_DEVICE_JOYPAD, PRT(0) | RETRO_DEVICE_ID_JOYPAD_UP },
	{ NULL, RETRO_DEVICE_JOYPAD, PRT(0) | RETRO_DEVICE_ID_JOYPAD_RIGHT },
	{ NULL, RETRO_DEVICE_JOYPAD, PRT(0) | RETRO_DEVICE_ID_JOYPAD_DOWN },
	{ NULL, RETRO_DEVICE_JOYPAD, PRT(0) | RETRO_DEVICE_ID_JOYPAD_LEFT },
	{ NULL, RETRO_DEVICE_JOYPAD, PRT(0) | RETRO_DEVICE_ID_JOYPAD_L2 },
	{ NULL, RETRO_DEVICE_JOYPAD, PRT(0) | RETRO_DEVICE_ID_JOYPAD_R2 },
	{ NULL, RETRO_DEVICE_JOYPAD, PRT(0) | RETRO_DEVICE_ID_JOYPAD_L1 },
	{ NULL, RETRO_DEVICE_JOYPAD, PRT(0) | RETRO_DEVICE_ID_JOYPAD_R1 },
	{ NULL, RETRO_DEVICE_JOYPAD, PRT(0) | RETRO_DEVICE_ID_JOYPAD_X },
	{ NULL, RETRO_DEVICE_JOYPAD, PRT(0) | RETRO_DEVICE_ID_JOYPAD_A },
	{ NULL, RETRO_DEVICE_JOYPAD, PRT(0) | RETRO_DEVICE_ID_JOYPAD_B },
	{ NULL, RETRO_DEVICE_JOYPAD, PRT(0) | RETRO_DEVICE_ID_JOYPAD_Y }
#endif
};

#ifndef __LIBRETRO__
/* Keyboard fallback for the analog axes; the arrows remain the D-pad. */
static struct input_desc stick_descs[] = {
	{ "Right stick left", DEVICE_KEYBOARD, KEY_j },
	{ "Right stick right", DEVICE_KEYBOARD, KEY_l },
	{ "Right stick up", DEVICE_KEYBOARD, KEY_k },
	{ "Right stick down", DEVICE_KEYBOARD, KEY_m },
	{ "Left stick left", DEVICE_KEYBOARD, KEY_f },
	{ "Left stick right", DEVICE_KEYBOARD, KEY_h },
	{ "Left stick up", DEVICE_KEYBOARD, KEY_t },
	{ "Left stick down", DEVICE_KEYBOARD, KEY_g }
};

static void psx_update_axis(struct psx_dualshock *ds, unsigned int axis)
{
	unsigned int directions = (ds->keys >> (axis * 2)) & 3;

	ds->stick[axis] = directions == 1 ? 0 : directions == 2 ? 255 :
		directions == 3 ? 128 : ds->physical_stick[axis];
}

static void psx_gamepad_event(enum gamepad_control control, int16_t value,
	input_data_t *data)
{
	struct psx_dualshock *ds = data;

	if (control <= GAMEPAD_LY) {
		ds->physical_stick[control] = ((int)value + 32768) >> 8;
		psx_update_axis(ds, control);
	} else {
		unsigned int button = 1u << (control - GAMEPAD_SELECT);

		if (value)
			ds->physical_buttons &= ~button;
		else
			ds->physical_buttons |= button;
	}
}

static void psx_stick_event(int id, enum input_type type, input_data_t *data)
{
	struct psx_dualshock *ds = data;
	unsigned int axis = id / 2;

	if (type == EVENT_BUTTON_DOWN)
		ds->keys |= 1u << id;
	else
		ds->keys &= ~(1u << id);
	psx_update_axis(ds, axis);
}
#endif

static void psx_dualshock_command(struct psx_dualshock *ds, uint8_t command)
{
	bool config = ds->config_mode;

	ds->command = command;
	ds->length = config || ds->analog_mode ? 9 : 5;
	memset(ds->reply, 0, sizeof(ds->reply));

	switch (command) {
	case 0x42:
	case 0x43:
		if (command == 0x43 && !ds->analog_pad)
			break;
		if (!(config && command == 0x43)) {
			ds->reply[0] = ds->state & ds->physical_buttons;
			ds->reply[1] = (ds->state & ds->physical_buttons) >> 8;
			memcpy(&ds->reply[2], ds->stick, sizeof(ds->stick));
		}
		return;
	case 0x44: /* Select analog/digital mode. */
	case 0x46: /* Query actuator capabilities. */
	case 0x48:
	case 0x4c: /* Query mode identifier. */
		if (config)
			return;
		break;
	case 0x45: /* Query controller capabilities and current mode. */
		if (config) {
			ds->reply[0] = 1;
			ds->reply[1] = 2;
			ds->reply[2] = ds->analog_mode;
			ds->reply[3] = 2;
			ds->reply[4] = 1;
			return;
		}
		break;
	case 0x47:
		if (config) {
			ds->reply[2] = 2;
			ds->reply[4] = 1;
			return;
		}
		break;
	case 0x4d:
		if (config) {
			memcpy(ds->reply, ds->rumble_map, sizeof(ds->reply));
			return;
		}
		break;
	}

	/* The ID is already on the wire. Do not ACK an unsupported command. */
	ds->length = 2;
}

bool psx_dualshock_send(struct psx_peripheral *peripheral, uint8_t *data)
{
	struct psx_dualshock *ds = peripheral->priv_data;

	if (!ds->active)
		return false;

	switch (ds->counter) {
	case 0: *data = 0xff; break;
	case 1:
		*data = ds->config_mode ? 0xf3 : ds->analog_mode ? 0x73 : 0x41;
		break;
	case 2: *data = 0x5a; break;
	default:
		if (ds->analog_pad)
			*data = ds->reply[ds->counter - 3];
		else
			*data = ds->state >> ((ds->counter - 3) * 8);
		break;
	}
	ds->counter++;
	/* Address alone has no command length yet. */
	ds->active = ds->counter == 1 || ds->counter < ds->length;
	return ds->active;
}

static void psx_dualshock_deselect(struct psx_peripheral *peripheral)
{
	struct psx_dualshock *ds = peripheral->priv_data;

	ds->active = false;
	ds->address_seen = false;
	ds->counter = 0;
}

void psx_dualshock_receive(struct psx_peripheral *peripheral, uint8_t data)
{
	struct psx_dualshock *ds = peripheral->priv_data;
	static const uint8_t actuator[2][4] = {
		{ 1, 2, 0, 10 }, { 1, 1, 1, 20 }
	};

	/* Only the first byte under /ATT addresses a controller. */
	if (!ds->address_seen) {
		ds->address_seen = true;
		ds->active = data == 0x01;
	} else if (ds->active && ds->counter == 1) {
		psx_dualshock_command(ds, data);
	} else if (ds->active && ds->counter == 3) {
		switch (ds->command) {
		case 0x43:
			if (data <= 1)
				ds->config_mode = data;
			break;
		case 0x44:
			if (data <= 1)
				ds->analog_mode = data;
			break;
		case 0x46:
			if (data < ARRAY_SIZE(actuator))
				memcpy(&ds->reply[2], actuator[data], sizeof(actuator[0]));
			break;
		case 0x48:
			ds->reply[4] = data <= 1;
			break;
		case 0x4c:
			ds->reply[3] = data == 0 ? 4 : data == 1 ? 7 : 0;
			break;
		}
	}
	if (ds->active && ds->command == 0x4d && ds->counter >= 3)
		ds->rumble_map[ds->counter - 3] = data;
}

void psx_pad_enable_analog(struct controller_instance *instance)
{
	struct psx_peripheral *peripheral = instance->priv_data;
	struct psx_dualshock *ds = peripheral->priv_data;

	ds->analog_pad = true;
#ifndef __LIBRETRO__
	ds->stick_config = (struct input_config) {
		.name = "psx_dualshock_sticks",
		.descs = stick_descs,
		.num_descs = ARRAY_SIZE(stick_descs),
		.data = ds,
		.callback = psx_stick_event,
		.gamepad_callback = psx_gamepad_event
	};
	input_register(&ds->stick_config, false);
#endif
}

void psx_dualshock_event(int id, enum input_type type, struct psx_dualshock *ds)
{
	/* Save button state (0 = pressed, 1 = released) */
	ds->state |= (1 << id);
	if (type == EVENT_BUTTON_DOWN)
		ds->state &= ~(1 << id);
}

bool psx_dualshock_init(struct controller_instance *instance)
{
	struct controller_instance *psx_ctrl_instance;
	struct psx_peripheral *peripheral;
	struct psx_dualshock *ds;
	struct input_config *input_config;
	struct resource *res;

	/* Allocate peripheral structure */
	instance->priv_data = calloc(1, sizeof(struct psx_peripheral));
	peripheral = instance->priv_data;

	/* Fill port */
	res = resource_get("port",
		RESOURCE_PORT,
		instance->resources,
		instance->num_resources);
	peripheral->port = res->data.port.start;

	/* Fill send/receive handlers */
	peripheral->send = psx_dualshock_send;
	peripheral->deselect = psx_dualshock_deselect;
	peripheral->receive = psx_dualshock_receive;

	/* Get PSX controller instance from machine data and register to it */
	psx_ctrl_instance = instance->mach_data;
	psx_ctrl_add(psx_ctrl_instance, peripheral);

	/* Allocate peripheral private data */
	peripheral->priv_data = calloc(1, sizeof(struct psx_dualshock));
	ds = peripheral->priv_data;

	/* Initialize input configuration */
	input_config = &ds->input_config;
	input_config->name = instance->controller_name;
	input_config->descs = input_descs;
	input_config->num_descs = ARRAY_SIZE(input_descs);
	input_config->data = ds;
	input_config->callback = (input_cb_t)psx_dualshock_event;
	input_register(input_config, true);

	return true;
}

void psx_dualshock_reset(struct controller_instance *instance)
{
	struct psx_peripheral *peripheral = instance->priv_data;
	struct psx_dualshock *ds = peripheral->priv_data;

	/* Reset data */
	psx_dualshock_deselect(peripheral);
	ds->state = 0xffff;
	ds->config_mode = false;
	ds->analog_mode = false;
	ds->keys = 0;
	ds->physical_buttons = 0xffff;
	memset(ds->physical_stick, 0x80, sizeof(ds->physical_stick));
	memset(ds->stick, 0x80, sizeof(ds->stick));
	memset(ds->rumble_map, 0xff, sizeof(ds->rumble_map));
}

void psx_dualshock_deinit(struct controller_instance *instance)
{
	struct psx_peripheral *peripheral = instance->priv_data;
	struct psx_dualshock *ds = peripheral->priv_data;
#ifndef __LIBRETRO__
	if (ds->analog_pad)
		input_unregister(&ds->stick_config);
#endif
	input_unregister(&ds->input_config);
	free(peripheral->priv_data);
	free(peripheral);
}

CONTROLLER_START(psx_dualshock)
	.init = psx_dualshock_init,
	.reset = psx_dualshock_reset,
	.deinit = psx_dualshock_deinit
CONTROLLER_END

