/* SPDX-License-Identifier: Apache-2.0 */
/*
 * crosfp.h: the goodix.h API (what gbos_fp.c and gbos_fp_policy.h call) implemented on a ChromeOS
 * fingerprint MCU (FPMCU, e.g. bloonchipper on the HP Elite Dragonfly Chromebook "Redrix"), reached through
 * the kernel's cros_ec_chardev at /dev/cros_fp. Built into gbos_fp_cros (build.sh, -DGBOS_FP_CROSFP).
 *
 * Why: Google's own crosfp HAL in the Googlebook image needs Googlebook's Trusty "FingerGuard" TA to pair
 * with the FPMCU ("TA is not available"), which a Chromebook does not have, so it reports no sensor. This
 * backend talks to the FPMCU the way ChromeOS's biod does instead, with the EC host commands of
 * include/linux/platform_data/cros_ec_commands.h:
 *   - enroll: FP_MODE ENROLL_SESSION|ENROLL_IMAGE, one MKBP fingerprint event per image (progress %),
 *     ENROLL_SESSION|FINGER_UP between images; at 100% the encrypted template is read with FP_FRAME and kept
 *     as a file, <dir>/<name>.tmpl (the name is gbos_fp's template name, so gbos_fp_policy.h works unchanged);
 *   - match: FP_CONTEXT, the user's templates uploaded with FP_TEMPLATE, FP_MODE MATCH, one MKBP event with
 *     the result and the matched index; templates the MCU updated (FP_INFO template_dirty) are read back;
 *   - templates are encrypted by the MCU with a key from its own entropy, the seed set with FP_SEED (random,
 *     one per /data, kept in <dir>/seed) and the FP_CONTEXT user id (random per /data, <dir>/userid).
 *     The seed can be set once per MCU boot: if it is already set and not by this backend in this boot
 *     (<dir>/seed.boot holds the boot id), the MCU is cold-rebooted (EC_CMD_REBOOT_EC, as ChromeOS does
 *     around firmware checks) and the seed set again.
 * Only run-time commands are used: no flash, write-protect, rollback or firmware-update command.
 *
 * The including file provides the libc declarations (gbos_fp.c's freestanding block, or system headers in the
 * host test), GOODIX_ERRNO and GOODIX_LOGI/W/E. CROSFP_DIR is the template directory (made by crosfp_open).
 */
#ifndef GBOS_CROSFP_H
#define GBOS_CROSFP_H

#ifndef GOODIX_ERRNO
#define GOODIX_ERRNO errno
#endif
#ifndef GOODIX_LOGI
#define GOODIX_LOGI(...) ((void)0)
#define GOODIX_LOGW(...) ((void)0)
#define GOODIX_LOGE(...) ((void)0)
#endif
#ifndef CROSFP_DEV
#define CROSFP_DEV "/dev/cros_fp"
#endif
#ifndef CROSFP_DIR
#define CROSFP_DIR "/data/vendor/crosfp/gbos_fp/crosfp"
#endif
#ifndef CROSFP_BOOT_ID
#define CROSFP_BOOT_ID "/proc/sys/kernel/random/boot_id"
#endif

/* System calls, overridable by the host test. */
#ifndef CROSFP_SYS_OPEN
#define CROSFP_SYS_OPEN open
#define CROSFP_SYS_CLOSE close
#define CROSFP_SYS_IOCTL ioctl
#define CROSFP_SYS_READ read
#define CROSFP_SYS_POLL poll
#define CROSFP_SYS_USLEEP usleep
#endif

#ifndef CROSFP_HOST_TEST
/* not in gbos_fp.c's freestanding declarations */
int unlink(const char *);
typedef struct crosfp_dir_s DIR;
struct dirent { uint64_t d_ino; int64_t d_off; unsigned short d_reclen; unsigned char d_type; char d_name[256]; };
DIR *opendir(const char *);
struct dirent *readdir(DIR *);
int closedir(DIR *);
#endif
#ifndef POLLIN
#define POLLIN 1
#endif
#ifndef O_NONBLOCK
#define O_NONBLOCK 04000
#endif
#ifndef ECANCELED
#define ECANCELED 125
#endif

/* ---- the goodix.h API surface ---- */
#define GOODIX_MAX_UID 56
#define GOODIX_MAX_TEMPLATES 32		/* files listed by goodix_list_templates */
#define GOODIX_ENROLL_STAGES 10		/* enrollment progress (MCU %) is reported in tenths */
#define GOODIX_NO_RECORD 0x9c		/* vendor codes passed to cb_error, as goodix_proto.h's */
#define GOODIX_NO_SPACE 0x8f
#define GOODIX_SLEPT (-116)

enum {
	GOODIX_OK = 0,
	GOODIX_NOMATCH,
	GOODIX_RETRY,
	GOODIX_NORECORD,
	GOODIX_FAILED,
	GOODIX_DUPLICATE,	/* never returned: the FPMCU has no duplicate check */
};

enum {
	GOODIX_EV_CAPTURE,
	GOODIX_EV_RETRY,
	GOODIX_EV_PROGRESS,
};

struct goodix_ev {
	void (*fn)(void *ctx, int kind, int value);
	void *ctx;
};

struct goodix_template {
	char uid[GOODIX_MAX_UID + 1];
	size_t uid_len;
};

#define CROSFP_MAX_LOADED 8

