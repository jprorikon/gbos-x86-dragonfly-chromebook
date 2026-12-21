// SPDX-License-Identifier: Apache-2.0
/*
 * tpfix: forward a touchpad through uinput, turning contacts the kernel marks as palms (ABS_MT_TOOL_TYPE = MT_TOOL_PALM) back into
 * fingers while they press the pad.
 *
 * Why: the HP Elite Dragonfly Chromebook's haptic touchpad (ELAN2703 04F3:323B, hid-multitouch) reports the pressing finger with
 * Confidence = 0 once it clicks, which hid-multitouch turns into MT_TOOL_PALM. Android's touchpad stack drops palm contacts before
 * its gesture library (HardwareStateConverter), so the finger that holds the click never moves the pointer: a one-finger
 * press-and-drag does nothing and only a second finger drags.
 *
 * How: the real device is grabbed (EVIOCGRAB) and a uinput device with the same name (+ " gbos"), bus, vendor, product, version,
 * properties and axes replaces it, so Android's per-device IDC (Vendor_04f3_Product_323b.idc) applies to it. Events are forwarded
 * frame by frame (up to SYN_REPORT); a slot's MT_TOOL_PALM becomes MT_TOOL_FINGER while BTN_LEFT is down in or before that frame,
 * and stays a finger until that contact lifts. Palms that never press (a resting palm) are passed on as they are.
 * The finger-count keys (BTN_TOOL_FINGER/DOUBLETAP/TRIPLETAP/QUADTAP/QUINTTAP, Android's touch_cnt) are also made to agree with
 * the contacts the frame really has: when they claim more contacts than there are slots in use, the gesture library treats the
 * extra ones as fingers it cannot see.
 * Counts go to stdout every 5 minutes and at exit; every click logs the finger-count key, the slots in use and their tool types.
 * If uinput cannot be set up the real device is left untouched.
 *   tpfix /dev/input/eventN [record.bin [max_MiB]]
 * With record.bin every forwarded event (what Android reads, as struct input_event with the kernel's timestamps) is also written
 * there, up to max_MiB (default 64), for tools/tpreplay to replay through the gesture library offline.
 *   tpfix --filter < events > events     (tools/tpfix/test.py: the frame logic alone, no uinput; log on stderr)
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define SLOTS 16
#define FRAME_MAX 512
#define BITS_LONG (sizeof(long) * 8)
#define NLONGS(n) (((n) + BITS_LONG - 1) / BITS_LONG)
#define TEST(b, a) (((a)[(b) / BITS_LONG] >> ((b) % BITS_LONG)) & 1)

static volatile sig_atomic_t stop;
static FILE *logf;
static void on_signal(int s) { (void)s; stop = 1; }

static double now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

struct stats {
	long frames, palm_tool_events, palm_rewritten, palm_passed, clicks, clicks_with_palm, count_mismatch, count_mismatch_pressed;
};

/* finger-count keys, by count */
static const int tool_keys[6] = { 0, BTN_TOOL_FINGER, BTN_TOOL_DOUBLETAP, BTN_TOOL_TRIPLETAP, BTN_TOOL_QUADTAP, BTN_TOOL_QUINTTAP };
static int tool_index(int code)
{
	int i;

	for (i = 1; i < 6; i++)
		if (tool_keys[i] == code)
			return i;
	return 0;
}

static void report(const struct stats *st, const char *when)
{
	fprintf(logf, "%s: %ld frames, %ld clicks (%ld with the pressing contact marked palm), palm tool events %ld: %ld turned into fingers, "
	       "%ld passed on; finger-count keys disagreeing with the slots in %ld frames (%ld while pressed), corrected\n", when,
	       st->frames, st->clicks, st->clicks_with_palm, st->palm_tool_events, st->palm_rewritten, st->palm_passed,
	       st->count_mismatch, st->count_mismatch_pressed);
	fflush(logf);
}

