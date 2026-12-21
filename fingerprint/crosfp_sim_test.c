// SPDX-License-Identifier: Apache-2.0
/*
 * Host test of crosfp.h against a simulated ChromeOS fingerprint MCU: the EC host commands it uses
 * (GET_VERSION, GET_PROTOCOL_INFO, GET_CMD_VERSIONS, FP_INFO, FP_MODE, FP_FRAME, FP_TEMPLATE, FP_CONTEXT
 * v0/v1, FP_SEED, FP_ENC_STATUS, REBOOT_EC) and MKBP fingerprint events. Templates are "encrypted" by the
 * simulator as finger id + a tag of (seed, user id), so a template only loads under the seed and user id
 * it was made with, as on the real MCU.
 *
 *   cc -std=gnu11 -O2 -Wall -Wextra -Werror -o crosfp_sim_test crosfp_sim_test.c && ./crosfp_sim_test
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <stdarg.h>
#define CROSFP_HOST_TEST
#define GOODIX_LOGI(...) (printf("  I: " __VA_ARGS__), printf("\n"))
#define GOODIX_LOGW(...) (printf("  W: " __VA_ARGS__), printf("\n"))
#define GOODIX_LOGE(...) (printf("  E: " __VA_ARGS__), printf("\n"))

#define FAKE_FD 1000
static int mock_open(const char *path, int flags, ...);
static int mock_close(int fd);
static int mock_ioctl(int fd, unsigned long req, ...);
static long mock_read(int fd, void *buf, size_t n);
static int mock_poll(struct pollfd *p, nfds_t n, int timeout);
static int mock_usleep(unsigned int us) { (void)us; return 0; }

#define CROSFP_SYS_OPEN mock_open
#define CROSFP_SYS_CLOSE mock_close
#define CROSFP_SYS_IOCTL mock_ioctl
#define CROSFP_SYS_READ mock_read
#define CROSFP_SYS_POLL mock_poll
#define CROSFP_SYS_USLEEP mock_usleep

#define CROSFP_DIR "/tmp/crosfp_sim_test.d"
#define CROSFP_BOOT_ID "/tmp/crosfp_sim_test.boot_id"
void goodix_request_cancel_sim(void);
#include "crosfp.h"

/* ---- the simulated MCU ---- */
#define TSIZE 600
static struct {
	bool seed_set, rw;
	uint8_t seed[32];
	uint32_t userid[8];
	int ctx_version;	/* highest FP_CONTEXT version supported */
	uint32_t info_mask;	/* FP_INFO versions (bit n = vn): 0x3 old firmware, 0x8 2025+ firmware */
	bool ctx_v0_gone;	/* 2025+ firmware: FP_CONTEXT v1 only */
	bool ctx_once;		/* bloonchipper-v2.0.30778: FP_CONTEXT accepted once per MCU boot */
	bool ctx_done;
	int ctx_busy;		/* GET_RESULT answers BUSY this many times */
	uint32_t mode;
	int enroll_pct;
	int nt;			/* templates in RAM */
	uint8_t t[5][TSIZE];
	uint32_t dirty;
	uint8_t upload[TSIZE];
	/* scripted finger: what the next capture sees */
	int finger;		/* finger id touching (0 = none) */
	int quality_bad;	/* next N captures are low quality */
	bool update_next;	/* the next match updates the template */
	int events[64], nev;	/* queued event payloads */
	int reboots, seeds, contexts, uploads;
	bool cancel_on_wait;	/* simulate a cancel while waiting */
} m;

static uint32_t tag_of(const uint8_t seed[32], const uint32_t uid[8])
{
	uint32_t h = 2166136261u;
	for (int i = 0; i < 32; i++) h = (h ^ seed[i]) * 16777619u;
	for (int i = 0; i < 8; i++) h = (h ^ uid[i]) * 16777619u;
	return h;
}

static void make_template(uint8_t *out, int finger, int version)
{
	memset(out, 0, TSIZE);
	crosfp_put32(out, tag_of(m.seed, m.userid));
	crosfp_put32(out + 4, (uint32_t)finger);
	crosfp_put32(out + 8, (uint32_t)version);
	for (int i = 12; i < TSIZE; i++) out[i] = (uint8_t)(finger * 31 + i);
}

static void push_event(uint32_t e) { if (m.nev < 64) m.events[m.nev++] = (int)e; }

