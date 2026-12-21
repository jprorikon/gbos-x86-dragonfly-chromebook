// SPDX-License-Identifier: Apache-2.0
/*
 * tplog: what a touchpad reports, for tuning Android's touchpad gesture settings (IDC gestureProp lines). Reads the evdev node
 * (no grab, so Android keeps getting every event) and writes, to stdout:
 *   - the axis ranges and resolutions (EVIOCGABS) and the input properties,
 *   - one line per physical click: BTN_LEFT down/up with every touching finger's pressure, touch major/minor and position,
 *   - one line per contact when it lifts: duration, travel, min/max pressure and touch major, and whether a click happened.
 * Stops after MAX_SECONDS or MAX_CONTACTS. Static, no libc beyond the kernel ABI it needs.
 *   tplog /dev/input/eventN [seconds] [contacts]
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define SLOTS 10
#ifndef INPUT_PROP_PRESSUREPAD
#define INPUT_PROP_PRESSUREPAD 0x07	/* newer kernels: a pressure pad (haptic touchpad) */
#endif

struct contact {
	int id, active, clicked;
	int x, y, x0, y0, pressure, major, minor;
	int pmin, pmax, majmax;
	double travel, t0;
	int lx, ly;
};

static double now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static void axis(int fd, int code, const char *name)
{
	struct input_absinfo a;

	if (ioctl(fd, EVIOCGABS(code), &a) == 0)
		printf("axis %-18s min %6d max %6d res %4d fuzz %d flat %d\n", name, a.minimum, a.maximum, a.resolution, a.fuzz,
		       a.flat);
}

int main(int argc, char **argv)
{
	struct contact c[SLOTS];
	struct input_event ev[64];
	unsigned long props = 0;
	char name[128] = "?";
	int fd, slot = 0, btn = 0, contacts = 0, max_contacts, i;
	double t_end, start;

	if (argc < 2) {
		fprintf(stderr, "usage: %s /dev/input/eventN [seconds] [contacts]\n", argv[0]);
		return 2;
	}
	fd = open(argv[1], O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		printf("open %s: %s\n", argv[1], strerror(errno));
		return 1;
	}
	start = now();
	t_end = start + (argc > 2 ? atof(argv[2]) : 900);
	max_contacts = argc > 3 ? atoi(argv[3]) : 400;
	ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);
	ioctl(fd, EVIOCGPROP(sizeof(props)), &props);
	printf("device %s (%s), input properties 0x%lx%s%s\n", argv[1], name, props, (props & (1 << INPUT_PROP_BUTTONPAD)) ? " buttonpad" : "",
	       (props & (1 << INPUT_PROP_PRESSUREPAD)) ? " pressurepad" : "");
	axis(fd, ABS_X, "ABS_X");
	axis(fd, ABS_Y, "ABS_Y");
	axis(fd, ABS_PRESSURE, "ABS_PRESSURE");
	axis(fd, ABS_MT_POSITION_X, "ABS_MT_POSITION_X");
	axis(fd, ABS_MT_POSITION_Y, "ABS_MT_POSITION_Y");
	axis(fd, ABS_MT_PRESSURE, "ABS_MT_PRESSURE");
	axis(fd, ABS_MT_TOUCH_MAJOR, "ABS_MT_TOUCH_MAJOR");
	axis(fd, ABS_MT_TOUCH_MINOR, "ABS_MT_TOUCH_MINOR");
	axis(fd, ABS_MT_ORIENTATION, "ABS_MT_ORIENTATION");
	fflush(stdout);
	memset(c, 0, sizeof(c));
	for (i = 0; i < SLOTS; i++)
		c[i].id = -1;

	while (now() < t_end && contacts < max_contacts) {
		struct pollfd p = { fd, POLLIN, 0 };
		ssize_t n;

		if (poll(&p, 1, 1000) <= 0)
			continue;
		n = read(fd, ev, sizeof(ev));
		if (n <= 0)
			break;
		for (i = 0; i < (int)(n / sizeof(ev[0])); i++) {
			struct input_event *e = &ev[i];
			struct contact *s = &c[slot];

			if (e->type == EV_ABS) {
				switch (e->code) {
				case ABS_MT_SLOT:
					slot = e->value >= 0 && e->value < SLOTS ? e->value : 0;
					break;
				case ABS_MT_TRACKING_ID:
					if (e->value >= 0) {
						memset(s, 0, sizeof(*s));
						s->id = e->value;
						s->active = 1;
						s->pmin = 1 << 30;
						s->t0 = now();
						s->x0 = s->lx = -1;
						s->clicked = btn;
					} else if (s->active) {
						printf("contact %d: %.2f s, travel %.0f, pressure %d..%d, touch major max %d, start (%d,%d) end (%d,%d)%s\n",
						       s->id, now() - s->t0, s->travel, s->pmin == 1 << 30 ? 0 : s->pmin, s->pmax, s->majmax, s->x0,
						       s->y0, s->x, s->y, s->clicked ? ", clicked" : "");
						s->active = 0;
						s->id = -1;
						contacts++;
						fflush(stdout);
					}
					break;
				case ABS_MT_POSITION_X:
					s->x = e->value;
					break;
				case ABS_MT_POSITION_Y:
					s->y = e->value;
					break;
				case ABS_MT_PRESSURE:
					s->pressure = e->value;
					if (e->value < s->pmin)
						s->pmin = e->value;
					if (e->value > s->pmax)
						s->pmax = e->value;
					break;
				case ABS_MT_TOUCH_MAJOR:
					s->major = e->value;
					if (e->value > s->majmax)
						s->majmax = e->value;
					break;
				case ABS_MT_TOUCH_MINOR:
					s->minor = e->value;
					break;
				}
			} else if (e->type == EV_KEY && e->code == BTN_LEFT) {
				int j;

				btn = e->value;
				printf("%.2f s: BTN_LEFT %s:", now() - start, btn ? "down" : "up");
				for (j = 0; j < SLOTS; j++)
					if (c[j].active) {
						if (btn)
							c[j].clicked = 1;
						printf(" [slot %d pressure %d major %d minor %d at (%d,%d)]", j, c[j].pressure, c[j].major,
						       c[j].minor, c[j].x, c[j].y);
					}
				printf("\n");
				fflush(stdout);
			} else if (e->type == EV_SYN && e->code == SYN_REPORT) {
				int j;

				for (j = 0; j < SLOTS; j++)
					if (c[j].active) {
						if (c[j].x0 < 0) {
							c[j].x0 = c[j].x;
							c[j].y0 = c[j].y;
						} else if (c[j].lx >= 0) {
							c[j].travel += hypot(c[j].x - c[j].lx, c[j].y - c[j].ly);
						}
						c[j].lx = c[j].x;
						c[j].ly = c[j].y;
					}
			}
		}
	}
	printf("done after %.0f s, %d contacts\n", now() - start, contacts);
	return 0;
}