struct goodix {
	int fd;
	uint16_t pid;			/* FPMCU sensor product id (FP_INFO), for gbos_fp's hardware version */
	char fw_version[40];		/* RW firmware version string */
	char board[16];			/* bloonchipper, dartmonkey, ... (the RW version's prefix) */
	bool cancel;
	bool need_finger_up;		/* a match just ended: wait for the finger to lift before the next one */
	uint32_t max_out, max_in;	/* host command payload limits (EC_CMD_GET_PROTOCOL_INFO) */
	uint32_t template_size, template_version;
	uint16_t template_max;
	int context_version;		/* EC_CMD_FP_CONTEXT version: 0, or 1 (asynchronous) */
	int info_version;		/* EC_CMD_FP_INFO version: 1, or 2/3 (firmware from 2025 on has no v0/v1) */
	uint32_t enc_status;		/* FP_ENC_STATUS status bits at setup */
	bool ctx_fresh;			/* context just set and the MCU holds no template: no new FP_CONTEXT needed */
	uint32_t userid[8];
	int nloaded;			/* templates uploaded since the last FP_CONTEXT, in MCU slot order */
	char loaded[CROSFP_MAX_LOADED][GOODIX_MAX_UID + 1];
	int noffered;			/* the list those were loaded from (0: reload next time) */
	char offered[CROSFP_MAX_LOADED][GOODIX_MAX_UID + 1];
	int64_t slept_ref;
};

/* ---- EC host commands ---- */
#define CROSFP_IOC_XCMD 0xc014ec00	/* _IOWR(0xEC, 0, struct cros_ec_command), 20-byte header */
#define CROSFP_IOC_EVENTMASK 0xec02	/* _IO(0xEC, 2) */
#define CROSFP_EC_GET_VERSION 0x0002
#define CROSFP_EC_GET_CMD_VERSIONS 0x0008
#define CROSFP_EC_GET_PROTOCOL_INFO 0x000b
#define CROSFP_EC_REBOOT_EC 0x00d2
#define CROSFP_EC_FP_MODE 0x0402
#define CROSFP_EC_FP_INFO 0x0403
#define CROSFP_EC_FP_FRAME 0x0404
#define CROSFP_EC_FP_TEMPLATE 0x0405
#define CROSFP_EC_FP_CONTEXT 0x0406
#define CROSFP_EC_FP_SEED 0x0408
#define CROSFP_EC_FP_ENC_STATUS 0x0409
#define CROSFP_RES_BUSY 16
#define CROSFP_RES_ACCESS_DENIED 4
#define CROSFP_REBOOT_COLD 4
#define CROSFP_IMAGE_RW 2
#define CROSFP_MKBP_FINGERPRINT 5

#define FPM_DEEPSLEEP (1u << 0)
#define FPM_FINGER_UP (1u << 2)
#define FPM_ENROLL_SESSION (1u << 4)
#define FPM_ENROLL_IMAGE (1u << 5)
#define FPM_MATCH (1u << 6)
#define FPE_ERRCODE(e) ((e) & 0xf)
#define FPE_PROGRESS(e) (((e) >> 4) & 0xff)
#define FPE_MATCH_IDX(e) (((e) >> 12) & 0xf)
#define FPE_ENROLL (1u << 27)
#define FPE_MATCH (1u << 28)
#define FPE_FINGER_DOWN (1u << 29)
#define FPE_FINGER_UP (1u << 30)
#define FPE_ENROLL_LOW_QUALITY 1
#define FPE_ENROLL_IMMOBILE 2
#define FPE_ENROLL_LOW_COVERAGE 3
#define FPE_ENROLL_INTERNAL 5
#define FPE_MATCH_NO 0
#define FPE_MATCH_YES 1
#define FPE_MATCH_NO_LOW_QUALITY 2
#define FPE_MATCH_YES_UPDATED 3
#define FPE_MATCH_NO_LOW_COVERAGE 4
#define FPE_MATCH_YES_UPDATE_FAILED 5
#define FPE_MATCH_NO_INTERNAL 6
#define FPE_MATCH_NO_TEMPLATES 7
#define FP_FRAME_TEMPLATE_INDEX 1
#define FP_TEMPLATE_COMMIT_FLAG 0x80000000u
#define FP_ENC_SEED_SET 1u
#define CROSFP_BUF 4096

struct crosfp_cmd {
	uint32_t version, command, outsize, insize, result;
	uint8_t data[CROSFP_BUF];
};

static inline uint32_t crosfp_le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static inline uint16_t crosfp_le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static inline void crosfp_put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

/*
 * One host command. Returns the EC result (0 = success, > 0 an EC_RES_ code) and the response length in
 * *got, or -errno when the command did not reach the MCU.
 */
static inline int crosfp_cmd(struct goodix *s, uint32_t command, uint32_t version, const void *out,
			     uint32_t outsize, void *in, uint32_t insize, uint32_t *got)
{
	static struct crosfp_cmd c;	/* the worker thread is the only caller */
	int r;

	if (s->fd < 0 || outsize > CROSFP_BUF || insize > CROSFP_BUF)
		return -22;
	memset(&c, 0, sizeof(c) - CROSFP_BUF);
	c.version = version;
	c.command = command;
	c.outsize = outsize;
	c.insize = insize;
	if (outsize)
		memcpy(c.data, out, outsize);
	r = CROSFP_SYS_IOCTL(s->fd, CROSFP_IOC_XCMD, &c);
	if (r < 0)
		return -GOODIX_ERRNO;
	if (got)
		*got = (uint32_t)r < insize ? (uint32_t)r : insize;
	if (c.result == 0 && in && insize)
		memcpy(in, c.data, insize);
	return (int)c.result;
}

static inline int crosfp_set_mode(struct goodix *s, uint32_t mode)
{
	uint8_t p[4], resp[4];
	int r;

	crosfp_put32(p, mode);
	r = crosfp_cmd(s, CROSFP_EC_FP_MODE, 0, p, 4, resp, 4, NULL);
	if (r == CROSFP_RES_ACCESS_DENIED && (mode & (FPM_ENROLL_SESSION | FPM_MATCH)))
		GOODIX_LOGE("crosfp: FP_MODE 0x%x refused (access denied): this MCU firmware requires authenticated "
			    "(FingerGuard) enroll/match", mode);
	else if (r)
		GOODIX_LOGW("crosfp: FP_MODE 0x%x failed: %d", mode, r);
	return r;
}