/* What the MCU does when a mode is set (with a finger scripted). */
static void act_on_mode(void)
{
	if (m.mode & FPM_FINGER_UP) {
		push_event(FPE_FINGER_UP);
		return;
	}
	if (m.cancel_on_wait)
		return;
	if ((m.mode & FPM_ENROLL_IMAGE) && m.finger) {
		if (m.quality_bad > 0) {
			m.quality_bad--;
			push_event(FPE_ENROLL | (uint32_t)m.enroll_pct << 4 | FPE_ENROLL_LOW_QUALITY);
			return;
		}
		m.enroll_pct += 25;
		if (m.enroll_pct >= 100) {
			m.enroll_pct = 100;
			make_template(m.t[m.nt], m.finger, 1);
			m.nt++;
		}
		push_event(FPE_ENROLL | (uint32_t)m.enroll_pct << 4);
		return;
	}
	if ((m.mode & FPM_MATCH) && m.finger) {
		if (m.quality_bad > 0) {
			m.quality_bad--;
			push_event(FPE_MATCH | FPE_MATCH_NO_LOW_QUALITY);
			return;
		}
		if (!m.nt) {
			push_event(FPE_MATCH | FPE_MATCH_NO_TEMPLATES);
			return;
		}
		for (int i = 0; i < m.nt; i++)
			if ((int)crosfp_le32(m.t[i] + 4) == m.finger) {
				uint32_t code = FPE_MATCH_YES;
				if (m.update_next) {
					m.update_next = false;
					crosfp_put32(m.t[i] + 8, crosfp_le32(m.t[i] + 8) + 1);
					m.dirty |= 1u << i;
					code = FPE_MATCH_YES_UPDATED;
				}
				push_event(FPE_MATCH | (uint32_t)i << 12 | code);
				return;
			}
		push_event(FPE_MATCH | FPE_MATCH_NO);
	}
}

static int ec(uint32_t cmd, uint32_t ver, uint8_t *d, uint32_t out, uint32_t in, int *ret_len)
{
	*ret_len = (int)in;
	switch (cmd) {
	case CROSFP_EC_GET_VERSION:
		memset(d, 0, 100);
		strcpy((char *)d, "bloonchipper_v2.0.4277-9f652bb3");
		strcpy((char *)d + 32, "bloonchipper_v2.0.31000-sim");
		crosfp_put32(d + 96, m.rw ? CROSFP_IMAGE_RW : 1);
		return 0;
	case CROSFP_EC_GET_PROTOCOL_INFO:
		memset(d, 0, 12);
		d[4] = 0x20; d[5] = 0x02;	/* 544 */
		d[6] = 0x20; d[7] = 0x02;
		return 0;
	case CROSFP_EC_GET_CMD_VERSIONS:
		if (crosfp_le16(d) == CROSFP_EC_FP_CONTEXT)
			crosfp_put32(d, m.ctx_version ? (m.ctx_v0_gone ? 2u : 3u) : 1u);
		else if (crosfp_le16(d) == CROSFP_EC_FP_INFO)
			crosfp_put32(d, m.info_mask);
		else
			crosfp_put32(d, 1u);
		return 0;
	case CROSFP_EC_FP_INFO:
		if (!(m.info_mask & (1u << ver))) return 6;
		if (ver == 1) {
			memset(d, 0, 48);
			crosfp_put32(d + 4, 0x0021);
			crosfp_put32(d + 32, TSIZE);
			d[36] = 5;
			d[38] = (uint8_t)m.nt;
			crosfp_put32(d + 40, m.dirty);
			crosfp_put32(d + 44, 4);
			return 0;
		}
		if (in < (ver == 3 ? 236u : 196u)) return 3;
		memset(d, 0, in);
		crosfp_put32(d + 4, 0x0021);
		crosfp_put32(d + 20, TSIZE);
		d[24] = 5;
		d[26] = (uint8_t)m.nt;
		crosfp_put32(d + 28, m.dirty);
		crosfp_put32(d + 32, 4);
		return 0;
	case CROSFP_EC_FP_ENC_STATUS:
		crosfp_put32(d, FP_ENC_SEED_SET);
		crosfp_put32(d + 4, m.seed_set ? FP_ENC_SEED_SET : 0);
		return 0;
	case CROSFP_EC_FP_SEED:
		if (m.seed_set) return CROSFP_RES_ACCESS_DENIED;
		if (crosfp_le16(d) != 4) return 3;
		memcpy(m.seed, d + 4, 32);
		m.seed_set = true;
		m.seeds++;
		return 0;
	case CROSFP_EC_REBOOT_EC:
		m.seed_set = false; m.nt = 0; m.mode = 0; m.reboots++; m.ctx_done = false;
		return 0;
	case CROSFP_EC_FP_CONTEXT:
		if (!m.seed_set) return CROSFP_RES_ACCESS_DENIED;
		if (ver == 0) {
			if (m.ctx_v0_gone) return 6;
			memcpy(m.userid, d, 32);
		} else {
			if (!m.ctx_version) return 6;
			if (d[0] == 0) {
				memcpy(m.userid, d + 4, 32);
				m.ctx_busy = 2;
				return 0;
			}
			if (m.ctx_busy-- > 0) return CROSFP_RES_BUSY;
		}
		if (m.ctx_once && m.ctx_done) return 3;
		m.ctx_done = true;
		m.nt = 0; m.dirty = 0; m.enroll_pct = 0; m.contexts++;
		return 0;
	case CROSFP_EC_FP_MODE:
		if (crosfp_le32(d) & 0x80000000u) {
			crosfp_put32(d, m.mode);
			return 0;
		}
		m.mode = crosfp_le32(d);
		if (m.mode == 0 || m.mode == FPM_DEEPSLEEP) m.enroll_pct = (m.mode & FPM_ENROLL_SESSION) ? m.enroll_pct : 0;
		if (!(m.mode & FPM_ENROLL_SESSION) && m.mode != 0) m.enroll_pct = 0;
		crosfp_put32(d, m.mode);
		act_on_mode();
		return 0;
	case CROSFP_EC_FP_FRAME: {
		uint32_t off = crosfp_le32(d), size = crosfp_le32(d + 4);
		int idx = (int)(off >> 28) - 1;
		off &= 0x0fffffff;
		if (idx < 0 || idx >= m.nt || off + size > TSIZE || size > in) return 3;
		memcpy(d, m.t[idx] + off, size);
		if (off + size == TSIZE) m.dirty &= ~(1u << idx);
		return 0;
	}
	case CROSFP_EC_FP_TEMPLATE: {
		uint32_t off = crosfp_le32(d), size = crosfp_le32(d + 4), n = size & ~FP_TEMPLATE_COMMIT_FLAG;
		if (out != 8 + n || off + n > TSIZE || m.nt >= 5) return 3;
		memcpy(m.upload + off, d + 8, n);
		m.uploads++;
		if (size & FP_TEMPLATE_COMMIT_FLAG) {
			if (crosfp_le32(m.upload) != tag_of(m.seed, m.userid)) return 3;	/* decrypt fails */
			memcpy(m.t[m.nt++], m.upload, TSIZE);
		}
		return 0;
	}
	}
	return 1;
}