static int setup_uinput(int in, int *out_fd)
{
	unsigned long ev[NLONGS(EV_CNT)] = { 0 }, key[NLONGS(KEY_CNT)] = { 0 }, abs[NLONGS(ABS_CNT)] = { 0 },
		      msc[NLONGS(MSC_CNT)] = { 0 }, prop[NLONGS(INPUT_PROP_CNT)] = { 0 };
	struct uinput_setup us;
	struct input_id id;
	char name[UINPUT_MAX_NAME_SIZE] = "";
	int fd, i;

	if (ioctl(in, EVIOCGBIT(0, sizeof(ev)), ev) < 0 || ioctl(in, EVIOCGID, &id) < 0)
		return -1;
	ioctl(in, EVIOCGBIT(EV_KEY, sizeof(key)), key);
	ioctl(in, EVIOCGBIT(EV_ABS, sizeof(abs)), abs);
	ioctl(in, EVIOCGBIT(EV_MSC, sizeof(msc)), msc);
	ioctl(in, EVIOCGPROP(sizeof(prop)), prop);
	ioctl(in, EVIOCGNAME(sizeof(name) - 6), name);

	fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		fprintf(logf, "open /dev/uinput: %s\n", strerror(errno));
		return -1;
	}
	for (i = 0; i < EV_CNT; i++)
		if (TEST(i, ev) && i != EV_SYN && ioctl(fd, UI_SET_EVBIT, i) < 0)
			goto fail;
	for (i = 0; i < KEY_CNT; i++)
		if (TEST(i, key) && ioctl(fd, UI_SET_KEYBIT, i) < 0)
			goto fail;
	for (i = 0; i < MSC_CNT; i++)
		if (TEST(i, msc) && ioctl(fd, UI_SET_MSCBIT, i) < 0)
			goto fail;
	for (i = 0; i < INPUT_PROP_CNT; i++)
		if (TEST(i, prop) && ioctl(fd, UI_SET_PROPBIT, i) < 0)
			goto fail;
	for (i = 0; i < ABS_CNT; i++) {
		struct uinput_abs_setup a;

		if (!TEST(i, abs))
			continue;
		memset(&a, 0, sizeof(a));
		a.code = i;
		if (ioctl(in, EVIOCGABS(i), &a.absinfo) < 0 || ioctl(fd, UI_SET_ABSBIT, i) < 0 || ioctl(fd, UI_ABS_SETUP, &a) < 0)
			goto fail;
	}
	memset(&us, 0, sizeof(us));
	us.id = id;
	snprintf(us.name, sizeof(us.name), "%s gbos", name);
	if (ioctl(fd, UI_DEV_SETUP, &us) < 0 || ioctl(fd, UI_DEV_CREATE) < 0)
		goto fail;
	fprintf(logf, "uinput device \"%s\" (bus %04x vendor %04x product %04x) created\n", us.name, id.bustype, id.vendor, id.product);
	*out_fd = fd;
	return 0;
fail:
	fprintf(logf, "uinput setup failed: %s\n", strerror(errno));
	close(fd);
	return -1;
}