static inline int64_t crosfp_slept_ns(void)
{
	struct timespec b, m;

	clock_gettime(CLOCK_BOOTTIME, &b);
	clock_gettime(CLOCK_MONOTONIC, &m);
	return (b.tv_sec - m.tv_sec) * 1000000000LL + (b.tv_nsec - m.tv_nsec);
}

static inline void goodix_init(struct goodix *s)
{
	memset(s, 0, sizeof(*s));
	s->fd = -1;
}

static inline void goodix_request_cancel(struct goodix *s) { __atomic_store_n(&s->cancel, true, __ATOMIC_RELEASE); }
static inline void goodix_clear_cancel(struct goodix *s) { __atomic_store_n(&s->cancel, false, __ATOMIC_RELEASE); }
static inline bool goodix_cancel_requested(struct goodix *s) { return __atomic_load_n(&s->cancel, __ATOMIC_ACQUIRE); }

/* Drop queued MKBP events (stale finger events from before the mode now being armed). */
static inline void crosfp_drain(struct goodix *s)
{
	struct pollfd pfd = { s->fd, POLLIN, 0 };
	uint8_t buf[64];

	while (CROSFP_SYS_POLL(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN))
		if (CROSFP_SYS_READ(s->fd, buf, sizeof(buf)) <= 0)
			break;
}

/*
 * Wait for a fingerprint MKBP event with any bit of want set. Returns the event (> 0 as a uint32_t in *ev)
 * and 0, -ECANCELED when cancelled (the MCU is put back to idle), or -errno. A system sleep while waiting
 * re-arms *mode once the system is back (the MCU keeps running in S0ix, but a mode set just before it may
 * not have been acted on).
 */
static inline int crosfp_wait(struct goodix *s, uint32_t want, uint32_t mode, uint32_t *ev)
{
	struct pollfd pfd = { s->fd, POLLIN, 0 };
	uint8_t buf[64];
	long n;

	for (;;) {
		if (goodix_cancel_requested(s)) {
			crosfp_set_mode(s, 0);
			return -ECANCELED;
		}
		if (crosfp_slept_ns() - s->slept_ref > 1000000000LL) {
			s->slept_ref = crosfp_slept_ns();
			GOODIX_LOGI("crosfp: the system slept; arming mode 0x%x again", mode);
			if (crosfp_set_mode(s, mode))
				return -5;
		}
		pfd.revents = 0;
		n = CROSFP_SYS_POLL(&pfd, 1, 100);
		if (n < 0) {
			if (GOODIX_ERRNO == 4)	/* EINTR */
				continue;
			return -GOODIX_ERRNO;
		}
		if (n == 0 || !(pfd.revents & POLLIN))
			continue;
		n = CROSFP_SYS_READ(s->fd, buf, sizeof(buf));
		if (n < 0) {
			if (GOODIX_ERRNO == 4 || GOODIX_ERRNO == 11)
				continue;
			return -GOODIX_ERRNO;
		}
		if (n < 5 || buf[0] != CROSFP_MKBP_FINGERPRINT)
			continue;
		*ev = crosfp_le32(buf + 1);
		if (*ev & want)
			return 0;
		GOODIX_LOGI("crosfp: ignoring event 0x%08x while waiting for 0x%08x", *ev, want);
	}
}

/* ---- files: seed, user id, templates ---- */
static inline int crosfp_read_file(const char *path, void *buf, int size)
{
	int fd = CROSFP_SYS_OPEN(path, O_RDONLY | O_CLOEXEC), n = 0;
	long r;

	if (fd < 0)
		return -1;
	while (n < size && (r = CROSFP_SYS_READ(fd, (uint8_t *)buf + n, (size_t)(size - n))) > 0)
		n += (int)r;
	CROSFP_SYS_CLOSE(fd);
	return n;
}

static inline bool crosfp_write_file(const char *path, const void *buf, int len)
{
	char tmp[160];
	int fd, n = 0;
	long w;

	if (snprintf(tmp, sizeof(tmp), "%s.new", path) >= (int)sizeof(tmp))
		return false;
	fd = CROSFP_SYS_OPEN(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0)
		return false;
	while (n < len && (w = write(fd, (const uint8_t *)buf + n, (size_t)(len - n))) > 0)
		n += (int)w;
	if (n != len || fsync(fd) != 0) {
		CROSFP_SYS_CLOSE(fd);
		unlink(tmp);
		return false;
	}
	CROSFP_SYS_CLOSE(fd);
	if (rename(tmp, path) != 0) {
		unlink(tmp);
		return false;
	}
	return true;
}

/* 32 random bytes kept in <dir>/<name>, created on first use. */
static inline bool crosfp_secret(const char *name, uint8_t out[32])
{
	char path[128];

	snprintf(path, sizeof(path), CROSFP_DIR "/%s", name);
	if (crosfp_read_file(path, out, 32) == 32)
		return true;
	arc4random_buf(out, 32);
	if (!crosfp_write_file(path, out, 32)) {
		GOODIX_LOGE("crosfp: cannot write %s: %d", path, GOODIX_ERRNO);
		return false;
	}
	GOODIX_LOGI("crosfp: created %s", path);
	return true;
}

static inline bool crosfp_name_ok(const char *uid)
{
	size_t i, n = strlen(uid);

	if (n == 0 || n > GOODIX_MAX_UID)
		return false;
	for (i = 0; i < n; i++) {
		char c = uid[i];

		if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
			return false;
	}
	return true;
}

static inline bool crosfp_template_path(char *out, size_t size, const char *uid)
{
	return crosfp_name_ok(uid) && snprintf(out, size, CROSFP_DIR "/%s.tmpl", uid) < (int)size;
}