static int mock_open(const char *path, int flags, ...)
{
	if (!strcmp(path, CROSFP_DEV)) return FAKE_FD;
	return open(path, flags, 0600);
}
static int mock_close(int fd) { return fd == FAKE_FD ? 0 : close(fd); }
static int mock_ioctl(int fd, unsigned long req, ...)
{
	if (fd != FAKE_FD) { errno = EBADF; return -1; }
	if (req == CROSFP_IOC_EVENTMASK) return 0;
	if (req != CROSFP_IOC_XCMD) { errno = EINVAL; return -1; }
	va_list ap; va_start(ap, req); struct crosfp_cmd *c = va_arg(ap, struct crosfp_cmd *); va_end(ap);
	int len = 0;
	c->result = (uint32_t)ec(c->command, c->version, c->data, c->outsize, c->insize, &len);
	return len;
}
static int mock_poll(struct pollfd *p, nfds_t n, int timeout)
{
	(void)n; (void)timeout;
	if (p->fd != FAKE_FD) return 0;
	if (m.cancel_on_wait && timeout > 0) goodix_request_cancel_sim();
	p->revents = m.nev ? POLLIN : 0;
	return m.nev ? 1 : 0;
}
static long mock_read(int fd, void *buf, size_t n)
{
	if (fd != FAKE_FD) return read(fd, buf, n);
	if (!m.nev) { errno = EAGAIN; return -1; }
	uint8_t *b = buf; b[0] = CROSFP_MKBP_FINGERPRINT; crosfp_put32(b + 1, (uint32_t)m.events[0]);
	memmove(m.events, m.events + 1, sizeof(int) * (size_t)--m.nev);
	return 5;
}

