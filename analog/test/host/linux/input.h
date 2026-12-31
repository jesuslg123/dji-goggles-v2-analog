/* SPDX-License-Identifier: GPL-2.0-only */
/* The few names that view/analog_view.c takes from Linux, to compile it on a PC (test/test_draw_view.c). */
#include <stdint.h>
#include <sys/time.h>
struct input_event { struct timeval time; uint16_t type, code; int32_t value; };
#define EVIOCGRAB 0
#define EV_KEY 1