/* ---- MCU setup ---- */
/*
 * EC_CMD_FP_INFO. v1: struct ec_response_fp_info (48 bytes). v2/v3: struct fp_sensor_info (20 bytes: vendor, product,
 * model, version, num_capture_types, errors) + struct fp_template_info (16 bytes: size, max, valid, dirty, version) +
 * FP_MAX_CAPTURE_TYPES (10) frame descriptors of 16 (v2) or 20 (v3) bytes, always padded to that full size.
 */
static inline int crosfp_query_info(struct goodix *s, uint16_t *valid, uint32_t *dirty)
{
	uint8_t r[36 + 10 * 20] = { 0 };
	uint32_t got = 0, want, t;
	int e, tries, v = s->info_version ? s->info_version : 1;

	want = v == 1 ? 48 : v == 2 ? 36 + 10 * 16 : 36 + 10 * 20;
	for (tries = 0; tries < 5; tries++) {
		e = crosfp_cmd(s, CROSFP_EC_FP_INFO, (uint32_t)v, NULL, 0, r, want, &got);
		if (e != CROSFP_RES_BUSY)
			break;
		CROSFP_SYS_USLEEP(50 * 1000);
	}
	if (e)
		return e;
	if (v == 1) {
		if (got < 48)
			return -71;
		s->pid = (uint16_t)crosfp_le32(r + 4);
		t = 32;
	} else {
		if (got < 36)
			return -71;
		s->pid = (uint16_t)crosfp_le32(r + 4);
		t = 20;
	}
	s->template_size = crosfp_le32(r + t);
	s->template_max = crosfp_le16(r + t + 4);
	if (valid)
		*valid = crosfp_le16(r + t + 6);
	if (dirty)
		*dirty = crosfp_le32(r + t + 8);
	s->template_version = crosfp_le32(r + t + 12);
	return 0;
}

/* EC_CMD_GET_CMD_VERSIONS v1: the version bitmask of a host command (0 if unsupported or unknown). */
static inline uint32_t crosfp_cmd_versions(struct goodix *s, uint16_t cmd)
{
	uint8_t p[2] = { (uint8_t)cmd, (uint8_t)(cmd >> 8) }, r[4] = { 0 };
	uint32_t got = 0;

	if (crosfp_cmd(s, CROSFP_EC_GET_CMD_VERSIONS, 1, p, 2, r, 4, &got) || got < 4)
		return 0;
	return crosfp_le32(r);
}

/* Once per setup: which fingerprint commands (0x0400-0x0421) this firmware has, and in which versions. */
static inline void crosfp_log_commands(struct goodix *s)
{
	static const uint16_t cmds[] = { 0x400, 0x402, 0x403, 0x404, 0x405, 0x406, 0x407, 0x408, 0x409, 0x40a, 0x40b,
					 0x410, 0x411, 0x412, 0x413, 0x414, 0x415, 0x416, 0x417, 0x418, 0x420, 0x421 };
	char line[400];
	size_t i;
	int n = 0;

	for (i = 0; i < sizeof(cmds) / sizeof(cmds[0]) && n < (int)sizeof(line) - 16; i++) {
		uint32_t v = crosfp_cmd_versions(s, cmds[i]);

		if (v)
			n += snprintf(line + n, sizeof(line) - (size_t)n, " %03x:%x", cmds[i], v);
	}
	line[n] = 0;
	GOODIX_LOGI("crosfp: FP commands (cmd:version mask):%s", n ? line : " none reported");
}

static inline int crosfp_get_version(struct goodix *s, uint32_t *image)
{
	uint8_t r[100] = { 0 };
	uint32_t got = 0;
	int e = crosfp_cmd(s, CROSFP_EC_GET_VERSION, 0, NULL, 0, r, sizeof(r), &got);

	if (e)
		return e;
	r[31] = 0;
	r[63] = 0;
	if (!s->fw_version[0])
		GOODIX_LOGI("crosfp: MCU firmware RO %s, RW %s, running %s", (const char *)r, (const char *)r + 32,
			    got >= 100 ? (crosfp_le32(r + 96) == CROSFP_IMAGE_RW ? "RW" : "RO") : "?");
	memcpy(s->fw_version, r + 32, sizeof(s->fw_version) - 1);
	s->fw_version[sizeof(s->fw_version) - 1] = 0;
	{
		size_t i;

		for (i = 0; i + 1 < sizeof(s->board) && s->fw_version[i] && s->fw_version[i] != '_' &&
			    s->fw_version[i] != '-'; i++)
			s->board[i] = s->fw_version[i];
		s->board[i] = 0;
	}
	if (image)
		*image = got >= 100 ? crosfp_le32(r + 96) : 0;
	return 0;
}

static inline int crosfp_seed_set(struct goodix *s, bool *set)
{
	uint8_t r[8] = { 0 };
	int e = crosfp_cmd(s, CROSFP_EC_FP_ENC_STATUS, 0, NULL, 0, r, sizeof(r), NULL);

	if (e)
		return e;
	s->enc_status = crosfp_le32(r + 4);
	*set = (crosfp_le32(r) & FP_ENC_SEED_SET) && (crosfp_le32(r + 4) & FP_ENC_SEED_SET);
	return 0;
}

/* Cold-reboot the MCU (clears its seed) and wait for its RW image to answer again. */
static inline int crosfp_reboot(struct goodix *s)
{
	uint8_t p[2] = { CROSFP_REBOOT_COLD, 0 };
	uint32_t image = 0;
	int i;

	GOODIX_LOGW("crosfp: cold-rebooting the MCU");
	s->ctx_fresh = false;
	crosfp_cmd(s, CROSFP_EC_REBOOT_EC, 0, p, sizeof(p), NULL, 0, NULL);	/* it may reset before answering */
	CROSFP_SYS_USLEEP(500 * 1000);
	for (i = 0; i < 40; i++) {
		if (crosfp_get_version(s, &image) == 0 && image == CROSFP_IMAGE_RW) {
			GOODIX_LOGI("crosfp: MCU back in RW (%s) after %d ms", s->fw_version, 500 + i * 200);
			return 0;
		}
		CROSFP_SYS_USLEEP(200 * 1000);
	}
	GOODIX_LOGE("crosfp: MCU did not come back in RW after the reboot (image %u)", image);
	return -110;
}