/* ---- the test ---- */
static struct goodix dev;
void goodix_request_cancel_sim(void) { goodix_request_cancel(&dev); }
static int caps, retries, last_progress, fails;
static void on_ev(void *ctx, int kind, int value)
{
	(void)ctx;
	if (kind == GOODIX_EV_CAPTURE) caps++;
	else if (kind == GOODIX_EV_RETRY) retries++;
	else last_progress = value;
}
static const struct goodix_ev EV = { on_ev, NULL };
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void write_boot(const char *id) { FILE *f = fopen(CROSFP_BOOT_ID, "w"); fputs(id, f); fclose(f); }
static long fsize(const char *p) { struct stat st; return stat(p, &st) ? -1 : st.st_size; }

int main(void)
{
	char matched[GOODIX_MAX_UID + 1], path[256];
	struct goodix_template dup, list[GOODIX_MAX_TEMPLATES];
	size_t count;
	int fail, r;
	const char *A = "GBOS-L-0badc0de-u0-0000002a", *B = "GBOS-L-0badc0de-u0-0000002b";

	if (system("rm -rf " CROSFP_DIR)) return 2;
	write_boot("11111111-2222-3333-4444-555555555555");
	memset(&m, 0, sizeof(m));
	m.rw = true;
	m.ctx_version = 1;
	m.info_mask = 0x3;

	printf("== open on a fresh MCU: seed set, async context\n");
	goodix_init(&dev);
	CHECK(goodix_open(&dev) == 0);
	CHECK(m.seed_set && m.seeds == 1 && m.reboots == 0);
	CHECK(dev.context_version == 1 && dev.template_size == TSIZE && dev.template_max == 5);
	CHECK(!strcmp(dev.board, "bloonchipper") && dev.max_out == 536 && dev.max_in == 536);
	CHECK(fsize(CROSFP_DIR "/seed") == 32 && fsize(CROSFP_DIR "/userid") == 32 && fsize(CROSFP_DIR "/seed.boot") == 36);

	printf("== enroll finger 7 with one low-quality image\n");
	m.finger = 7; m.quality_bad = 1;
	r = goodix_enroll(&dev, A, &EV, &fail, &dup);
	CHECK(r == GOODIX_OK);
	CHECK(retries == 1 && caps == 4 && last_progress == GOODIX_ENROLL_STAGES);
	snprintf(path, sizeof(path), CROSFP_DIR "/%s.tmpl", A);
	CHECK(fsize(path) == TSIZE);
	printf("== enroll finger 9\n");
	m.finger = 9;
	CHECK(goodix_enroll(&dev, B, &EV, &fail, &dup) == GOODIX_OK);

	printf("== identify: finger 9 among {A, B}\n");
	const char *both[2] = { A, B };
	m.finger = 9;
	CHECK(goodix_identify(&dev, both, 2, &EV, matched, &fail) == GOODIX_OK && !strcmp(matched, B));
	int uploads = m.uploads;
	printf("== identify again (templates still loaded: no upload), unknown finger 3\n");
	m.finger = 3;
	CHECK(goodix_identify(&dev, both, 2, &EV, matched, &fail) == GOODIX_NOMATCH);
	CHECK(m.uploads == uploads);
	printf("== low-quality capture is a retry\n");
	m.finger = 7; m.quality_bad = 1; retries = 0;
	CHECK(goodix_identify(&dev, both, 2, &EV, matched, &fail) == GOODIX_RETRY && retries == 1);
	printf("== match that updates the template: file rewritten\n");
	m.update_next = true;
	CHECK(goodix_identify(&dev, both, 2, &EV, matched, &fail) == GOODIX_OK && !strcmp(matched, A));
	{
		uint8_t b[TSIZE]; FILE *f = fopen(path, "rb"); CHECK(f && fread(b, 1, TSIZE, f) == TSIZE); if (f) fclose(f);
		CHECK(crosfp_le32(b + 8) == 2);
	}

	printf("== list and delete\n");
	CHECK(goodix_list_templates(&dev, list, &count, &fail) == GOODIX_OK && count == 2);
	CHECK(goodix_delete(&dev, B, &fail) == GOODIX_OK && goodix_delete(&dev, B, &fail) == GOODIX_NORECORD);
	CHECK(goodix_list_templates(&dev, list, &count, &fail) == GOODIX_OK && count == 1 && !strcmp(list[0].uid, A));
	m.finger = 9;
	CHECK(goodix_identify(&dev, both, 2, &EV, matched, &fail) == GOODIX_NOMATCH);	/* B's file is gone */
	goodix_close(&dev);
	CHECK(m.mode == FPM_DEEPSLEEP);

	printf("== HAL restart in the same boot: seed kept, no reboot\n");
	CHECK(goodix_open(&dev) == 0 && m.reboots == 0 && m.seeds == 1);
	m.finger = 7;
	const char *one[1] = { A };
	CHECK(goodix_identify(&dev, one, 1, &EV, matched, &fail) == GOODIX_OK);
	goodix_close(&dev);

	printf("== next boot, seed left set by something else: MCU rebooted, our seed set, template still loads\n");
	write_boot("99999999-2222-3333-4444-555555555555");
	CHECK(goodix_open(&dev) == 0 && m.reboots == 1 && m.seeds == 2);
	CHECK(goodix_identify(&dev, one, 1, &EV, matched, &fail) == GOODIX_OK && !strcmp(matched, A));
	goodix_close(&dev);

	printf("== another /data's seed: template does not load -> no record\n");
	{
		uint8_t s2[32]; memset(s2, 0x55, 32); FILE *f = fopen(CROSFP_DIR "/seed", "wb"); fwrite(s2, 1, 32, f); fclose(f);
	}
	write_boot("aaaaaaaa-2222-3333-4444-555555555555");
	CHECK(goodix_open(&dev) == 0);
	CHECK(goodix_identify(&dev, one, 1, &EV, matched, &fail) == GOODIX_NORECORD);
	goodix_close(&dev);

	printf("== MCU without FP_CONTEXT v1\n");
	m.ctx_version = 0;
	CHECK(goodix_open(&dev) == 0 && dev.context_version == 0);
	m.finger = 5;
	CHECK(goodix_enroll(&dev, B, &EV, &fail, &dup) == GOODIX_OK);
	const char *b1[1] = { B };
	CHECK(goodix_identify(&dev, b1, 1, &EV, matched, &fail) == GOODIX_OK);

	printf("== cancel while waiting for a finger\n");
	m.finger = 0;
	m.cancel_on_wait = true;
	CHECK(goodix_identify(&dev, b1, 1, &EV, matched, &fail) == -ECANCELED && m.mode == 0);
	m.cancel_on_wait = false;
	goodix_clear_cancel(&dev);
	goodix_close(&dev);

	printf("== 2025+ firmware: FP_INFO v3 only, FP_CONTEXT v1 only\n");
	m.ctx_version = 1; m.ctx_v0_gone = true; m.info_mask = 0x8;
	write_boot("bbbbbbbb-2222-3333-4444-555555555555");
	CHECK(goodix_open(&dev) == 0 && dev.info_version == 3 && dev.context_version == 1 && dev.template_size == TSIZE);
	m.finger = 6;
	const char *n1 = "GBOS-L-0badc0de-u0-00000030";
	CHECK(goodix_enroll(&dev, n1, &EV, &fail, &dup) == GOODIX_OK);
	const char *nn[1] = { n1 };
	CHECK(goodix_identify(&dev, nn, 1, &EV, matched, &fail) == GOODIX_OK && !strcmp(matched, n1));
	goodix_close(&dev);
	m.info_mask = 0x4;
	CHECK(goodix_open(&dev) == 0 && dev.info_version == 2);
	goodix_close(&dev);
	m.info_mask = 0x1;
	CHECK(goodix_open(&dev) != 0);	/* v0 only: no template information */
	m.info_mask = 0x3; m.ctx_v0_gone = false;

	printf("== firmware that takes FP_CONTEXT once per MCU boot: rebooted and set again\n");
	m.ctx_once = true;
	write_boot("cccccccc-2222-3333-4444-555555555555");
	CHECK(goodix_open(&dev) == 0);
	goodix_close(&dev);
	int rb = m.reboots;
	CHECK(goodix_open(&dev) == 0 && m.reboots == rb + 1);	/* the second context needed a reboot */
	m.finger = 6;
	CHECK(goodix_enroll(&dev, n1, &EV, &fail, &dup) == GOODIX_OK);
	CHECK(m.reboots == rb + 1);	/* enrolling right after setup reuses the fresh context */
	CHECK(goodix_identify(&dev, nn, 1, &EV, matched, &fail) == GOODIX_OK && !strcmp(matched, n1));
	goodix_close(&dev);
	m.ctx_once = false;

	printf("== bad names are refused\n");
	CHECK(goodix_delete(&dev, "../x", &fail) == GOODIX_FAILED);
	CHECK(!crosfp_name_ok("a/b") && !crosfp_name_ok("") && crosfp_name_ok(A));

	if (system("rm -rf " CROSFP_DIR " " CROSFP_BOOT_ID)) return 2;
	if (fails) { printf("%d check(s) failed\n", fails); return 1; }
	printf("CROSFP_SIM_TEST_PASS\n");
	return 0;
}