int main(int argc, char **argv)
{
	struct input_event frame[FRAME_MAX];
	int slot_tool[SLOTS], slot_sticky[SLOTS], slot_active[SLOTS] = { 0 }, kernel_keys[6] = { 0 }, out_keys[6] = { 0 };
	struct stats st = { 0 };
	int in, out = -1, n = 0, slot = 0, btn = 0, i;
	double next_report, next_flush = 0;
	FILE *rec = NULL;
	long rec_left = 0;

	if (argc < 2) {
		fprintf(stderr, "usage: %s /dev/input/eventN [record.bin [max_MiB]]\n", argv[0]);
		return 2;
	}
	logf = stdout;
	setvbuf(stdout, NULL, _IOLBF, 0);
	if (!strcmp(argv[1], "--filter")) {
		logf = stderr;
		in = 0;
		out = 1;
		goto forward;
	}
	in = open(argv[1], O_RDONLY | O_CLOEXEC);
	if (in < 0) {
		fprintf(logf, "open %s: %s\n", argv[1], strerror(errno));
		return 1;
	}
	if (setup_uinput(in, &out) < 0) {
		fprintf(logf, "leaving %s as it is\n", argv[1]);
		return 1;
	}
	usleep(200 * 1000);	/* let the new device settle before taking the real one away */
	if (ioctl(in, EVIOCGRAB, 1) < 0) {
		fprintf(logf, "EVIOCGRAB %s: %s; leaving it as it is\n", argv[1], strerror(errno));
		ioctl(out, UI_DEV_DESTROY);
		return 1;
	}
	fprintf(logf, "%s grabbed; forwarding\n", argv[1]);
	if (argc >= 3) {
		rec = fopen(argv[2], "wb");
		if (!rec)
			fprintf(logf, "record %s: %s; not recording\n", argv[2], strerror(errno));
		else {
			rec_left = (argc >= 4 ? atol(argv[3]) : 64) * 1024L * 1024L;
			setvbuf(rec, NULL, _IOFBF, 1 << 16);
			fprintf(logf, "recording forwarded events to %s (up to %ld MiB)\n", argv[2], rec_left >> 20);
		}
	}
forward:
	signal(SIGTERM, on_signal);
	signal(SIGINT, on_signal);
	for (i = 0; i < SLOTS; i++)
		slot_tool[i] = MT_TOOL_FINGER, slot_sticky[i] = 0;
	next_report = now() + 300;

	while (!stop) {
		struct input_event e;
		ssize_t r = read(in, &e, sizeof(e));

		if (r != sizeof(e)) {
			if (r < 0 && errno == EINTR)
				continue;
			if (r == 0 && in == 0)
				break;	/* --filter: end of input */
			fprintf(logf, "read %s: %s\n", argv[1], r < 0 ? strerror(errno) : "short read");
			break;
		}
		if (n < FRAME_MAX)
			frame[n++] = e;
		if (e.type == EV_KEY && e.code == BTN_LEFT && e.value != 2) {
			if (e.value && !btn)
				st.clicks++;
			btn = e.value;
		}
		if (!(e.type == EV_SYN && e.code == SYN_REPORT) && n < FRAME_MAX)
			continue;

		/* A whole frame: rewrite the palm tool type of contacts that began as fingers (or press), then forward it. */
		{
			int s = slot, newc[SLOTS] = { 0 }, down_edge = 0;

			for (i = 0; i < n; i++) {
				struct input_event *f = &frame[i];

				if (f->type == EV_KEY && f->code == BTN_LEFT && f->value == 1)
					down_edge = 1;
				if (f->type == EV_KEY && tool_index(f->code) && f->value != 2)
					kernel_keys[tool_index(f->code)] = f->value;
				if (f->type != EV_ABS)
					continue;
				if (f->code == ABS_MT_SLOT) {
					s = f->value >= 0 && f->value < SLOTS ? f->value : 0;
				} else if (f->code == ABS_MT_TRACKING_ID) {
					if (f->value < 0) {
						slot_sticky[s] = 0;
						slot_active[s] = 0;
					} else {
						newc[s] = 1;
						slot_active[s] = 1;
					}
				} else if (f->code == ABS_MT_TOOL_TYPE) {
					slot_tool[s] = f->value;	/* the kernel's value, as evdev keeps it per slot */
					if (f->value == MT_TOOL_PALM) {
						st.palm_tool_events++;
						if (btn || (slot_sticky[s] && !newc[s])) {
							f->value = MT_TOOL_FINGER;
							st.palm_rewritten++;
						} else {
							st.palm_passed++;
						}
					}
				}
			}
			slot = s;
			/* a contact that starts as a finger stays one ("sticky") until it lifts */
			for (i = 0; i < SLOTS; i++)
				if (newc[i])
					slot_sticky[i] = slot_tool[i] != MT_TOOL_PALM;
			if (down_edge)
				for (i = 0; i < SLOTS; i++)
					if (slot_tool[i] == MT_TOOL_PALM) {
						st.clicks_with_palm++;
						break;
					}

			/* finger-count keys: what the kernel claims vs the slots in use; send the slots' count instead
			 * (only for a complete frame, one that ends with its SYN_REPORT) */
			if (frame[n - 1].type == EV_SYN && frame[n - 1].code == SYN_REPORT) {
				int active = 0, kcount = 0, want, j, m = 0;
				struct input_event syn = frame[n - 1];

				for (j = 0; j < SLOTS; j++)
					active += slot_active[j];
				for (j = 1; j < 6; j++)
					if (kernel_keys[j])
						kcount = j;
				want = active > 5 ? 5 : active;
				if (kcount != want) {
					st.count_mismatch++;
					if (btn)
						st.count_mismatch_pressed++;
				}
				if (down_edge) {
					fprintf(logf, "click: finger-count key says %d, slots in use %d, tools", kcount, active);
					for (j = 0; j < SLOTS; j++)
						if (slot_active[j])
							fprintf(logf, " [slot %d %s]", j, slot_tool[j] == MT_TOOL_PALM ? "palm" : "finger");
					fprintf(logf, "\n");
				}
				/* drop the kernel's finger-count key events from the frame (the SYN_REPORT is re-added last) */
				for (j = 0; j < n - 1; j++)
					if (!(frame[j].type == EV_KEY && tool_index(frame[j].code)))
						frame[m++] = frame[j];
				for (j = 1; j < 6 && m < FRAME_MAX - 1; j++) {
					int v = (j == want);

					if (out_keys[j] != v) {
						frame[m] = syn;
						frame[m].type = EV_KEY;
						frame[m].code = tool_keys[j];
						frame[m].value = v;
						out_keys[j] = v;
						m++;
					}
				}
				frame[m++] = syn;
				n = m;
			}
		}
		if (write(out, frame, n * sizeof(frame[0])) != (ssize_t)(n * sizeof(frame[0]))) {
			fprintf(logf, "write uinput: %s\n", strerror(errno));
			break;
		}
		if (rec) {
			size_t len = n * sizeof(frame[0]);

			if ((long)len > rec_left || fwrite(frame, len, 1, rec) != 1) {
				fprintf(logf, "recording stopped after %ld frames (%s)\n", st.frames, (long)len > rec_left ? "size limit" : strerror(errno));
				fclose(rec);
				rec = NULL;
			} else {
				rec_left -= len;
				if (now() >= next_flush) {	/* the log is on a FAT stick that may be pulled: keep it at most 2 s behind */
					fflush(rec);
					next_flush = now() + 2;
				}
			}
		}
		st.frames++;
		n = 0;
		if (now() >= next_report) {
			report(&st, "after 5 min");
			next_report = now() + 300;
		}
	}
	report(&st, "exit");
	if (rec)
		fclose(rec);
	if (in != 0) {
		ioctl(in, EVIOCGRAB, 0);
		ioctl(out, UI_DEV_DESTROY);
	}
	return 0;
}