static inline int crosfp_ensure_seed(struct goodix *s)
{
	uint8_t seed[32], p[36];
	char boot[40] = { 0 }, mark[40] = { 0 };
	bool set = false;
	int e, n;

	if (!crosfp_secret("seed", seed))
		return -5;
	n = crosfp_read_file(CROSFP_BOOT_ID, boot, 36);
	if (n < 36)
		memcpy(boot, "unknown-boot", 13);
	if ((e = crosfp_seed_set(s, &set)) != 0) {
		GOODIX_LOGE("crosfp: FP_ENC_STATUS failed: %d", e);
		return e < 0 ? e : -5;
	}
	if (set) {
		crosfp_read_file(CROSFP_DIR "/seed.boot", mark, 36);
		if (n >= 36 && memcmp(mark, boot, 36) == 0)
			return 0;	/* ours, from earlier in this boot (the HAL restarted) */
		GOODIX_LOGW("crosfp: the MCU's seed was set by something else");
		if ((e = crosfp_reboot(s)) != 0)
			return e;
		if ((e = crosfp_seed_set(s, &set)) != 0 || set) {
			GOODIX_LOGE("crosfp: seed still set after the MCU reboot (%d)", e);
			return -5;
		}
	}
	memset(p, 0, sizeof(p));
	p[0] = (uint8_t)s->template_version;	/* struct_version = FP_TEMPLATE_FORMAT_VERSION */
	p[1] = (uint8_t)(s->template_version >> 8);
	memcpy(p + 4, seed, 32);
	e = crosfp_cmd(s, CROSFP_EC_FP_SEED, 0, p, sizeof(p), NULL, 0, NULL);
	memset(p, 0, sizeof(p));
	memset(seed, 0, sizeof(seed));
	if (e) {
		GOODIX_LOGE("crosfp: FP_SEED (format %u) failed: %d", s->template_version, e);
		return e < 0 ? e : -5;
	}
	if (!crosfp_write_file(CROSFP_DIR "/seed.boot", boot, 36))
		GOODIX_LOGW("crosfp: cannot record the seed's boot: %d", GOODIX_ERRNO);
	GOODIX_LOGI("crosfp: seed set (template format %u)", s->template_version);
	return 0;
}

/* FP_MODE with FP_MODE_DONT_CHANGE: the MCU's current mode (or 0xffffffff when unknown). */
static inline uint32_t crosfp_get_mode(struct goodix *s)
{
	uint8_t p[4], r[4] = { 0 };

	crosfp_put32(p, 0x80000000u);
	if (crosfp_cmd(s, CROSFP_EC_FP_MODE, 0, p, 4, r, 4, NULL))
		return 0xffffffffu;
	return crosfp_le32(r);
}

/* FP_CONTEXT: forget the MCU's loaded templates and set this /data's user id. */
static inline int crosfp_context_once(struct goodix *s)
{
	uint8_t p[36];
	int e, i;

	s->nloaded = 0;
	s->noffered = 0;
	if (s->context_version >= 1) {
		memset(p, 0, sizeof(p));
		p[0] = 0;	/* FP_CONTEXT_ASYNC */
		memcpy(p + 4, s->userid, 32);
		e = crosfp_cmd(s, CROSFP_EC_FP_CONTEXT, 1, p, 36, NULL, 0, NULL);
		for (i = 0; e == 0 && i < 100; i++) {
			memset(p, 0, sizeof(p));
			p[0] = 1;	/* FP_CONTEXT_GET_RESULT */
			e = crosfp_cmd(s, CROSFP_EC_FP_CONTEXT, 1, p, 36, NULL, 0, NULL);
			if (e != CROSFP_RES_BUSY)
				break;
			e = 0;
			CROSFP_SYS_USLEEP(20 * 1000);
		}
	} else {
		e = crosfp_cmd(s, CROSFP_EC_FP_CONTEXT, 0, s->userid, 32, NULL, 0, NULL);
	}
	if (e)
		GOODIX_LOGE("crosfp: FP_CONTEXT v%d failed: %d", s->context_version, e);
	return e;
}

/*
 * FP_CONTEXT, with the MCU woken from deep sleep first. Some firmware (bloonchipper-v2.0.30778 on Redrix) accepts
 * FP_CONTEXT once per MCU boot and refuses it later with EC_RES_INVALID_PARAM: then the MCU is cold-rebooted, which
 * clears its seed, user id and templates, and the seed and context are set again.
 */
static inline int crosfp_context(struct goodix *s)
{
	uint32_t mode = crosfp_get_mode(s);
	bool set = false;
	int e;

	if (s->ctx_fresh) {
		s->nloaded = 0;
		s->noffered = 0;
		return 0;
	}
	if (mode != 0xffffffffu && (mode & FPM_DEEPSLEEP))
		crosfp_set_mode(s, 0);
	e = crosfp_context_once(s);
	if (e == 0)
		s->ctx_fresh = true;
	if (e == 0 || e < 0 || e == CROSFP_RES_BUSY)
		return e;
	crosfp_seed_set(s, &set);
	GOODIX_LOGW("crosfp: FP_CONTEXT refused (%d; mode 0x%x before, encryption status 0x%x): rebooting the MCU",
		    e, mode, s->enc_status);
	if ((e = crosfp_reboot(s)) != 0)
		return e;
	if ((e = crosfp_ensure_seed(s)) != 0)
		return e;
	e = crosfp_context_once(s);
	if (e == 0) {
		s->ctx_fresh = true;
		GOODIX_LOGI("crosfp: context set after the MCU reboot");
	}
	return e;
}

static inline int goodix_open(struct goodix *s)
{
	uint8_t r[12] = { 0 };
	uint32_t got = 0, image = 0;
	int e;

	if (goodix_cancel_requested(s))
		return -ECANCELED;
	if (s->fd >= 0)
		return 0;
	if (mkdir(CROSFP_DIR, 0700) != 0 && GOODIX_ERRNO != 17)
		GOODIX_LOGW("crosfp: mkdir " CROSFP_DIR ": %d", GOODIX_ERRNO);
	s->fd = CROSFP_SYS_OPEN(CROSFP_DEV, O_RDWR | O_CLOEXEC | O_NONBLOCK);
	if (s->fd < 0) {
		e = -GOODIX_ERRNO;
		GOODIX_LOGE("crosfp: open " CROSFP_DEV ": %d", e);
		return e;
	}
	if (CROSFP_SYS_IOCTL(s->fd, CROSFP_IOC_EVENTMASK, (void *)(uintptr_t)(1u << CROSFP_MKBP_FINGERPRINT)) < 0) {
		e = -GOODIX_ERRNO;
		goto fail;
	}
	s->max_out = 128;
	s->max_in = 128;
	if (crosfp_cmd(s, CROSFP_EC_GET_PROTOCOL_INFO, 0, NULL, 0, r, sizeof(r), &got) == 0 && got >= 8) {
		/* packet sizes minus the 8-byte host request/response headers */
		uint32_t req = crosfp_le16(r + 4), resp = crosfp_le16(r + 6);

		if (req > 16 && req - 8 <= CROSFP_BUF)
			s->max_out = req - 8;
		if (resp > 16 && resp - 8 <= CROSFP_BUF)
			s->max_in = resp - 8;
	}
	s->fw_version[0] = 0;
	if ((e = crosfp_get_version(s, &image)) != 0) {
		GOODIX_LOGE("crosfp: GET_VERSION failed: %d", e);
		goto fail;
	}
	if (image != CROSFP_IMAGE_RW)
		GOODIX_LOGW("crosfp: MCU is running image %u, not RW", image);
	{
		static bool logged;

		if (!logged) {
			logged = true;
			crosfp_log_commands(s);
		}
	}
	{
		uint32_t iv = crosfp_cmd_versions(s, CROSFP_EC_FP_INFO), cv = crosfp_cmd_versions(s, CROSFP_EC_FP_CONTEXT);

		/* v1 where it exists (biod's), else the newest v2/v3 layout; no mask reported: try v1 */
		s->info_version = (iv & 2) || !iv ? 1 : (iv & 8) ? 3 : (iv & 4) ? 2 : 0;
		if (!s->info_version) {
			GOODIX_LOGE("crosfp: FP_INFO versions 0x%x: none with template information", iv);
			e = -95;
			goto fail;
		}
		s->context_version = (cv & 2) ? 1 : 0;
	}
	if ((e = crosfp_query_info(s, NULL, NULL)) != 0) {
		GOODIX_LOGE("crosfp: FP_INFO v%d failed: %d", s->info_version, e);
		goto fail;
	}
	if (!crosfp_secret("userid", (uint8_t *)s->userid)) {
		e = -5;
		goto fail;
	}
	if ((e = crosfp_ensure_seed(s)) != 0)
		goto fail;
	if ((e = crosfp_context(s)) != 0)
		goto fail;
	{
		bool set = false;

		if (crosfp_seed_set(s, &set) == 0)
			GOODIX_LOGI("crosfp: encryption status 0x%x", s->enc_status);
	}
	s->slept_ref = crosfp_slept_ns();
	s->need_finger_up = false;
	GOODIX_LOGI("crosfp: %s ready: sensor %04x, %u-byte templates (format %u), %u slots, info v%d, context v%d, "
		    "commands up to %u/%u bytes", s->fw_version, s->pid, s->template_size, s->template_version,
		    s->template_max, s->info_version, s->context_version, s->max_out, s->max_in);
	return 0;
fail:
	GOODIX_LOGE("crosfp: MCU setup failed: %d", e);
	CROSFP_SYS_CLOSE(s->fd);
	s->fd = -1;
	return e < 0 ? e : -5;
}

static inline void goodix_close(struct goodix *s)
{
	if (s->fd < 0)
		return;
	crosfp_set_mode(s, FPM_DEEPSLEEP);
	s->ctx_fresh = false;
	CROSFP_SYS_CLOSE(s->fd);
	s->fd = -1;
	s->nloaded = 0;
}

static inline int goodix_reopen_after_sleep(struct goodix *s)
{
	goodix_close(s);
	return goodix_open(s);
}

static inline int goodix_settle(struct goodix *s)
{
	(void)s;
	return GOODIX_OK;
}

/* ---- templates ---- */
static inline int crosfp_download(struct goodix *s, int idx, const char *uid)
{
	static uint8_t tmpl[CROSFP_BUF * 4];
	char path[160];
	uint32_t off = 0, got, chunk;
	uint8_t p[8];
	int e;

	if (!crosfp_template_path(path, sizeof(path), uid) || s->template_size == 0 || s->template_size > sizeof(tmpl))
		return -22;
	while (off < s->template_size) {	/* sequential from offset 0: the MCU encrypts on the first read */
		chunk = s->template_size - off < s->max_in ? s->template_size - off : s->max_in;
		crosfp_put32(p, ((uint32_t)(FP_FRAME_TEMPLATE_INDEX + idx) << 28) | off);
		crosfp_put32(p + 4, chunk);
		got = 0;
		for (int t = 0; t < 40; t++) {	/* BUSY while the MCU encrypts or ends the enrollment session */
			e = crosfp_cmd(s, CROSFP_EC_FP_FRAME, 0, p, 8, tmpl + off, chunk, &got);
			if (e != CROSFP_RES_BUSY)
				break;
			CROSFP_SYS_USLEEP(50 * 1000);
		}
		if (e) {
			GOODIX_LOGE("crosfp: FP_FRAME template %d at %u failed: %d", idx, off, e);
			return e < 0 ? e : -5;
		}
		off += chunk;
	}
	if (!crosfp_write_file(path, tmpl, (int)s->template_size)) {
		GOODIX_LOGE("crosfp: cannot save %s: %d", path, GOODIX_ERRNO);
		return -5;
	}
	return 0;
}

static inline int crosfp_upload(struct goodix *s, const char *uid)
{
	static uint8_t tmpl[CROSFP_BUF * 4], p[CROSFP_BUF];
	char path[160];
	uint32_t off = 0, chunk, size;
	int n, e;

	if (!crosfp_template_path(path, sizeof(path), uid))
		return -22;
	n = crosfp_read_file(path, tmpl, sizeof(tmpl));
	if (n <= 0)
		return -2;	/* -ENOENT */
	if ((uint32_t)n != s->template_size)
		GOODIX_LOGW("crosfp: %s is %d bytes, the MCU's templates %u", uid, n, s->template_size);
	while (off < (uint32_t)n) {
		chunk = (uint32_t)n - off < s->max_out - 8 ? (uint32_t)n - off : s->max_out - 8;
		size = chunk | (off + chunk == (uint32_t)n ? FP_TEMPLATE_COMMIT_FLAG : 0);
		crosfp_put32(p, off);
		crosfp_put32(p + 4, size);
		memcpy(p + 8, tmpl + off, chunk);
		for (int t = 0; t < 40; t++) {
			e = crosfp_cmd(s, CROSFP_EC_FP_TEMPLATE, 0, p, 8 + chunk, NULL, 0, NULL);
			if (e != CROSFP_RES_BUSY)
				break;
			CROSFP_SYS_USLEEP(50 * 1000);
		}
		if (e) {
			GOODIX_LOGE("crosfp: FP_TEMPLATE %s at %u failed: %d%s", uid, off, e,
				    off + chunk == (uint32_t)n ? " (commit: not this /data's seed/user, or corrupt)" : "");
			return e < 0 ? e : -5;
		}
		off += chunk;
	}
	return 0;
}

static inline int goodix_list_templates(struct goodix *s, struct goodix_template *templates, size_t *count, int *fail)
{
	DIR *d;
	struct dirent *de;

	(void)s;
	*fail = 0;
	*count = 0;
	if (!(d = opendir(CROSFP_DIR)))
		return GOODIX_OK;
	while ((de = readdir(d)) && *count < GOODIX_MAX_TEMPLATES) {
		size_t n = strlen(de->d_name);

		if (n < 6 || n - 5 > GOODIX_MAX_UID || strcmp(de->d_name + n - 5, ".tmpl"))
			continue;
		memcpy(templates[*count].uid, de->d_name, n - 5);
		templates[*count].uid[n - 5] = 0;
		templates[*count].uid_len = n - 5;
		if (crosfp_name_ok(templates[*count].uid))
			(*count)++;
	}
	closedir(d);
	return GOODIX_OK;
}

static inline int goodix_delete(struct goodix *s, const char *uid, int *fail)
{
	char path[160];
	int i;

	*fail = 0;
	if (!crosfp_template_path(path, sizeof(path), uid))
		return GOODIX_FAILED;
	if (unlink(path) != 0)
		return GOODIX_ERRNO == 2 ? GOODIX_NORECORD : GOODIX_FAILED;
	for (i = 0; i < s->nloaded; i++)	/* it may be loaded in the MCU: load again next time */
		if (!strcmp(s->loaded[i], uid))
			s->nloaded = 0;
	return GOODIX_OK;
}

static inline int goodix_delete_template(struct goodix *s, const struct goodix_template *t, int *fail)
{
	return goodix_delete(s, t->uid, fail);
}

static inline void crosfp_emit(const struct goodix_ev *ev, int kind, int value)
{
	if (ev && ev->fn)
		ev->fn(ev->ctx, kind, value);
}

/* Between captures: wait until the finger has left the sensor. */
static inline int crosfp_finger_up(struct goodix *s, uint32_t session)
{
	uint32_t e;
	int r;

	crosfp_drain(s);
	if (crosfp_set_mode(s, session | FPM_FINGER_UP))
		return -5;
	r = crosfp_wait(s, FPE_FINGER_UP, session | FPM_FINGER_UP, &e);
	return r;
}

static inline int goodix_enroll(struct goodix *s, const char *uid, const struct goodix_ev *ev, int *fail,
				struct goodix_template *duplicate)
{
	uint32_t e, mode = FPM_ENROLL_SESSION | FPM_ENROLL_IMAGE;
	uint16_t valid = 0;
	int r, pct = 0, last = -1;

	*fail = 0;
	duplicate->uid[0] = 0;
	duplicate->uid_len = 0;
	if (!crosfp_name_ok(uid))
		return GOODIX_FAILED;
	if ((r = crosfp_context(s)) != 0)	/* an enrollment starts from an empty MCU */
		return r < 0 ? r : -5;
	s->ctx_fresh = false;	/* from the first enrollment image on, the MCU holds enrollment state */
	crosfp_drain(s);
	if (crosfp_set_mode(s, mode))
		return -5;
	for (;;) {
		if ((r = crosfp_wait(s, FPE_ENROLL, mode, &e)) != 0)
			return r;
		pct = (int)FPE_PROGRESS(e);
		switch (FPE_ERRCODE(e)) {
		case 0:
			crosfp_emit(ev, GOODIX_EV_CAPTURE, 0);
			break;
		case FPE_ENROLL_INTERNAL:
			GOODIX_LOGE("crosfp: enrollment failed in the MCU (event 0x%08x)", e);
			*fail = FPE_ENROLL_INTERNAL;
			crosfp_set_mode(s, 0);
			return GOODIX_FAILED;
		default:	/* low quality, finger immobile, low coverage: the image did not count */
			GOODIX_LOGI("crosfp: enrollment image not used (code %u, %d%%)", FPE_ERRCODE(e), pct);
			crosfp_emit(ev, GOODIX_EV_RETRY, (int)FPE_ERRCODE(e));
			break;
		}
		if (pct != last) {
			last = pct;
			GOODIX_LOGI("crosfp: enrollment %d%%", pct);
			crosfp_emit(ev, GOODIX_EV_PROGRESS, pct >= 100 ? GOODIX_ENROLL_STAGES : pct * GOODIX_ENROLL_STAGES / 100);
		}
		if (pct >= 100)
			break;
		if ((r = crosfp_finger_up(s, FPM_ENROLL_SESSION)) != 0)
			return r;
		crosfp_drain(s);
		if (crosfp_set_mode(s, mode))
			return -5;
	}
	if ((r = crosfp_query_info(s, &valid, NULL)) != 0 || valid == 0) {
		GOODIX_LOGE("crosfp: no template after the enrollment (FP_INFO %d, %u valid)", r, valid);
		*fail = r > 0 ? r : 0;
		return GOODIX_FAILED;
	}
	if ((r = crosfp_download(s, valid - 1, uid)) != 0) {
		*fail = r > 0 ? r : 0;
		return GOODIX_FAILED;
	}
	s->nloaded = 0;	/* the MCU holds only the new template now */
	s->need_finger_up = true;
	GOODIX_LOGI("crosfp: enrolled %s (%u bytes)", uid, s->template_size);
	return GOODIX_OK;
}

/* Upload the offered templates unless exactly these are loaded already; returns how many are loaded. */
static inline int crosfp_load(struct goodix *s, const char *const *uids, int count)
{
	int i, r;
	bool same = s->nloaded > 0 && s->noffered == count && count <= CROSFP_MAX_LOADED;

	for (i = 0; i < count && same; i++)
		if (strcmp(s->offered[i], uids[i]))
			same = false;
	if (same)
		return s->nloaded;
	s->noffered = 0;
	if ((r = crosfp_context(s)) != 0)
		return r < 0 ? r : -5;
	for (i = 0; i < count && s->nloaded < CROSFP_MAX_LOADED && s->nloaded < s->template_max; i++) {
		r = crosfp_upload(s, uids[i]);
		if (r == -2) {
			GOODIX_LOGW("crosfp: no template file for %s", uids[i]);
			continue;
		}
		if (r < 0 && r != -5)
			return r;
		if (r != 0)
			continue;	/* not decryptable with this /data's seed: left out */
		memcpy(s->loaded[s->nloaded], uids[i], strlen(uids[i]) + 1);
		s->nloaded++;
		s->ctx_fresh = false;
	}
	if (count <= CROSFP_MAX_LOADED) {
		for (i = 0; i < count; i++)
			memcpy(s->offered[i], uids[i], strlen(uids[i]) + 1);
		s->noffered = count;
	}
	return s->nloaded;
}

static inline int goodix_identify(struct goodix *s, const char *const *uids, int count, const struct goodix_ev *ev,
				  char *matched, int *fail)
{
	uint32_t e, dirty = 0;
	int r, idx, code, i;

	*fail = 0;
	matched[0] = 0;
	if (s->need_finger_up) {	/* the last match's finger may still be on the sensor */
		if ((r = crosfp_finger_up(s, 0)) != 0)
			return r;
		s->need_finger_up = false;
	}
	r = crosfp_load(s, uids, count);
	if (r < 0)
		return r;
	if (r == 0)
		return GOODIX_NORECORD;
	crosfp_drain(s);
	if (crosfp_set_mode(s, FPM_MATCH))
		return -5;
	if ((r = crosfp_wait(s, FPE_MATCH, FPM_MATCH, &e)) != 0)
		return r;
	s->need_finger_up = true;
	crosfp_emit(ev, GOODIX_EV_CAPTURE, 0);
	code = (int)FPE_ERRCODE(e);
	switch (code) {
	case FPE_MATCH_YES:
	case FPE_MATCH_YES_UPDATED:
	case FPE_MATCH_YES_UPDATE_FAILED:
		idx = (int)FPE_MATCH_IDX(e);
		if (idx >= s->nloaded) {
			GOODIX_LOGE("crosfp: match reported slot %d of %d loaded", idx, s->nloaded);
			*fail = code;
			return GOODIX_FAILED;
		}
		memcpy(matched, s->loaded[idx], strlen(s->loaded[idx]) + 1);
		if (code == FPE_MATCH_YES_UPDATED && crosfp_query_info(s, NULL, &dirty) == 0)
			for (i = 0; i < s->nloaded; i++)
				if (dirty & (1u << i)) {
					r = crosfp_download(s, i, s->loaded[i]);
					GOODIX_LOGI("crosfp: template %s updated by the MCU: %s", s->loaded[i],
						    r ? "saving it FAILED" : "saved");
				}
		return GOODIX_OK;
	case FPE_MATCH_NO:
		return GOODIX_NOMATCH;
	case FPE_MATCH_NO_LOW_QUALITY:
	case FPE_MATCH_NO_LOW_COVERAGE:
		crosfp_emit(ev, GOODIX_EV_RETRY, code);
		return GOODIX_RETRY;
	case FPE_MATCH_NO_TEMPLATES:
		s->nloaded = 0;
		return GOODIX_NORECORD;
	default:
		GOODIX_LOGE("crosfp: match failed in the MCU (event 0x%08x)", e);
		*fail = code;
		return GOODIX_FAILED;
	}
}

#endif
