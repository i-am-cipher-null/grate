/*
 * gr2d-probe.c - isolated register experiments for the Tegra 2 GR2D engine.
 *
 * The library's three GR2D entry points program one fixed register set each,
 * which makes several fields impossible to vary (ROPFADE, CONTROLSECOND, the
 * source stride address, trigger position, ...). This tool builds the push
 * buffer itself, so every experiment writes exactly the registers it wants to
 * test, one variable at a time, and reads the destination surface back through
 * the BO mapping.
 *
 * Usage: gr2d-probe [test ...]
 *   With no arguments every test runs. Tests are independent and can also be
 *   run one at a time (the session script does that, with a timeout, so a hung
 *   experiment cannot take the rest of the run with it).
 *
 * Output is line oriented so results can be diffed between runs:
 *   ok   <test>/<case>: <detail>
 *   FAIL <test>/<case>: <detail>
 *   meas <test>/<case>: <detail>          (measurement, no pass/fail claim)
 * The exit status is 0 when every "check" passed and 1 otherwise; "meas"
 * lines never change it.
 */

#include <errno.h>
#include <stdarg.h>
#include <time.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host1x.h"
#include "host1x-private.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

/* ------------------------------------------------------------------ */
/* Submission                                                          */
/* ------------------------------------------------------------------ */

static struct host1x *host1x;
static struct host1x_gr2d *gr2d;
static uint32_t commands[4096];
static unsigned ncommands;

struct relocation {
	unsigned index;
	struct host1x_bo *bo;
	unsigned long offset;
};

static struct relocation relocations[16];
static unsigned nrelocations;

static unsigned checks;
static unsigned failures;
static const char *current_test = "?";

static void push(uint32_t word)
{
	if (ncommands == ARRAY_SIZE(commands)) {
		fprintf(stderr, "push buffer overflow\n");
		exit(2);
	}

	commands[ncommands++] = word;
}

static void push_reg(unsigned address, uint32_t value)
{
	push(HOST1X_OPCODE_NONINCR(address, 1));
	push(value);
}

/* A register word that the command stream has to relocate. */
static void push_reloc(struct host1x_bo *bo, unsigned long offset)
{
	if (nrelocations == ARRAY_SIZE(relocations)) {
		fprintf(stderr, "too many relocations\n");
		exit(2);
	}

	relocations[nrelocations].index = ncommands;
	relocations[nrelocations].bo = bo;
	relocations[nrelocations].offset = offset;
	nrelocations++;

	push(0xdeadbeef);
}

static unsigned long bo_offset(struct host1x_pixelbuffer *pixbuf,
			       unsigned x, unsigned y)
{
	unsigned long offset;
	unsigned bytes = PIX_BUF_FORMAT_BYTES(pixbuf->format);
	unsigned pixels_per_line = pixbuf->pitch / bytes;
	unsigned xb;

	if (pixbuf->layout == PIX_BUF_LAYOUT_LINEAR) {
		offset = (unsigned long) y * pixbuf->pitch;
		offset += (unsigned long) x * bytes;
	} else {
		xb = x * bytes;
		offset = 16 * pixels_per_line * (y / 16);
		offset += 256 * (xb / 16);
		offset += 16 * (y % 16);
		offset += xb % 16;
	}

	return pixbuf->bo->offset + offset;
}

static unsigned long now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);

	return ts.tv_sec * 1000ul + ts.tv_nsec / 1000000ul;
}

static int submit(uint32_t timeout)
{
	struct host1x_syncpt *syncpt = &gr2d->client->syncpts[0];
	struct host1x_pushbuf *pb;
	struct host1x_job *job;
	uint32_t fence;
	unsigned i, r = 0;
	int err;

	/* The increment has to be the last word of the command buffer. */
	push_reg(0x000, 0x000001 << 8 | syncpt->id);

	job = HOST1X_JOB_CREATE(syncpt->id, 1);
	if (!job)
		return -ENOMEM;

	pb = HOST1X_JOB_APPEND(job, gr2d->commands, 0);
	if (!pb) {
		host1x_job_free(job);
		return -ENOMEM;
	}

	if (getenv("GR2D_PROBE_DUMP")) {
		fprintf(stderr, "job %u words:", ncommands);
		for (i = 0; i < ncommands; i++)
			fprintf(stderr, " %08x", commands[i]);
		fprintf(stderr, "\n");
	}

	for (i = 0; i < ncommands; i++) {
		if (r < nrelocations && relocations[r].index == i) {
			HOST1X_PUSHBUF_RELOCATE(pb, relocations[r].bo,
						relocations[r].offset, 0);
			r++;
		}

		host1x_pushbuf_push(pb, commands[i]);
	}

	err = HOST1X_CLIENT_SUBMIT(gr2d->client, job);
	host1x_job_free(job);
	if (err < 0)
		return err;

	err = HOST1X_CLIENT_FLUSH(gr2d->client, &fence);
	if (err < 0)
		return err;

	{
		unsigned long start = now_ms();

		err = HOST1X_CLIENT_WAIT(gr2d->client, fence, timeout);

		if (getenv("GR2D_PROBE_TIME"))
			fprintf(stderr, "wait: fence=%u err=%d in %lu ms\n",
				fence, err, now_ms() - start);
	}

	{
		const char *sleep_ms = getenv("GR2D_PROBE_SLEEP");

		if (sleep_ms) {
			struct timespec ts;

			ts.tv_sec = 0;
			ts.tv_nsec = atoi(sleep_ms) * 1000000l;
			nanosleep(&ts, NULL);
		}
	}

	ncommands = 0;
	nrelocations = 0;

	return err;
}

/* ------------------------------------------------------------------ */
/* Surfaces                                                           */
/* ------------------------------------------------------------------ */

static unsigned bytes_per_pixel(struct host1x_pixelbuffer *pixbuf)
{
	return PIX_BUF_FORMAT_BYTES(pixbuf->format);
}

static uint8_t *map(struct host1x_pixelbuffer *pixbuf)
{
	void *base = NULL;

	if (HOST1X_BO_MMAP(pixbuf->bo, &base) < 0) {
		fprintf(stderr, "BO mmap failed\n");
		exit(2);
	}

	return (uint8_t *) base + pixbuf->bo->offset;
}

static uint32_t get_pixel(struct host1x_pixelbuffer *pixbuf,
			  unsigned x, unsigned y)
{
	uint8_t *p = map(pixbuf) + (bo_offset(pixbuf, x, y) - pixbuf->bo->offset);

	switch (bytes_per_pixel(pixbuf)) {
	case 1:
		return *p;
	case 2:
		return *(uint16_t *) p;
	default:
		return *(uint32_t *) p;
	}
}

static void set_pixel_raw(struct host1x_pixelbuffer *pixbuf,
			  unsigned long offset, uint32_t value)
{
	uint8_t *p = map(pixbuf) + offset;

	switch (bytes_per_pixel(pixbuf)) {
	case 1:
		*p = value;
		break;
	case 2:
		*(uint16_t *) p = value;
		break;
	default:
		*(uint32_t *) p = value;
		break;
	}
}

static void set_pixel(struct host1x_pixelbuffer *pixbuf,
		      unsigned x, unsigned y, uint32_t value)
{
	set_pixel_raw(pixbuf, bo_offset(pixbuf, x, y) - pixbuf->bo->offset,
		      value);
}

static void flush_surface(struct host1x_pixelbuffer *pixbuf)
{
	HOST1X_BO_FLUSH(pixbuf->bo, pixbuf->bo->offset,
			(unsigned long) pixbuf->pitch * pixbuf->height);
}

static void invalidate_surface(struct host1x_pixelbuffer *pixbuf)
{
	HOST1X_BO_INVALIDATE(pixbuf->bo, pixbuf->bo->offset,
			     (unsigned long) pixbuf->pitch * pixbuf->height);
}

static struct host1x_pixelbuffer *create_surface(unsigned width,
						 unsigned height,
						 enum pixel_format format,
						 enum layout_format layout)
{
	unsigned pitch = width * PIX_BUF_FORMAT_BYTES(format);
	struct host1x_pixelbuffer *pixbuf;

	pixbuf = host1x_pixelbuffer_create(host1x, width, height, pitch,
					   format, layout);
	if (!pixbuf) {
		fprintf(stderr, "pixelbuffer_create failed\n");
		exit(2);
	}

	return pixbuf;
}

static void fill_surface(struct host1x_pixelbuffer *pixbuf, uint32_t value)
{
	unsigned x, y;

	for (y = 0; y < pixbuf->height; y++)
		for (x = 0; x < pixbuf->width; x++)
			set_pixel(pixbuf, x, y, value);

	flush_surface(pixbuf);
}

/*
 * A pattern that differs in both axes and carries distinct channel values, so
 * that an address error (wrong stride, wrong origin, wrong tile placement) and
 * a channel swap both change the readback.
 */
static uint32_t pattern(unsigned x, unsigned y)
{
	uint32_t r = (x * 8 + 1) & 0xff;
	uint32_t g = (y * 16 + 7) & 0xff;
	uint32_t b = ((x ^ y) * 4 + 9) & 0xff;
	uint32_t a = 0xa0 | (y & 0x1f);

	return a << 24 | b << 16 | g << 8 | r;
}

static void pattern_surface(struct host1x_pixelbuffer *pixbuf)
{
	unsigned x, y;

	for (y = 0; y < pixbuf->height; y++)
		for (x = 0; x < pixbuf->width; x++)
			set_pixel(pixbuf, x, y, pattern(x, y));

	flush_surface(pixbuf);
}

static void dump_surface(const char *what, struct host1x_pixelbuffer *pixbuf,
			 unsigned x0, unsigned y0, unsigned w, unsigned h)
{
	unsigned x, y;

	invalidate_surface(pixbuf);

	printf("dump %s/%s: %ux%u at %u,%u layout=%u pitch=%u\n",
	       current_test, what, w, h, x0, y0, pixbuf->layout,
	       pixbuf->pitch);

	for (y = y0; y < y0 + h; y++) {
		printf("dump %s/%s: y=%2u", current_test, what, y);

		for (x = x0; x < x0 + w; x++)
			printf(" %08x", get_pixel(pixbuf, x, y));

		printf("\n");
	}
}

/* ------------------------------------------------------------------ */
/* Result accounting                                                  */
/* ------------------------------------------------------------------ */

static void check(int ok, const char *fmt, ...);

/*
 * Whole-surface check: pixels inside the rectangle must hold `inside`, every
 * other pixel `outside`. The first mismatch is reported with its coordinates
 * so an off-by-one in the rectangle or an unmapped edge shows up directly.
 */
static void check_surface(const char *name, struct host1x_pixelbuffer *pixbuf,
			  unsigned x0, unsigned y0, unsigned w, unsigned h,
			  uint32_t inside, uint32_t outside)
{
	unsigned x, y, bad = 0, bx = 0, by = 0;
	uint32_t bv = 0, bw = 0;

	invalidate_surface(pixbuf);

	for (y = 0; y < pixbuf->height; y++) {
		for (x = 0; x < pixbuf->width; x++) {
			int in = x >= x0 && x < x0 + w && y >= y0 && y < y0 + h;
			uint32_t want = in ? inside : outside;
			uint32_t got = get_pixel(pixbuf, x, y);

			if (got != want) {
				if (!bad) {
					bx = x;
					by = y;
					bv = got;
					bw = want;
				}

				bad++;
			}
		}
	}

	check(bad == 0,
	      "%s: %ux%u@%u,%u inside=%08x outside=%08x; %u bad, first %u,%u=%08x want %08x",
	      name, w, h, x0, y0, inside, outside, bad, bx, by, bv, bw);

	if (bad && getenv("GR2D_PROBE_VERBOSE")) {
		unsigned vx = x0 > 2 ? x0 - 2 : 0;
		unsigned vy = y0 > 1 ? y0 - 1 : 0;
		unsigned vw = w + 4;
		unsigned vh = h + 2;

		if (vx + vw > pixbuf->width)
			vw = pixbuf->width - vx;
		if (vy + vh > pixbuf->height)
			vh = pixbuf->height - vy;

		dump_surface(name, pixbuf, vx, vy, vw, vh);
	}
}


static void check(int ok, const char *fmt, ...)
{
	va_list args;

	checks++;
	if (!ok)
		failures++;

	printf("%s %s/", ok ? "ok  " : "FAIL", current_test);
	va_start(args, fmt);
	vprintf(fmt, args);
	va_end(args);
	printf("\n");
}

static void measure(const char *fmt, ...)
{
	va_list args;

	printf("meas %s/", current_test);
	va_start(args, fmt);
	vprintf(fmt, args);
	va_end(args);
	printf("\n");
}

/* A submit that fails is itself a failed check; success adds no check. */
static int expect_ok(int err)
{
	if (err < 0) {
		check(0, "submit failed: %d", err);
		return 0;
	}

	return 1;
}

static void fail_submit(int err)
{
	expect_ok(err);
}

/* ------------------------------------------------------------------ */
/* Class 0x51 operations                                              */
/* ------------------------------------------------------------------ */

#define CONTROLMAIN_SRCSLD	(1u << 6)
#define CONTROLMAIN_TURBOFILL	(1u << 2)
#define CONTROLMAIN_SRC_DEPTH_SAME (1u << 20)
#define CONTROLMAIN_YFLIP	(1u << 14)
#define CONTROLMAIN_YDIR	(1u << 10)
#define CONTROLMAIN_XDIR	(1u << 9)
#define CONTROLMAIN_SB_HFLIP	(1u << 28)
#define CONTROLMAIN_SB_VFLIP	(1u << 27)

#define TILEMODE_SRC_TILED	(1u << 0)
#define TILEMODE_DST_TILED	(1u << 20)

struct op {
	struct host1x_pixelbuffer *src;
	unsigned cls;
	struct host1x_pixelbuffer *dst;
	unsigned sx, sy, dx, dy, w, h;
	int have_src;
	int write_color;
	int fill;
	uint32_t color;

	uint32_t controlmain;
	uint32_t controlsecond;
	uint32_t ropfade;
	uint32_t tilemode;
	uint32_t trigger;

	/* address of the source-stride register; 0x033 by default */
	unsigned src_stride_reg;
	unsigned dst_stride_reg;
	int have_src_stride;
	uint32_t src_stride;

	/* write the trigger at the end instead of the start */
	int trigger_last;
};

static void init_op(struct op *op, struct host1x_pixelbuffer *dst)
{
	memset(op, 0, sizeof(*op));
	op->dst = dst;
	op->ropfade = 0xcc;
	op->trigger = 0x3a;
	op->src_stride_reg = 0x033;
	op->dst_stride_reg = 0x02e;
	op->controlmain = (bytes_per_pixel(dst) >> 1) << 16;
}

static void emit_trigger(struct op *op)
{
	push_reg(0x009, op->trigger);
	push_reg(0x00c, 0x00000000);
}

static int run_op(struct op *op)
{
	unsigned src_stride;

	push(HOST1X_OPCODE_SETCL(0, op->cls ? op->cls : 0x51, 0));

	if (!op->trigger_last)
		emit_trigger(op);

	push_reg(0x01e, op->controlsecond);
	push_reg(0x01f, op->controlmain |
		(op->fill ? CONTROLMAIN_SRCSLD | CONTROLMAIN_TURBOFILL : 0));
	push_reg(0x020, op->ropfade);

	/*
	 * Class 0x51 takes the destination position from DSTPS, so the base
	 * address stays at the surface origin (the 0x52 path folds the origin
	 * into the base instead; see sb_op).
	 */
	push(HOST1X_OPCODE_NONINCR(0x02b, 1));
	push_reloc(op->dst->bo, bo_offset(op->dst, 0, 0));
	push_reg(op->dst_stride_reg, op->dst->pitch);

	if (op->have_src) {
		push(HOST1X_OPCODE_NONINCR(0x031, 1));
		push_reloc(op->src->bo, bo_offset(op->src, 0, 0));

		if (op->have_src_stride)
			src_stride = op->src_stride;
		else
			src_stride = op->src->pitch;

		push_reg(op->src_stride_reg, src_stride);
	}

	/*
	 * Colour and tile mode come before the size/origin words: the engine
	 * latches the register set when the destination origin is written
	 * (measured, see the note), so anything after that lands in the next
	 * operation. The driver's push order has the same property.
	 */
	if (op->write_color)
		push_reg(0x035, op->color);

	push_reg(0x046, op->tilemode);

	push_reg(0x038, op->h << 16 | op->w);

	if (op->have_src)
		push_reg(0x039, op->sy << 16 | op->sx);

	push_reg(0x03a, op->dy << 16 | op->dx);

	if (op->trigger_last)
		emit_trigger(op);

	return submit(5000);
}

/* ------------------------------------------------------------------ */
/* Control: the library's own fill, to separate sequence errors from     */
/* engine/driver problems                                               */
/* ------------------------------------------------------------------ */

/* The library's own sub-rectangle fill, as the reference for the same case. */
static void test_control_rect(void)
{
	struct host1x_pixelbuffer *dst = create_surface(32, 16,
						PIX_BUF_FMT_RGBA8888,
						PIX_BUF_LAYOUT_LINEAR);

	fill_surface(dst, 0xdeadbeef);
	fail_submit(host1x_gr2d_clear_rect(gr2d, dst, 0xaabbccdd, 5, 3, 7, 4));
	check_surface("control-rect/library", dst, 5, 3, 7, 4, 0xaabbccdd,
		      0xdeadbeef);

	host1x_pixelbuffer_free(dst);
}

static void test_raw(void)
{
	struct host1x_pixelbuffer *dst = create_surface(8, 2,
						PIX_BUF_FMT_RGBA8888,
						PIX_BUF_LAYOUT_LINEAR);
	struct op op;
	unsigned i;
	uint32_t *raw;

	/* First: the library's own fill on this exact surface, fully dumped. */
	fail_submit(host1x_gr2d_clear(gr2d, dst, 0x11223344));
	dump_surface("lib", dst, 0, 0, 8, 2);
	raw = (uint32_t *) map(dst);
	printf("raw/lib-bytes: bo_size=%zu bo_offset=%lu pitch=%u handle=%u\n",
	       dst->bo->size, dst->bo->offset, dst->pitch, dst->bo->handle);
	for (i = 0; i < 10; i++)
		printf("raw/lib-word[%u] = %08x\n", i, raw[i]);

	/* map() already points at bo->offset, so step back for the front guard. */
	{
		uint32_t *base = (uint32_t *) ((char *) raw - dst->bo->offset);
		uint32_t *tail = (uint32_t *) ((char *) raw +
						dst->pitch * dst->height);

		printf("raw/guard-head: %08x %08x %08x %08x\n", base[0],
		       base[1], base[2], base[3]);
		printf("raw/guard-tail: %08x %08x\n", tail[0], tail[1]);
	}

	fill_surface(dst, 0xdeadbeef);
	printf("raw/prefill: %08x %08x\n", get_pixel(dst, 0, 0),
	       get_pixel(dst, 7, 1));

	init_op(&op, dst);
	op.write_color = 1;
	op.fill = 1;
	op.color = 0x01020304;
	op.w = 8;
	op.h = 2;
	fail_submit(run_op(&op));

	printf("raw/read-direct: %08x %08x\n", get_pixel(dst, 0, 0),
	       get_pixel(dst, 7, 1));
	HOST1X_BO_FLUSH(dst->bo, dst->bo->offset, dst->pitch * dst->height);
	printf("raw/read-after-flush: %08x %08x\n", get_pixel(dst, 0, 0),
	       get_pixel(dst, 7, 1));
	HOST1X_BO_INVALIDATE(dst->bo, dst->bo->offset, dst->pitch * dst->height);
	printf("raw/read-after-invalidate: %08x %08x\n", get_pixel(dst, 0, 0),
	       get_pixel(dst, 7, 1));

	dump_surface("dst", dst, 0, 0, 4, 2);

	host1x_pixelbuffer_free(dst);
}

static void test_control(void)
{
	struct host1x_pixelbuffer *dst = create_surface(16, 4,
						PIX_BUF_FMT_RGBA8888,
						PIX_BUF_LAYOUT_LINEAR);
	int err;

	fill_surface(dst, 0xdeadbeef);
	err = host1x_gr2d_clear(gr2d, dst, 0x11223344);
	if (err < 0) {
		check(0, "control/library-clear: failed %d", err);
		host1x_pixelbuffer_free(dst);
		return;
	}

	invalidate_surface(dst);
	check(get_pixel(dst, 0, 0) == 0x11223344,
	      "control/library-clear: -> %08x (want 11223344)",
	      get_pixel(dst, 0, 0));

	host1x_pixelbuffer_free(dst);
}

/* ------------------------------------------------------------------ */
/* Class 0x52 operations                                              */
/* ------------------------------------------------------------------ */

struct sb_op {
	struct host1x_pixelbuffer *src;
	struct host1x_pixelbuffer *dst;
	unsigned sx, sy, dx, dy;
	unsigned sw, sh, dw, dh;
	uint32_t vdda, vddaini, hdda, hddainils;
	uint32_t cvr, cub, cur, cug, cvb, cvg, cyx;
	uint32_t sbformat;
	uint32_t controlsb;
	uint32_t controlmain;
	uint32_t tilemode;
};

static void init_sb(struct sb_op *sb, struct host1x_pixelbuffer *src,
		    struct host1x_pixelbuffer *dst)
{
	memset(sb, 0, sizeof(*sb));
	sb->src = src;
	sb->dst = dst;
	/*
	 * RGB -> RGB identity, exactly as host1x-gr2d.c programs it: the
	 * coefficients are 1.7 fixed point (0x80 = 1.0), so 0x180 would scale the
	 * red and blue terms by three.
	 */
	sb->vdda = 0x1000;
	sb->hdda = 0x1000;
	sb->cyx = 0x80;
	sb->cvr = 0x80;
	sb->cub = 0x80;
	sb->cur = 0;
	sb->cug = 0;
	sb->cvb = 0;
	sb->cvg = 0;
	sb->sbformat = 15 << 8 | 15;
	sb->controlsb = 7 << 20;
	sb->controlmain = 1 << 28 | 1 << 27 |
			  (bytes_per_pixel(dst) >> 1) << 16;
}

static int run_sb(struct sb_op *sb)
{
	uint32_t srcbase = bo_offset(sb->src, sb->sx, sb->sy);
	uint32_t dstbase = bo_offset(sb->dst, sb->dx, sb->dy);

	push(HOST1X_OPCODE_SETCL(0, 0x52, 0));
	push_reg(0x009, 0x38);
	push_reg(0x00c, 0x00000001);
	push_reg(0x011, sb->vdda);
	push_reg(0x012, sb->vddaini);
	push_reg(0x013, sb->hdda);
	push_reg(0x014, sb->hddainils);
	push_reg(0x015, sb->cvr << 12 | sb->cub);
	push_reg(0x016, sb->cyx << 24 | sb->cur << 12 | sb->cug);
	push_reg(0x017, sb->cvb << 16 | sb->cvg);
	push_reg(0x01c, sb->sbformat);
	push_reg(0x01d, sb->controlsb);
	push_reg(0x01e, 0);
	push_reg(0x01f, sb->controlmain);
	push_reg(0x046, sb->tilemode);

	push(HOST1X_OPCODE_NONINCR(0x048, 1));
	push_reloc(sb->src->bo, srcbase);
	push(HOST1X_OPCODE_NONINCR(0x049, 1));
	push_reloc(sb->dst->bo, dstbase);

	push(HOST1X_OPCODE_NONINCR(0x02b, 1));
	push_reloc(sb->dst->bo, dstbase);
	push_reg(0x02e, sb->dst->pitch);
	push(HOST1X_OPCODE_NONINCR(0x031, 1));
	push_reloc(sb->src->bo, srcbase);
	push_reg(0x033, sb->src->pitch);
	push_reg(0x037, sb->sh << 16 | sb->sw);
	push_reg(0x038, sb->dh << 16 | sb->dw);

	return submit(5000);
}

/*
 * One 0x52 operation on a fresh pair of surfaces, 1:1 unless the caller set
 * scale/offset fields. Fills the source with a ramp that lets the readback say
 * which source pixel ended up where.
 */
static struct host1x_pixelbuffer *ramp_surface(unsigned w, unsigned h)
{
	struct host1x_pixelbuffer *pixbuf = create_surface(w, h,
						   PIX_BUF_FMT_RGBA8888,
						   PIX_BUF_LAYOUT_LINEAR);
	unsigned x, y;

	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++)
			set_pixel(pixbuf, x, y,
				  (0x70u + (y & 0xf)) << 24 |
				  (0x40u + (y & 0x3f)) << 16 |
				  (0x80u + (y & 0x7f)) << 8 |
				  ((x * 8 + 1) & 0xff));

	flush_surface(pixbuf);

	return pixbuf;
}

/* Which source x did output pixel x sample? Red carries x*8+1. */
static int ramp_source_x(uint32_t value)
{
	return ((value & 0xff) - 1) / 8;
}

/* ------------------------------------------------------------------ */
/* Tests: class 0x51 fill                                             */
/* ------------------------------------------------------------------ */

static void test_fill_basic(void)
{
	struct host1x_pixelbuffer *dst = create_surface(32, 16,
						PIX_BUF_FMT_RGBA8888,
						PIX_BUF_LAYOUT_LINEAR);
	struct op op;
	unsigned x, y;
	int ok;

	/* Full-surface fill: the baseline every other fill test is compared to. */
	fill_surface(dst, 0xdeadbeef);
	init_op(&op, dst);
	op.write_color = 1;
	op.fill = 1;
	op.color = 0x11223344;
	op.w = 32;
	op.h = 16;
	fail_submit(run_op(&op));
	invalidate_surface(dst);
	ok = 1;
	for (y = 0; y < 16; y++)
		for (x = 0; x < 32; x++)
			if (get_pixel(dst, x, y) != 0x11223344)
				ok = 0;
	check(ok, "fill-basic/full: 32x16@0,0 colour=0x11223344 -> %08x",
	      get_pixel(dst, 0, 0));

	/* Sub-rectangle: only the rectangle may change. */
	fill_surface(dst, 0xdeadbeef);
	init_op(&op, dst);
	op.write_color = 1;
	op.fill = 1;
	op.color = 0xaabbccdd;
	op.w = 7;
	op.h = 4;
	op.dx = 5;
	op.dy = 3;
	fail_submit(run_op(&op));
	check_surface("fill-basic/rect", dst, 5, 3, 7, 4, 0xaabbccdd, 0xdeadbeef);

	/* One pixel at the bottom-right corner (the last addressable pixel). */
	fill_surface(dst, 0xdeadbeef);
	init_op(&op, dst);
	op.write_color = 1;
	op.fill = 1;
	op.color = 0x01020304;
	op.w = 1;
	op.h = 1;
	op.dx = 31;
	op.dy = 15;
	fail_submit(run_op(&op));
	invalidate_surface(dst);
	check(get_pixel(dst, 31, 15) == 0x01020304 &&
	      get_pixel(dst, 30, 15) == 0xdeadbeef &&
	      get_pixel(dst, 31, 14) == 0xdeadbeef,
	      "fill-basic/corner: 1x1@31,15 -> %08x",
	      get_pixel(dst, 31, 15));

	/* Size zero: a zero-sized rectangle must write nothing. */
	fill_surface(dst, 0xdeadbeef);
	init_op(&op, dst);
	op.write_color = 1;
	op.fill = 1;
	op.color = 0x55555555;
	op.w = 0;
	op.h = 0;
	op.dx = 8;
	op.dy = 8;
	fail_submit(run_op(&op));
	invalidate_surface(dst);
	check(get_pixel(dst, 8, 8) == 0xdeadbeef,
	      "fill-basic/zero-size: colour=0x55555555 -> %08x",
	      get_pixel(dst, 8, 8));

	/* Trigger position: the driver writes it before the register set. */
	fill_surface(dst, 0xdeadbeef);
	init_op(&op, dst);
	op.write_color = 1;
	op.fill = 1;
	op.color = 0x66778899;
	op.w = 4;
	op.h = 2;
	op.trigger_last = 1;
	fail_submit(run_op(&op));
	invalidate_surface(dst);
	check(get_pixel(dst, 0, 0) == 0x66778899,
	      "fill-basic/trigger-last: colour=0x66778899 -> %08x",
	      get_pixel(dst, 0, 0));

	host1x_pixelbuffer_free(dst);
}

static void test_fill_bpp(void)
{
	struct host1x_pixelbuffer *dst8 = create_surface(32, 16,
						PIX_BUF_FMT_A8,
						PIX_BUF_LAYOUT_LINEAR);
	struct host1x_pixelbuffer *dst16 = create_surface(32, 16,
						PIX_BUF_FMT_RGB565,
						PIX_BUF_LAYOUT_LINEAR);
	struct host1x_pixelbuffer *dst32 = create_surface(32, 16,
						PIX_BUF_FMT_RGBA8888,
						PIX_BUF_LAYOUT_LINEAR);
	struct op op;
	unsigned x, y;
	int ok;

	fill_surface(dst8, 0x11);
	init_op(&op, dst8);
	op.fill = 1;
	op.write_color = 1;
	op.color = 0x5a;
	op.w = 32;
	op.h = 16;
	fail_submit(run_op(&op));
	invalidate_surface(dst8);
	ok = 1;
	for (y = 0; y < 16; y++)
		for (x = 0; x < 32; x++)
			if (get_pixel(dst8, x, y) != 0x5a)
				ok = 0;
	check(ok, "fill-bpp/8: controlmain=0x%08x colour=0x0000005a -> %02x pitch=%u",
	       op.controlmain, get_pixel(dst8, 0, 0), dst8->pitch);

	/* The colour word is wider than the pixel: which part is stored? */
	fill_surface(dst8, 0x11);
	init_op(&op, dst8);
	op.fill = 1;
	op.write_color = 1;
	op.color = 0x12345678;
	op.w = 32;
	op.h = 16;
	fail_submit(run_op(&op));
	invalidate_surface(dst8);
	check(get_pixel(dst8, 0, 0) == (0x12345678 & 0xff),
	      "fill-bpp/8-truncate: colour=0x12345678 -> %02x",
	      get_pixel(dst8, 0, 0));

	fill_surface(dst16, 0x1111);
	init_op(&op, dst16);
	op.fill = 1;
	op.write_color = 1;
	op.color = 0xf81f;
	op.w = 32;
	op.h = 16;
	fail_submit(run_op(&op));
	invalidate_surface(dst16);
	ok = 1;
	for (y = 0; y < 16; y++)
		for (x = 0; x < 32; x++)
			if (get_pixel(dst16, x, y) != 0xf81f)
				ok = 0;
	check(ok, "fill-bpp/16: controlmain=0x%08x colour=0x0000f81f -> %04x pitch=%u",
	       op.controlmain, get_pixel(dst16, 0, 0), dst16->pitch);

	fill_surface(dst16, 0x1111);
	init_op(&op, dst16);
	op.fill = 1;
	op.write_color = 1;
	op.color = 0x12345678;
	op.w = 32;
	op.h = 16;
	fail_submit(run_op(&op));
	invalidate_surface(dst16);
	check(get_pixel(dst16, 0, 0) == (0x12345678 & 0xffff),
	      "fill-bpp/16-truncate: colour=0x12345678 -> %04x",
	      get_pixel(dst16, 0, 0));

	fill_surface(dst32, 0x11111111);
	init_op(&op, dst32);
	op.fill = 1;
	op.write_color = 1;
	op.color = 0x12345678;
	op.w = 32;
	op.h = 16;
	fail_submit(run_op(&op));
	invalidate_surface(dst32);
	check(get_pixel(dst32, 0, 0) == 0x12345678,
	      "fill-bpp/32: controlmain=0x%08x colour=0x12345678 -> %08x",
	      op.controlmain, get_pixel(dst32, 0, 0));

	/*
	 * Destination depth code 2 (32 bpp) on a 16-bpp surface: the fill still
	 * writes at the programmed bpp code, so the stored values show which
	 * width the engine used.
	 */
	fill_surface(dst16, 0x1111);
	init_op(&op, dst16);
	op.fill = 1;
	op.write_color = 1;
	op.color = 0x12345678;
	op.w = 8;
	op.h = 2;
	op.controlmain = 2 << 16 | CONTROLMAIN_SRCSLD | CONTROLMAIN_TURBOFILL;
	fail_submit(run_op(&op));
	invalidate_surface(dst16);
	measure("fill-bpp/16-depthcode2: controlmain=0x%08x -> %08x %08x %08x %08x",
		op.controlmain, get_pixel(dst16, 0, 0), get_pixel(dst16, 1, 0),
		get_pixel(dst16, 2, 0), get_pixel(dst16, 3, 0));

	/* Depth code 0 on a 32-bpp surface, same question. */
	fill_surface(dst32, 0x11111111);
	init_op(&op, dst32);
	op.fill = 1;
	op.write_color = 1;
	op.color = 0x12345678;
	op.w = 8;
	op.h = 2;
	op.controlmain = 0 << 16 | CONTROLMAIN_SRCSLD | CONTROLMAIN_TURBOFILL;
	fail_submit(run_op(&op));
	invalidate_surface(dst32);
	measure("fill-bpp/32-depthcode0: controlmain=0x%08x -> %08x %08x %08x %08x",
		op.controlmain, get_pixel(dst32, 0, 0), get_pixel(dst32, 1, 0),
		get_pixel(dst32, 2, 0), get_pixel(dst32, 3, 0));

	host1x_pixelbuffer_free(dst8);
	host1x_pixelbuffer_free(dst16);
	host1x_pixelbuffer_free(dst32);
}

/*
 * Fill geometry sweep: which pixels does a fill rectangle actually cover?
 * Reports the bounding box of changed pixels, so a truncation or an origin
 * offset is visible instead of being averaged into a pass/fail.
 */
static void geometry_case(struct host1x_pixelbuffer *dst, const char *name,
			  unsigned w, unsigned h, unsigned dx, unsigned dy,
			  uint32_t controlmain, int fill)
{
	struct op op;
	unsigned x, y, count = 0;
	unsigned x0 = 0xffff, x1 = 0, y0 = 0xffff, y1 = 0;

	uint32_t prefill = 0xaaaaaaaa;
	uint32_t colour = 0x55555555;
	const char *env;

	if ((env = getenv("GR2D_PROBE_PREFILL")))
		prefill = strtoul(env, NULL, 0);
	if ((env = getenv("GR2D_PROBE_COLOUR")))
		colour = strtoul(env, NULL, 0);

	fill_surface(dst, prefill);
	init_op(&op, dst);
	op.write_color = 1;
	op.fill = fill;
	op.color = colour;
	op.w = w;
	op.h = h;
	op.dx = dx;
	op.dy = dy;
	op.controlmain = controlmain;

	if (run_op(&op) < 0) {
		check(0, "geom/%s: submit failed", name);
		return;
	}

	invalidate_surface(dst);

	for (y = 0; y < dst->height; y++) {
		for (x = 0; x < dst->width; x++) {
			if (get_pixel(dst, x, y) == colour) {
				count++;
				if (x < x0)
					x0 = x;
				if (x > x1)
					x1 = x;
				if (y < y0)
					y0 = y;
				if (y > y1)
					y1 = y;
			}
		}
	}

	if (!count) {
		measure("geom/%s: w=%u h=%u at %u,%u controlmain=0x%08x -> nothing written",
			name, w, h, dx, dy, controlmain);
		return;
	}

	measure("geom/%s: w=%u h=%u at %u,%u controlmain=0x%08x -> %u px, bbox %u..%u x %u..%u",
		name, w, h, dx, dy, controlmain, count, x0, x1, y0, y1);
}

static void test_geom(void)
{
	struct host1x_pixelbuffer *dst = create_surface(32, 16,
						PIX_BUF_FMT_RGBA8888,
						PIX_BUF_LAYOUT_LINEAR);
	static const unsigned sizes[][2] = {
		{ 32, 16 }, { 1, 1 }, { 2, 1 }, { 3, 1 }, { 4, 1 }, { 5, 1 }, { 8, 1 },
		{ 16, 1 }, { 32, 1 }, { 8, 2 }, { 8, 4 }, { 8, 8 }, { 8, 16 },
	};
	uint32_t base = 2 << 16;
	unsigned i;

	for (i = 0; i < ARRAY_SIZE(sizes); i++) {
		char name[64];

		snprintf(name, sizeof(name), "%ux%u", sizes[i][0], sizes[i][1]);
		geometry_case(dst, name, sizes[i][0], sizes[i][1], 0, 0, base, 1);
	}

	geometry_case(dst, "7x4@5,3", 7, 4, 5, 3, base, 1);
	geometry_case(dst, "7x4@0,0", 7, 4, 0, 0, base, 1);
	geometry_case(dst, "4x4@3,2", 4, 4, 3, 2, base, 1);
	geometry_case(dst, "8x2@1,1", 8, 2, 1, 1, base, 1);
	geometry_case(dst, "8x2@0,1", 8, 2, 0, 1, base, 1);
	geometry_case(dst, "8x2@1,0", 8, 2, 1, 0, base, 1);

	/* Same rectangles without the turbo-fill bit. */
	geometry_case(dst, "7x4@5,3-nosrcsld", 7, 4, 5, 3, base, 0);
	geometry_case(dst, "8x2-noturbo", 8, 2, 0, 0, base | CONTROLMAIN_SRCSLD, 0);
	geometry_case(dst, "8x2-nosrcsld", 8, 2, 0, 0, base | CONTROLMAIN_TURBOFILL, 0);

	host1x_pixelbuffer_free(dst);
}

static void test_fill_controlmain(void)
{
	/*
	 * One bit at a time, each in its own process: a bit that wedges the engine
	 * must not queue every later job behind it. GR2D_PROBE_BITS picks a subset
	 * so a bisection costs one run (and at most one reboot) per bit.
	 */
	static const unsigned bits[] = {
		0, 1, 3, 4, 5, 7, 8, 9, 10, 11, 12, 13, 14, 15,
		16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28,
	};
	unsigned selected[ARRAY_SIZE(bits)];
	const unsigned *list = bits;
	unsigned nbits = ARRAY_SIZE(bits);
	const char *envbits = getenv("GR2D_PROBE_BITS");
	struct host1x_pixelbuffer *dst = create_surface(16, 4,
						PIX_BUF_FMT_RGBA8888,
						PIX_BUF_LAYOUT_LINEAR);
	uint32_t base = 2 << 16 | CONTROLMAIN_SRCSLD | CONTROLMAIN_TURBOFILL;
	struct op op;
	unsigned i, x, y;

	if (envbits) {
		const char *p = envbits;

		nbits = 0;
		while (*p && nbits < ARRAY_SIZE(bits)) {
			char *end;
			unsigned long v = strtoul(p, &end, 0);

			if (end == p)
				break;
			selected[nbits++] = (unsigned) v;
			p = (*end == ',') ? end + 1 : end;
		}

		list = selected;
	}

	/*
	 * Baseline first: this is the word every single-bit variant is derived
	 * from, so a failing baseline invalidates the whole sweep.
	 */
	fill_surface(dst, 0xdeadbeef);
	init_op(&op, dst);
	op.write_color = 1;
	op.color = 0x01020304;
	op.w = 16;
	op.h = 4;
	op.controlmain = base;
	fail_submit(run_op(&op));
	invalidate_surface(dst);
	check(get_pixel(dst, 0, 0) == 0x01020304 &&
	      get_pixel(dst, 15, 3) == 0x01020304,
	      "fill-controlmain/base: controlmain=0x%08x -> %08x %08x", base,
	      get_pixel(dst, 0, 0), get_pixel(dst, 15, 3));

	for (i = 0; i < nbits; i++) {
		unsigned bit = list[i];
		unsigned changed = 0;
		uint32_t first, last;
		int ok = 1;

		fill_surface(dst, 0xdeadbeef);
		init_op(&op, dst);
		op.write_color = 1;
		op.color = 0x01020304;
		op.w = 16;
		op.h = 4;
		op.controlmain = base | (1u << bit);

		if (run_op(&op) < 0) {
			/*
			 * Stop here: the channel is stuck, so every later bit would
			 * only queue behind it and the run would stop meaning anything.
			 */
			check(0, "fill-controlmain/bit%u: submit did not complete (controlmain=0x%08x)",
			      bit, op.controlmain);
			break;
		}

		invalidate_surface(dst);
		first = get_pixel(dst, 0, 0);
		last = get_pixel(dst, 15, 3);

		for (y = 0; y < 4; y++)
			for (x = 0; x < 16; x++)
				if (get_pixel(dst, x, y) != 0x01020304)
					changed++;

		if (first != 0x01020304 || last != 0x01020304)
			ok = 0;

		measure("fill-controlmain/bit%u: controlmain=0x%08x first=%08x last=%08x changed_px=%u/%u%s",
			bit, op.controlmain, first, last, changed, 16 * 4,
			ok ? "" : "  <- not an exact fill");
	}

	/* The two control bits this word is known for, cleared. */
	fill_surface(dst, 0xdeadbeef);
	init_op(&op, dst);
	op.write_color = 1;
	op.color = 0x01020304;
	op.w = 16;
	op.h = 4;
	op.controlmain = base & ~CONTROLMAIN_SRCSLD;
	fail_submit(run_op(&op));
	invalidate_surface(dst);
	check(get_pixel(dst, 0, 0) != 0x01020304,
	      "fill-controlmain/no-srcsld: controlmain=0x%08x -> %08x (must not be the constant)",
	      op.controlmain, get_pixel(dst, 0, 0));

	fill_surface(dst, 0xdeadbeef);
	init_op(&op, dst);
	op.write_color = 1;
	op.color = 0x01020304;
	op.w = 16;
	op.h = 4;
	op.controlmain = base & ~CONTROLMAIN_TURBOFILL;
	fail_submit(run_op(&op));
	invalidate_surface(dst);
	measure("fill-controlmain/no-turbofill: controlmain=0x%08x -> %08x",
		op.controlmain, get_pixel(dst, 0, 0));

	host1x_pixelbuffer_free(dst);
}

/* ------------------------------------------------------------------ */
/* Tests: ROPFADE                                                     */
/* ------------------------------------------------------------------ */

static void test_ropfade(void)
{
	/*
	 * Source and destination are set up so that every bit position sees all
	 * four combinations of (source bit, destination bit) in one copy:
	 * pixel 4b+0 = (0,0), 4b+1 = (1<<b,0), 4b+2 = (0,1<<b), 4b+3 = (1<<b,1<<b).
	 */
	struct host1x_pixelbuffer *src = create_surface(32, 1,
						PIX_BUF_FMT_RGBA8888,
						PIX_BUF_LAYOUT_LINEAR);
	struct host1x_pixelbuffer *dst = create_surface(32, 1,
						PIX_BUF_FMT_RGBA8888,
						PIX_BUF_LAYOUT_LINEAR);
	static const uint32_t codes[] = {
		0x00, 0x0f, 0x33, 0x55, 0x66, 0x99, 0xaa, 0xcc, 0xf0, 0xff,
	};
	struct op op;
	unsigned i, b, x;
	int ok;

	for (i = 0; i < ARRAY_SIZE(codes); i++) {
		char table[9];

		/*
		 * Rebuild the (source bit, destination bit) pattern before every run:
		 * an earlier version of this test reused a destination that a constant
		 * prefill had flattened, which made every truth table read ffff.
		 */
		for (b = 0; b < 8; b++) {
			for (x = 0; x < 4; x++) {
				unsigned bit = (x == 1 || x == 3) ? 1u << b : 0;
				unsigned bit_dst = (x == 2 || x == 3) ? 1u << b : 0;

				set_pixel(src, 4 * b + x, 0, bit);
				set_pixel(dst, 4 * b + x, 0, bit_dst);
			}
		}
		flush_surface(src);
		flush_surface(dst);

		init_op(&op, dst);
		op.src = src;
		op.have_src = 1;
		op.w = 32;
		op.h = 1;
		op.controlmain = 2 << 16 | CONTROLMAIN_SRC_DEPTH_SAME;
		op.ropfade = codes[i];

		if (run_op(&op) < 0) {
			check(0, "ropfade/0x%02x: submit failed", codes[i]);
			continue;
		}

		invalidate_surface(dst);

		for (b = 0; b < 8; b++) {
			unsigned t = 0;

			for (x = 0; x < 4; x++)
				if ((get_pixel(dst, 4 * b + x, 0) >> b) & 1)
					t |= 1u << x;

			table[b] = "0123456789abcdef"[t];
		}
		table[8] = 0;

		measure("ropfade/0x%02x: per-bit truth table (sd=00,10,01,11) = %s",
			codes[i], table);
	}

	/* Plain copy check on constant surfaces: 0xcc must reproduce the source. */
	{
		fill_surface(src, 0x12345678);
		fill_surface(dst, 0x00000000);
		init_op(&op, dst);
		op.src = src;
		op.have_src = 1;
		op.w = 8;
		op.h = 1;
		op.controlmain = 2 << 16 | CONTROLMAIN_SRC_DEPTH_SAME;
		op.ropfade = 0xcc;
		fail_submit(run_op(&op));
		invalidate_surface(dst);
		check(get_pixel(dst, 0, 0) == 0x12345678,
		      "ropfade/0xcc-copy: src=0x12345678 dst=0 -> %08x",
		      get_pixel(dst, 0, 0));
	}

	/* The high byte as a fade / blend coefficient, with a known pair. */
	{
		static const uint32_t fades[] = {
			0x00cc, 0x40cc, 0x80cc, 0xc0cc, 0xffcc,
		};

		for (i = 0; i < ARRAY_SIZE(fades); i++) {
			fill_surface(src, 0xffffffff);
			fill_surface(dst, 0x00000000);
			init_op(&op, dst);
			op.src = src;
			op.have_src = 1;
			op.w = 8;
			op.h = 1;
			op.controlmain = 2 << 16 | CONTROLMAIN_SRC_DEPTH_SAME;
			op.ropfade = fades[i];
			fail_submit(run_op(&op));
			invalidate_surface(dst);
			measure("ropfade/fade-0x%08x: src=ffffffff dst=00000000 -> %08x",
				fades[i], get_pixel(dst, 0, 0));
		}
	}

	/* Same question for the fill path, where there is no source surface. */
	{
		static const uint32_t fill_rops[] = { 0x00, 0x33, 0xcc, 0xff };

		for (i = 0; i < ARRAY_SIZE(fill_rops); i++) {
			fill_surface(dst, 0x5a5a5a5a);
			init_op(&op, dst);
			op.write_color = 1;
			op.color = 0xa5a5a5a5;
			op.w = 8;
			op.h = 1;
			op.controlmain = 2 << 16 | CONTROLMAIN_SRCSLD |
					 CONTROLMAIN_TURBOFILL;
			op.ropfade = fill_rops[i];
			fail_submit(run_op(&op));
			invalidate_surface(dst);
			measure("ropfade/fill-0x%02x: colour=a5a5a5a5 dst=5a5a5a5a -> %08x",
				fill_rops[i], get_pixel(dst, 0, 0));
		}
	}

	/* A control that the truth-table experiment itself is sensitive. */
	ok = 1;
	for (b = 0; b < 8; b++) {
		uint32_t s = pattern(4 * b, 0);
		uint32_t d = pattern(4 * b + 1, 0);

		if ((s & 0xff) == (d & 0xff))
			ok = 0;
	}
	check(ok, "ropfade/sensitivity: source and destination differ in every bit position");

	host1x_pixelbuffer_free(src);
	host1x_pixelbuffer_free(dst);
}

/* ------------------------------------------------------------------ */
/* Tests: class 0x51 copy                                             */
/* ------------------------------------------------------------------ */

static void test_copy_basic(void)
{
	struct host1x_pixelbuffer *src = create_surface(32, 16,
						PIX_BUF_FMT_RGBA8888,
						PIX_BUF_LAYOUT_LINEAR);
	struct host1x_pixelbuffer *dst = create_surface(32, 16,
						PIX_BUF_FMT_RGBA8888,
						PIX_BUF_LAYOUT_LINEAR);
	struct op op;
	unsigned x, y;
	int ok;

	pattern_surface(src);
	fill_surface(dst, 0xdeadbeef);

	init_op(&op, dst);
	op.src = src;
	op.have_src = 1;
	op.w = 16;
	op.h = 8;
	op.sx = 2;
	op.sy = 3;
	op.dx = 9;
	op.dy = 5;
	op.controlmain = 2 << 16 | CONTROLMAIN_SRC_DEPTH_SAME;
	fail_submit(run_op(&op));
	invalidate_surface(dst);
	ok = 1;
	for (y = 0; y < 16; y++)
		for (x = 0; x < 32; x++) {
			int inside = x >= 9 && x < 25 && y >= 5 && y < 13;
			uint32_t want = inside ? pattern(x - 9 + 2, y - 5 + 3)
					       : 0xdeadbeef;

			if (get_pixel(dst, x, y) != want)
				ok = 0;
		}
	check(ok, "copy-basic/offset: 16x8 src@2,3 dst@9,5 -> %08x (want %08x)",
	      get_pixel(dst, 9, 5), pattern(2, 3));

	/*
	 * Which register carries the source stride in class 0x51? Write the
	 * correct pitch to 0x033 and a bogus one to 0x034, then the reverse.
	 */
	fill_surface(dst, 0xdeadbeef);
	init_op(&op, dst);
	op.src = src;
	op.have_src = 1;
	op.w = 16;
	op.h = 8;
	op.controlmain = 2 << 16 | CONTROLMAIN_SRC_DEPTH_SAME;
	fail_submit(run_op(&op));
	invalidate_surface(dst);
	check(get_pixel(dst, 0, 0) == pattern(0, 0) &&
	      get_pixel(dst, 15, 7) == pattern(15, 7),
	      "copy-basic/stride-default: 0x033=%u -> %08x (want %08x)",
	      src->pitch, get_pixel(dst, 15, 7), pattern(15, 7));

	fill_surface(dst, 0xdeadbeef);
	init_op(&op, dst);
	op.src = src;
	op.have_src = 1;
	op.w = 16;
	op.h = 8;
	op.controlmain = 2 << 16 | CONTROLMAIN_SRC_DEPTH_SAME;
	op.have_src_stride = 1;
	op.src_stride = 0;
	fail_submit(run_op(&op));
	invalidate_surface(dst);
	measure("copy-basic/srcstride-0x033-zero: row1 first pixel %08x (correct copy would be %08x)",
		get_pixel(dst, 0, 1), pattern(0, 1));

	/* Force the copy to use 0x034 instead and leave 0x033 bogus. */
	fill_surface(dst, 0xdeadbeef);
	init_op(&op, dst);
	op.src = src;
	op.have_src = 1;
	op.w = 16;
	op.h = 8;
	op.controlmain = 2 << 16 | CONTROLMAIN_SRC_DEPTH_SAME;
	op.src_stride_reg = 0x034;
	fail_submit(run_op(&op));
	invalidate_surface(dst);
	measure("copy-basic/stride-0x034: 0x034=%u 0x033 unwritten -> %08x (want %08x)",
		src->pitch, get_pixel(dst, 0, 1), pattern(0, 1));

	host1x_pixelbuffer_free(src);
	host1x_pixelbuffer_free(dst);
}

/*
 * Same-surface copy. The driver moves the origin by (width - 1)/(height - 1)
 * and sets the direction bit when the destination lies beyond the source, so
 * the backwards walk starts on the last pixel of the rectangle. Both forms are
 * run here: the driver's form must reproduce the pre-copy image exactly, the
 * form without the direction bit is an overlap hazard and is only recorded.
 */
static void overlap_case(struct host1x_pixelbuffer *surf, const char *name,
			 uint32_t before[32 * 16], unsigned sx, unsigned sy,
			 unsigned dx, unsigned dy, unsigned w, unsigned h,
			 uint32_t dirbits, int shift, int expect_exact)
{
	struct op op;
	unsigned x, y, bad = 0, bx = 0, by = 0;
	uint32_t bv = 0, bw = 0;

	pattern_surface(surf);
	for (y = 0; y < 16; y++)
		for (x = 0; x < 32; x++)
			before[y * 32 + x] = get_pixel(surf, x, y);

	init_op(&op, surf);
	op.src = surf;
	op.have_src = 1;
	op.w = w;
	op.h = h;
	/* shift 1: driver form (both origins); shift 2: destination only. */
	op.sx = sx + (shift == 1 ? w - 1 : 0);
	op.sy = sy + (shift == 1 ? h - 1 : 0);
	op.dx = dx + (shift ? w - 1 : 0);
	op.dy = dy + (shift ? h - 1 : 0);
	op.controlmain = 2 << 16 | CONTROLMAIN_SRC_DEPTH_SAME | dirbits;

	if (run_op(&op) < 0) {
		check(0, "%s: submit failed", name);
		return;
	}

	invalidate_surface(surf);

	for (y = 0; y < 16; y++) {
		for (x = 0; x < 32; x++) {
			int in = x >= dx && x < dx + w && y >= dy &&
				 y < dy + h;
			uint32_t want = in ?
				before[(sy + (y - dy)) * 32 + sx + (x - dx)] :
				before[y * 32 + x];


			if (get_pixel(surf, x, y) != want) {
				if (!bad) {
					bx = x;
					by = y;
					bv = get_pixel(surf, x, y);
					bw = want;
				}

				bad++;
			}
		}
	}

	if (expect_exact)
		check(bad == 0,
		      "%s: %ux%u src %u,%u -> dst %u,%u controlmain=0x%08x; %u bad, first %u,%u=%08x want %08x",
		      name, w, h, sx, sy, dx, dy, op.controlmain, bad, bx, by,
		      bv, bw);
	else {
		char rows[128];
		unsigned n = 0;

		/* G carries y*16+7, so the first pixel of a row names its row. */
		for (y = dy; y < dy + h && y < 16; y++) {
			unsigned g = (get_pixel(surf, dx, y) >> 8) & 0xff;

			n += snprintf(rows + n, sizeof(rows) - n, " %d",
				      ((int) g - 7) / 16);
		}

		measure("%s: %ux%u src %u,%u -> dst %u,%u controlmain=0x%08x; %u px differ, source row per dst row:%s",
			name, w, h, sx, sy, dx, dy, op.controlmain, bad, rows);
	}
}

static void test_copy_overlap(void)
{
	struct host1x_pixelbuffer *surf = create_surface(32, 16,
						PIX_BUF_FMT_RGBA8888,
						PIX_BUF_LAYOUT_LINEAR);
	uint32_t before[32 * 16];

	/* Overlap to the right/down: needs the direction bits (driver's form). */
	overlap_case(surf, "x-right-xdir", before, 4, 6, 8, 6, 12, 1,
		     CONTROLMAIN_XDIR, 1, 1);
	overlap_case(surf, "y-down-ydir", before, 2, 2, 2, 5, 8, 6,
		     CONTROLMAIN_YDIR, 1, 0);
	overlap_case(surf, "y-down-ydir-shiftDstOnly", before, 2, 2, 2, 5, 8, 6,
		     CONTROLMAIN_YDIR, 2, 0);
	overlap_case(surf, "xy-diagonal", before, 3, 3, 9, 7, 10, 5,
		     CONTROLMAIN_XDIR | CONTROLMAIN_YDIR, 1, 1);

	/* Forward-safe overlaps: no direction bit needed (driver's form too). */
	overlap_case(surf, "x-left-nodir", before, 8, 6, 4, 6, 12, 1, 0, 0, 1);
	overlap_case(surf, "y-up-nodir", before, 2, 6, 2, 3, 8, 6, 0, 0, 1);

	/* The same overlaps without the direction bit: recorded, not asserted. */
	overlap_case(surf, "x-right-nodir", before, 4, 6, 8, 6, 12, 1, 0, 0, 0);
	overlap_case(surf, "y-down-nodir", before, 2, 2, 2, 5, 8, 6, 0, 0, 0);
	overlap_case(surf, "xy-nodir", before, 3, 3, 9, 7, 10, 5, 0, 0, 0);

	host1x_pixelbuffer_free(surf);
}

/*
 * Source flips in class 0x51. The driver's yflip passes a negative height,
 * which turns into "yflip bit + destination origin moved to the last row", so
 * both halves are varied separately here: the bit alone, and the bit with the
 * origin shift the driver performs.
 */
static void test_copy_flip(void)
{
	struct host1x_pixelbuffer *src = create_surface(16, 8,
						PIX_BUF_FMT_RGBA8888,
						PIX_BUF_LAYOUT_LINEAR);
	struct host1x_pixelbuffer *dst = create_surface(16, 8,
						PIX_BUF_FMT_RGBA8888,
						PIX_BUF_LAYOUT_LINEAR);
	struct op op;
	unsigned x, y, bad;
	uint32_t controlmain;

	pattern_surface(src);

	/* Baseline: plain copy, must be exact. */
	fill_surface(dst, 0xdeadbeef);
	init_op(&op, dst);
	op.src = src;
	op.have_src = 1;
	op.w = 16;
	op.h = 8;
	op.controlmain = 2 << 16 | CONTROLMAIN_SRC_DEPTH_SAME;
	fail_submit(run_op(&op));
	invalidate_surface(dst);
	bad = 0;
	for (y = 0; y < 8; y++)
		for (x = 0; x < 16; x++)
			if (get_pixel(dst, x, y) != pattern(x, y))
				bad++;
	check(bad == 0, "copy-flip/none: unflipped copy of the pattern, %u bad", bad);

	/* YFLIP with the driver's origin shift: expect a vertical mirror. */
	fill_surface(dst, 0xdeadbeef);
	init_op(&op, dst);
	op.src = src;
	op.have_src = 1;
	op.w = 16;
	op.h = 8;
	op.dy = 7;
	op.controlmain = 2 << 16 | CONTROLMAIN_SRC_DEPTH_SAME |
			 CONTROLMAIN_YFLIP;
	fail_submit(run_op(&op));
	invalidate_surface(dst);
	bad = 0;
	for (y = 0; y < 8; y++)
		for (x = 0; x < 16; x++)
			if (get_pixel(dst, x, y) != pattern(x, 7 - y))
				bad++;
	check(bad == 0, "copy-flip/bit14+dy7: vertical mirror, %u bad, (0,0)=%08x want %08x",
	      bad, get_pixel(dst, 0, 0), pattern(0, 7));

	/* The bit on its own, and the two surface-blit flip bits. */
	{
		static const struct {
			const char *name;
			uint32_t bit;
		} bits[] = {
			{ "bit14-only", CONTROLMAIN_YFLIP },
			{ "bit27", CONTROLMAIN_SB_VFLIP },
			{ "bit28", CONTROLMAIN_SB_HFLIP },
		};
		unsigned i;

		for (i = 0; i < ARRAY_SIZE(bits); i++) {
			fill_surface(dst, 0xdeadbeef);
			init_op(&op, dst);
			op.src = src;
			op.have_src = 1;
			op.w = 16;
			op.h = 8;
			op.controlmain = 2 << 16 |
					 CONTROLMAIN_SRC_DEPTH_SAME | bits[i].bit;
			controlmain = op.controlmain;
			fail_submit(run_op(&op));
			invalidate_surface(dst);
			measure("copy-flip/%s: controlmain=0x%08x -> (0,0)=%08x (0,7)=%08x (15,0)=%08x; unflipped %08x %08x %08x",
				bits[i].name, controlmain, get_pixel(dst, 0, 0),
				get_pixel(dst, 0, 7), get_pixel(dst, 15, 0),
				pattern(0, 0), pattern(0, 7), pattern(15, 0));
		}
	}

	host1x_pixelbuffer_free(src);
	host1x_pixelbuffer_free(dst);
}

static void test_copy_srcdepth(void)
{
	struct host1x_pixelbuffer *src8 = create_surface(16, 4,
						PIX_BUF_FMT_A8,
						PIX_BUF_LAYOUT_LINEAR);
	struct host1x_pixelbuffer *dst = create_surface(16, 4,
						PIX_BUF_FMT_RGBA8888,
						PIX_BUF_LAYOUT_LINEAR);
	struct op op;
	unsigned x;

	for (x = 0; x < 16; x++)
		set_pixel(src8, x, 0, 0x10 + x);
	flush_surface(src8);

	/* Source depth "same" with an 8-bpp source against a 32-bpp target. */
	fill_surface(dst, 0xdeadbeef);
	init_op(&op, dst);
	op.src = src8;
	op.have_src = 1;
	op.w = 8;
	op.h = 1;
	op.controlmain = 2 << 16 | CONTROLMAIN_SRC_DEPTH_SAME;
	fail_submit(run_op(&op));
	invalidate_surface(dst);
	measure("copy-srcdepth/same: src8 0x10..0x17 -> %08x %08x %08x %08x",
		get_pixel(dst, 0, 0), get_pixel(dst, 1, 0),
		get_pixel(dst, 2, 0), get_pixel(dst, 3, 0));

	/* Source depth "mono" (bit 20 clear). */
	fill_surface(dst, 0xdeadbeef);
	init_op(&op, dst);
	op.src = src8;
	op.have_src = 1;
	op.w = 8;
	op.h = 1;
	op.controlmain = 2 << 16;
	fail_submit(run_op(&op));
	invalidate_surface(dst);
	measure("copy-srcdepth/mono: src8 0x10..0x17 -> %08x %08x %08x %08x",
		get_pixel(dst, 0, 0), get_pixel(dst, 1, 0),
		get_pixel(dst, 2, 0), get_pixel(dst, 3, 0));

	host1x_pixelbuffer_free(src8);
	host1x_pixelbuffer_free(dst);
}

/*
 * Tiled placement: copy a linear pattern into a tiled destination and compare
 * the destination words with what the pipeline's tile formula predicts. Prints
 * the first words with the pixel each one should hold, so a wrong tile stride
 * or element order is visible in the readback itself.
 */
static void test_tilemap(void)
{
	struct host1x_pixelbuffer *src = create_surface(32, 16,
						PIX_BUF_FMT_RGBA8888,
						PIX_BUF_LAYOUT_LINEAR);
	struct host1x_pixelbuffer *dst = create_surface(32, 16,
						PIX_BUF_FMT_RGBA8888,
						PIX_BUF_LAYOUT_TILED_16x16);
	struct op op;
	uint32_t *raw;
	unsigned i, x, y;

	pattern_surface(src);
	fill_surface(dst, 0xdeadbeef);

	init_op(&op, dst);
	op.src = src;
	op.have_src = 1;
	op.w = 32;
	op.h = 16;
	op.controlmain = 2 << 16 | CONTROLMAIN_SRC_DEPTH_SAME;
	op.tilemode = TILEMODE_DST_TILED;
	fail_submit(run_op(&op));
	invalidate_surface(dst);

	raw = (uint32_t *) map(dst);
	measure("tilemap/geometry: pitch=%u bo_offset=%lu", dst->pitch,
		dst->bo->offset);

	for (i = 0; i < 24; i++) {
		unsigned long want = (unsigned long) i * 4;
		unsigned fx = 0xffff, fy = 0xffff;

		for (y = 0; y < 16; y++)
			for (x = 0; x < 32; x++)
				if (bo_offset(dst, x, y) - dst->bo->offset == want) {
					fx = x;
					fy = y;
				}

		if (fx == 0xffff)
			measure("tilemap/word%u: %08x (no pixel maps here)", i,
				raw[i]);
		else
			measure("tilemap/word%u: %08x formula says %u,%u = %08x%s",
				i, raw[i], fx, fy, pattern(fx, fy),
				raw[i] == pattern(fx, fy) ? "" : "  <- mismatch");
	}

	host1x_pixelbuffer_free(src);
	host1x_pixelbuffer_free(dst);
}

static void test_tile(void)
{
	struct host1x_pixelbuffer *linear = create_surface(32, 16,
						PIX_BUF_FMT_RGBA8888,
						PIX_BUF_LAYOUT_LINEAR);
	struct host1x_pixelbuffer *tiled = create_surface(32, 16,
						PIX_BUF_FMT_RGBA8888,
						PIX_BUF_LAYOUT_TILED_16x16);
	struct op op;
	unsigned x, y;
	int ok;

	/* Fill into a tiled destination with bit 20 (the driver's setting). */
	fill_surface(tiled, 0xdeadbeef);
	init_op(&op, tiled);
	op.write_color = 1;
	op.fill = 1;
	op.color = 0x11223344;
	op.w = 32;
	op.h = 16;
	op.tilemode = TILEMODE_DST_TILED;
	fail_submit(run_op(&op));
	invalidate_surface(tiled);
	ok = 1;
	for (y = 0; y < 16; y++)
		for (x = 0; x < 32; x++)
			if (get_pixel(tiled, x, y) != 0x11223344)
				ok = 0;
	check(ok, "tile/fill-dst: tilemode=0x%08x pitch=%u -> %08x", op.tilemode,
	      tiled->pitch, get_pixel(tiled, 0, 0));

	/* A sub-rectangle proves the tiled address mapping, not just coverage. */
	fill_surface(tiled, 0xdeadbeef);
	init_op(&op, tiled);
	op.write_color = 1;
	op.color = 0x55667788;
	op.w = 6;
	op.h = 5;
	op.dx = 11;
	op.dy = 9;
	op.controlmain = 2 << 16 | CONTROLMAIN_SRCSLD | CONTROLMAIN_TURBOFILL;
	op.tilemode = TILEMODE_DST_TILED;
	fail_submit(run_op(&op));
	check_surface("tile/fill-dst-rect", tiled, 11, 9, 6, 5, 0x55667788, 0xdeadbeef);

	/* Bit 0 alone: does the fill tile the destination? */
	fill_surface(linear, 0xdeadbeef);
	init_op(&op, linear);
	op.write_color = 1;
	op.fill = 1;
	op.color = 0x11223344;
	op.w = 32;
	op.h = 16;
	op.tilemode = TILEMODE_SRC_TILED;
	fail_submit(run_op(&op));
	invalidate_surface(linear);
	ok = 1;
	for (y = 0; y < 16; y++)
		for (x = 0; x < 32; x++)
			if (get_pixel(linear, x, y) != 0x11223344)
				ok = 0;
	/* If bit 0 tiled the destination, most pixels would keep 0xdeadbeef. */
	check(ok, "tile/fill-bit0: tilemode=0x%08x -> %08x (bit 0 does not tile the destination)",
	      op.tilemode, get_pixel(linear, 0, 0));

	/* All four linear/tiled combinations of a copy. */
	{
		static const struct {
			const char *name;
			enum layout_format src_layout, dst_layout;
		} combos[] = {
			{ "lin-lin", PIX_BUF_LAYOUT_LINEAR, PIX_BUF_LAYOUT_LINEAR },
			{ "tiled-lin", PIX_BUF_LAYOUT_TILED_16x16, PIX_BUF_LAYOUT_LINEAR },
			{ "lin-tiled", PIX_BUF_LAYOUT_LINEAR, PIX_BUF_LAYOUT_TILED_16x16 },
			{ "tiled-tiled", PIX_BUF_LAYOUT_TILED_16x16, PIX_BUF_LAYOUT_TILED_16x16 },
		};
		unsigned i;

		for (i = 0; i < ARRAY_SIZE(combos); i++) {
			struct host1x_pixelbuffer *s = create_surface(32, 16,
							PIX_BUF_FMT_RGBA8888,
							combos[i].src_layout);
			struct host1x_pixelbuffer *d = create_surface(32, 16,
							PIX_BUF_FMT_RGBA8888,
							combos[i].dst_layout);

			pattern_surface(s);
			fill_surface(d, 0xdeadbeef);

			init_op(&op, d);
			op.src = s;
			op.have_src = 1;
			op.w = 32;
			op.h = 16;
			op.controlmain = 2 << 16 | CONTROLMAIN_SRC_DEPTH_SAME;
			op.tilemode = (combos[i].src_layout == PIX_BUF_LAYOUT_TILED_16x16 ? TILEMODE_SRC_TILED : 0) |
				      (combos[i].dst_layout == PIX_BUF_LAYOUT_TILED_16x16 ? TILEMODE_DST_TILED : 0);
			fail_submit(run_op(&op));
			invalidate_surface(d);
			ok = 1;
			for (y = 0; y < 16; y++)
				for (x = 0; x < 32; x++)
					if (get_pixel(d, x, y) != pattern(x, y))
						ok = 0;
			check(ok, "tile/copy-%s: tilemode=0x%08x -> %08x (want %08x)",
			      combos[i].name, op.tilemode, get_pixel(d, 0, 0),
			      pattern(0, 0));

			host1x_pixelbuffer_free(s);
			host1x_pixelbuffer_free(d);
		}
	}

	host1x_pixelbuffer_free(linear);
	host1x_pixelbuffer_free(tiled);
}

/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* Tests: class 0x52                                                  */
/* ------------------------------------------------------------------ */

static void test_sb_copy(void)
{
	struct host1x_pixelbuffer *src = ramp_surface(32, 16);
	struct host1x_pixelbuffer *dst = create_surface(32, 16,
						PIX_BUF_FMT_RGBA8888,
						PIX_BUF_LAYOUT_LINEAR);
	struct sb_op sb;
	unsigned x, y, bad = 0, bx = 0, by = 0;
	uint32_t bv = 0, bw = 0;

	fill_surface(dst, 0xdeadbeef);
	init_sb(&sb, src, dst);
	/* Inclusive extents: a full-surface copy is width-1 by height-1. */
	sb.sw = 31;
	sb.sh = 15;
	sb.dw = 31;
	sb.dh = 15;
	if (!expect_ok(run_sb(&sb)))
		goto out;

	/*
	 * The 0x52 surface blit takes inclusive sizes (the driver subtracts one
	 * from each dimension), so report where the engine actually wrote instead
	 * of assuming: every pixel it did write must match the source.
	 */
	invalidate_surface(dst);
	for (y = 0; y < 16; y++) {
		for (x = 0; x < 32; x++) {
			uint32_t got = get_pixel(dst, x, y);

			if (got == 0xdeadbeef)
				continue;

			if (got != get_pixel(src, x, y))
				bad++;
		}
	}

	check(bad == 0, "sb-copy/1to1: identity CSC, hftype 7, sizes 32x16 -> %u pixels differ from the source",
	      bad);

	/*
	 * 0x037/0x038: the width field is an exclusive count, the height field is
	 * inclusive. srcsize=dstsize=31x15 therefore covers columns 0..30 (31 of
	 * them) and rows 0..15 (16 of them), leaving column 31 untouched.
	 */
	check(get_pixel(dst, 0, 0) == get_pixel(src, 0, 0) &&
	      get_pixel(dst, 30, 15) == get_pixel(src, 30, 15) &&
	      get_pixel(dst, 31, 0) == 0xdeadbeef,
	      "sb-copy/1to1-corners: (0,0)=%08x want %08x, (30,15)=%08x want %08x, (31,0)=%08x (untouched)",
	      get_pixel(dst, 0, 0), get_pixel(src, 0, 0),
	      get_pixel(dst, 30, 15), get_pixel(src, 30, 15),
	      get_pixel(dst, 31, 0));

	measure("sb-copy/1to1-extent: row15 %08x %08x, col31 rows 14/15 %08x %08x",
		get_pixel(dst, 0, 15), get_pixel(dst, 31, 15),
		get_pixel(dst, 31, 14), get_pixel(dst, 0, 14));
	(void) bx;
	(void) by;
	(void) bv;
	(void) bw;

out:
	host1x_pixelbuffer_free(src);
	host1x_pixelbuffer_free(dst);
}

/*
 * Horizontal sampling: a 1-D ramp source lets the readback name the source
 * pixel that produced each output pixel, so the scale increment, its fixed
 * point and the initial offset can all be read off directly.
 */
static void sb_scale_case(const char *name, unsigned sw, unsigned dw,
			  uint32_t hdda, uint32_t hddainils)
{
	struct host1x_pixelbuffer *src = ramp_surface(32, 16);
	struct host1x_pixelbuffer *dst = create_surface(32, 16,
						PIX_BUF_FMT_RGBA8888,
						PIX_BUF_LAYOUT_LINEAR);
	struct sb_op sb;
	char line[256];
	unsigned x, n = 0;

	fill_surface(dst, 0xdeadbeef);
	init_sb(&sb, src, dst);
	sb.sw = sw;
	sb.sh = 16;
	sb.dw = dw;
	sb.dh = 16;
	sb.hdda = hdda;
	sb.hddainils = hddainils;

	if (!expect_ok(run_sb(&sb))) {
		host1x_pixelbuffer_free(src);
		host1x_pixelbuffer_free(dst);
		return;
	}

	invalidate_surface(dst);
	line[0] = 0;

	for (x = 0; x < dw && x < 40; x++) {
		int sx = ramp_source_x(get_pixel(dst, x, 0));

		n += snprintf(line + n, sizeof(line) - n, " %d", sx);
	}

	measure("sb-scale/%s: sw=%u dw=%u hdda=0x%05x ini=0x%02x source-x per output x:%s",
		name, sw, dw, hdda, hddainils, line);

	/* Row mapping, if the vertical path stayed at 1:1. */
	measure("sb-scale/%s: rows 0/1/2 first pixel %08x %08x %08x",
		name, get_pixel(dst, 0, 0), get_pixel(dst, 0, 1),
		get_pixel(dst, 0, 2));

	host1x_pixelbuffer_free(src);
	host1x_pixelbuffer_free(dst);
}

static void test_sb_scale(void)
{
	/* 2x magnification: eight source pixels over sixteen outputs. */
	sb_scale_case("mag2", 8, 16, 0x0800, 0x00);
	/* 2x minification: sixteen source pixels over eight outputs. */
	sb_scale_case("min2", 16, 8, 0x2000, 0x00);
	/* 1.5x magnification: 0.6667 * 4096 = 0x0AAB. */
	sb_scale_case("mag1.5", 8, 12, 0x0aab, 0x00);
	/* 1.5x minification: 1.5 * 4096 = 0x1800. */
	sb_scale_case("min1.5", 12, 8, 0x1800, 0x00);
	/* Non-integer: inv scale 1.3 = 0x14CD. */
	sb_scale_case("mag1.3", 8, 10, 0x14cd, 0x00);
	/* Identity, as the fixed-point control. */
	sb_scale_case("id", 16, 16, 0x1000, 0x00);
}

static void test_sb_init(void)
{
	sb_scale_case("ini-0.25", 16, 16, 0x1000, 0x40);
	sb_scale_case("ini-0.50", 16, 16, 0x1000, 0x80);
	sb_scale_case("ini-0.75", 16, 16, 0x1000, 0xc0);
	sb_scale_case("ini-0.25-mag2", 8, 16, 0x0800, 0x40);
}

static void test_sb_filter(void)
{
	static const unsigned hf[] = { 0, 1, 2, 3, 4, 5, 6, 7 };
	unsigned i;

	for (i = 0; i < ARRAY_SIZE(hf); i++) {
		struct host1x_pixelbuffer *src = ramp_surface(32, 16);
		struct host1x_pixelbuffer *dst = create_surface(32, 16,
							PIX_BUF_FMT_RGBA8888,
							PIX_BUF_LAYOUT_LINEAR);
		struct sb_op sb;
		char obs[4 * 8 + 1];
		unsigned x, n = 0;

		fill_surface(dst, 0xdeadbeef);
		init_sb(&sb, src, dst);
		/* 2x magnification so neighbours are actually blended. */
		sb.sw = 8;
		sb.sh = 16;
		sb.dw = 16;
		sb.dh = 16;
		sb.hdda = 0x0800;
		sb.controlsb = hf[i] << 20;

		if (!expect_ok(run_sb(&sb))) {
			host1x_pixelbuffer_free(src);
			host1x_pixelbuffer_free(dst);
			return;
		}

		invalidate_surface(dst);
		obs[0] = 0;

		for (x = 0; x < 8; x++)
			n += snprintf(obs + n, sizeof(obs) - n, " %02x",
				      get_pixel(dst, x, 0) & 0xff);

		measure("sb-filter/hftype%u: controlsb=0x%08x red per output x:%s",
			hf[i], sb.controlsb, obs);

		host1x_pixelbuffer_free(src);
		host1x_pixelbuffer_free(dst);
	}
}

static struct host1x_pixelbuffer *csc_surface(void)
{
	struct host1x_pixelbuffer *pixbuf = create_surface(32, 16,
						  PIX_BUF_FMT_RGBA8888,
						  PIX_BUF_LAYOUT_LINEAR);
	unsigned x, y;

	for (y = 0; y < 16; y++)
		for (x = 0; x < 32; x++)
			set_pixel(pixbuf, x, y, 0xaa000000 |
				  (x * 16 + 2) << 0 |
				  (y * 16 + 3) << 8);

	flush_surface(pixbuf);

	return pixbuf;
}

static void sb_csc_case(const char *name, uint32_t cvr, uint32_t cub,
			uint32_t cur, uint32_t cug, uint32_t cvb, uint32_t cvg,
			uint32_t cyx)
{
	struct host1x_pixelbuffer *src = csc_surface();
	struct host1x_pixelbuffer *dst = create_surface(32, 16,
						PIX_BUF_FMT_RGBA8888,
						PIX_BUF_LAYOUT_LINEAR);
	struct sb_op sb;

	fill_surface(dst, 0xdeadbeef);
	init_sb(&sb, src, dst);
	/* Inclusive extents: a full-surface copy is width-1 by height-1. */
	sb.sw = 31;
	sb.sh = 15;
	sb.dw = 31;
	sb.dh = 15;
	sb.cvr = cvr;
	sb.cub = cub;
	sb.cur = cur;
	sb.cug = cug;
	sb.cvb = cvb;
	sb.cvg = cvg;
	sb.cyx = cyx;

	if (!expect_ok(run_sb(&sb))) {
		host1x_pixelbuffer_free(src);
		host1x_pixelbuffer_free(dst);
		return;
	}

	invalidate_surface(dst);
	measure("sb-csc/%s: csc=0x%08x 0x%08x 0x%08x -> (0,0)=%08x (0,1)=%08x (1,0)=%08x src (0,0)=%08x",
		name, sb.cvr << 12 | sb.cub,
		sb.cyx << 24 | sb.cur << 12 | sb.cug, sb.cvb << 16 | sb.cvg,
		get_pixel(dst, 0, 0), get_pixel(dst, 0, 1), get_pixel(dst, 1, 0),
		get_pixel(src, 0, 0));

	host1x_pixelbuffer_free(src);
	host1x_pixelbuffer_free(dst);
}

static void test_sb_csc(void)
{
	/* Identity: cvr = cub = cyx = 1.0 (2.7 / 1.7), rest zero. */
	sb_csc_case("identity", 0x180, 0x180, 0, 0, 0, 0, 0x180);
	/* One coefficient at a time. */
	sb_csc_case("cvr", 0x180, 0, 0, 0, 0, 0, 0);
	sb_csc_case("cub", 0, 0x180, 0, 0, 0, 0, 0);
	sb_csc_case("cur", 0, 0, 0x180, 0, 0, 0, 0);
	sb_csc_case("cug", 0, 0, 0, 0x180, 0, 0, 0);
	sb_csc_case("cvb", 0, 0, 0, 0, 0x180, 0, 0);
	sb_csc_case("cvg", 0, 0, 0, 0, 0, 0x180, 0);
	sb_csc_case("cyx", 0, 0, 0, 0, 0, 0, 0x180);
	/* Negative coefficient, to establish the sign bit and clamping. */
	sb_csc_case("cvr-neg", 0x380, 0, 0, 0, 0, 0, 0);
	/* Half, to see the 2.7 fraction. */
	sb_csc_case("cvr-half", 0x100, 0, 0, 0, 0, 0, 0);
}

static void sb_format_case(unsigned src_fmt, unsigned dst_fmt)
{
	struct host1x_pixelbuffer *src = ramp_surface(32, 16);
	struct host1x_pixelbuffer *dst = create_surface(32, 16,
						PIX_BUF_FMT_RGBA8888,
						PIX_BUF_LAYOUT_LINEAR);
	struct sb_op sb;

	fill_surface(dst, 0xdeadbeef);
	init_sb(&sb, src, dst);
	sb.sw = 16;
	sb.sh = 16;
	sb.dw = 16;
	sb.dh = 16;
	sb.sbformat = dst_fmt << 8 | src_fmt;

	if (!expect_ok(run_sb(&sb))) {
		host1x_pixelbuffer_free(src);
		host1x_pixelbuffer_free(dst);
		return;
	}

	invalidate_surface(dst);
	measure("sb-format/src%u-dst%u: 0x%04x -> %08x %08x %08x %08x",
		src_fmt, dst_fmt, sb.sbformat, get_pixel(dst, 0, 0),
		get_pixel(dst, 1, 0), get_pixel(dst, 0, 1), get_pixel(dst, 1, 1));

	host1x_pixelbuffer_free(src);
	host1x_pixelbuffer_free(dst);
}

static void test_sb_format(void)
{
	unsigned fmt;

	/* Source format field, destination fixed at 15 (RGBA8888). */
	for (fmt = 0; fmt < 18; fmt++)
		sb_format_case(fmt, 15);

	/* Destination format field, source fixed at 15. */
	for (fmt = 0; fmt < 18; fmt++)
		sb_format_case(15, fmt);
}

static void
sb_tiled_one(const char *name, enum layout_format sl, enum layout_format dl,
	     unsigned sx, unsigned sy, unsigned dx, unsigned dy,
	     unsigned w, unsigned h, int expect_exact)
{
	struct host1x_pixelbuffer *src = create_surface(32, 16,
						PIX_BUF_FMT_RGBA8888, sl);
	struct host1x_pixelbuffer *dst = create_surface(32, 16,
						PIX_BUF_FMT_RGBA8888, dl);
	struct sb_op sb;
	unsigned x, y, bad = 0;

	pattern_surface(src);
	fill_surface(dst, 0xdeadbeef);
	init_sb(&sb, src, dst);
	sb.sx = sx;
	sb.sy = sy;
	sb.dx = dx;
	sb.dy = dy;
	sb.sw = w;
	sb.sh = h;
	sb.dw = w;
	sb.dh = h;
	sb.tilemode = (sl == PIX_BUF_LAYOUT_TILED_16x16 ? TILEMODE_SRC_TILED : 0) |
		       (dl == PIX_BUF_LAYOUT_TILED_16x16 ? TILEMODE_DST_TILED : 0);

	if (!expect_ok(run_sb(&sb))) {
		host1x_pixelbuffer_free(src);
		host1x_pixelbuffer_free(dst);
		return;
	}

	invalidate_surface(dst);
	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++)
			if (get_pixel(dst, dx + x, dy + y) != pattern(sx + x, sy + y))
				bad++;

	if (expect_exact)
		check(bad == 0,
		      "sb-tiled/%s: %ux%u src@%u,%u dst@%u,%u tilemode=0x%08x -> %u bad, (dst)=%08x want %08x",
		      name, w, h, sx, sy, dx, dy, sb.tilemode, bad,
		      get_pixel(dst, dx, dy), pattern(sx, sy));
	else
		measure("sb-tiled/%s: %ux%u src@%u,%u dst@%u,%u tilemode=0x%08x -> %u bad, (dst)=%08x want %08x",
			name, w, h, sx, sy, dx, dy, sb.tilemode, bad,
			get_pixel(dst, dx, dy), pattern(sx, sy));

	host1x_pixelbuffer_free(src);
	host1x_pixelbuffer_free(dst);
}

static void test_sb_tiled(void)
{
	/* Linear reference. */
	sb_tiled_one("lin-lin", PIX_BUF_LAYOUT_LINEAR, PIX_BUF_LAYOUT_LINEAR,
		     5, 3, 7, 2, 8, 4, 1);

	/* Tiled from the surface origin: isolates layout from origin handling. */
	sb_tiled_one("tiled-lin-origin0", PIX_BUF_LAYOUT_TILED_16x16,
		     PIX_BUF_LAYOUT_LINEAR, 0, 0, 0, 0, 16, 8, 1);
	sb_tiled_one("lin-tiled-origin0", PIX_BUF_LAYOUT_LINEAR,
		     PIX_BUF_LAYOUT_TILED_16x16, 0, 0, 0, 0, 16, 8, 1);
	sb_tiled_one("tiled-tiled-origin0", PIX_BUF_LAYOUT_TILED_16x16,
		     PIX_BUF_LAYOUT_TILED_16x16, 0, 0, 0, 0, 16, 8, 1);

	/* Non-zero origins in a tiled surface: recorded, not asserted. */
	sb_tiled_one("tiled-lin-sub", PIX_BUF_LAYOUT_TILED_16x16,
		     PIX_BUF_LAYOUT_LINEAR, 5, 3, 7, 2, 8, 4, 0);
	sb_tiled_one("lin-tiled-sub", PIX_BUF_LAYOUT_LINEAR,
		     PIX_BUF_LAYOUT_TILED_16x16, 5, 3, 7, 2, 8, 4, 0);
	sb_tiled_one("tiled-tiled-sub", PIX_BUF_LAYOUT_TILED_16x16,
		     PIX_BUF_LAYOUT_TILED_16x16, 5, 3, 7, 2, 8, 4, 0);
}

struct test {
	const char *name;
	void (*run)(void);
};

/*
 * Runs before anything else: a small fill through the same submit path. If the
 * 2D engine or its syncpoint is wedged, every later job would queue up behind
 * it, so the tool refuses to run instead of piling jobs onto a stuck channel.
 */
static int health_check(void)
{
	struct host1x_pixelbuffer *dst = create_surface(8, 4,
						PIX_BUF_FMT_RGBA8888,
						PIX_BUF_LAYOUT_LINEAR);
	struct op op;
	int ok;

	fill_surface(dst, 0xdeadbeef);
	init_op(&op, dst);
	op.write_color = 1;
	op.fill = 1;
	op.color = 0x11223344;
	op.w = 8;
	op.h = 4;

	ok = run_op(&op) == 0;

	if (ok) {
		invalidate_surface(dst);
		ok = get_pixel(dst, 0, 0) == 0x11223344 &&
		     get_pixel(dst, 7, 3) == 0x11223344;
	}

	host1x_pixelbuffer_free(dst);

	return ok;
}

/* Which (x, y) of the destination did the engine actually write? */
static void sb_extent_case(const char *name, unsigned sw, unsigned sh,
			   unsigned dw, unsigned dh)
{
	struct host1x_pixelbuffer *src = ramp_surface(32, 16);
	struct host1x_pixelbuffer *dst = create_surface(32, 16,
						PIX_BUF_FMT_RGBA8888,
						PIX_BUF_LAYOUT_LINEAR);
	struct sb_op sb;
	unsigned x, y, maxx = 0, maxy = 0, count = 0;
	char rows[160];
	unsigned n = 0;

	fill_surface(dst, 0xdeadbeef);
	init_sb(&sb, src, dst);
	sb.sw = sw;
	sb.sh = sh;
	sb.dw = dw;
	sb.dh = dh;

	if (!expect_ok(run_sb(&sb))) {
		host1x_pixelbuffer_free(src);
		host1x_pixelbuffer_free(dst);
		return;
	}

	invalidate_surface(dst);
	for (y = 0; y < 16; y++) {
		unsigned row = 0;

		for (x = 0; x < 32; x++) {
			if (get_pixel(dst, x, y) != 0xdeadbeef) {
				if (x > maxx)
					maxx = x;
				if (y > maxy)
					maxy = y;
				count++;
				row++;
			}
		}

		n += snprintf(rows + n, sizeof(rows) - n, " %u", row);
	}

	measure("sb-extent/%s: srcsize=%ux%u dstsize=%ux%u -> %u px, x<=%u y<=%u, per row:%s",
		name, sw, sh, dw, dh, count, maxx, maxy, rows);

	host1x_pixelbuffer_free(src);
	host1x_pixelbuffer_free(dst);
}

static void test_sb_extent(void)
{
	sb_extent_case("32x16", 32, 16, 32, 16);
	sb_extent_case("31x15", 31, 15, 31, 15);
	sb_extent_case("16x8-src20x10", 20, 10, 16, 8);
	sb_extent_case("10x6-src20x10", 20, 10, 10, 6);
}

static const struct test tests[] = {
	{ "control", test_control },
	{ "control-rect", test_control_rect },
	{ "raw", test_raw },
	{ "geom", test_geom },
	{ "fill-basic", test_fill_basic },
	{ "fill-bpp", test_fill_bpp },
	{ "fill-controlmain", test_fill_controlmain },
	{ "ropfade", test_ropfade },
	{ "copy-basic", test_copy_basic },
	{ "copy-overlap", test_copy_overlap },
	{ "copy-flip", test_copy_flip },
	{ "copy-srcdepth", test_copy_srcdepth },
	{ "tilemap", test_tilemap },
	{ "tile", test_tile },
	{ "sb-copy", test_sb_copy },
	{ "sb-scale", test_sb_scale },
	{ "sb-init", test_sb_init },
	{ "sb-filter", test_sb_filter },
	{ "sb-csc", test_sb_csc },
	{ "sb-tiled", test_sb_tiled },
	{ "sb-format", test_sb_format },
	{ "sb-extent", test_sb_extent },
};

static void usage(const char *argv0)
{
	unsigned i;

	fprintf(stderr, "usage: %s [test ...]\n\ntests:\n", argv0);
	for (i = 0; i < ARRAY_SIZE(tests); i++)
		fprintf(stderr, "  %s\n", tests[i].name);
}

int main(int argc, char *argv[])
{
	setvbuf(stdout, NULL, _IOLBF, 0);

	struct host1x_options options = { 0 };
	unsigned i, j;
	int err;

	host1x = host1x_open(&options);
	if (!host1x) {
		fprintf(stderr, "host1x_open() failed: %s\n", strerror(errno));
		return 2;
	}

	gr2d = host1x_get_gr2d(host1x);
	if (!gr2d) {
		fprintf(stderr, "host1x_get_gr2d() failed\n");
		host1x_close(host1x);
		return 2;
	}

	current_test = "health";
	if (!getenv("GR2D_PROBE_SKIP_HEALTH") && !health_check()) {
		printf("FAIL health/engine: fill did not complete; the 2D channel is wedged, not running any test\n");
		printf("summary: 1 checks, 1 failed\n");
		host1x_close(host1x);
		return 3;
	}

	if (argc < 2) {
		for (i = 0; i < ARRAY_SIZE(tests); i++) {
			current_test = tests[i].name;
			tests[i].run();
		}
	} else {
		for (i = 1; i < (unsigned) argc; i++) {
			int found = 0;

			for (j = 0; j < ARRAY_SIZE(tests); j++) {
				if (strcmp(argv[i], tests[j].name)) 
					continue;

				current_test = tests[j].name;
				tests[j].run();
				found = 1;
			}

			if (!found) {
				usage(argv[0]);
				host1x_close(host1x);
				return 2;
			}
		}
	}

	err = failures ? 1 : 0;
	printf("summary: %u checks, %u failed\n", checks, failures);
	fflush(stdout);

	host1x_close(host1x);

	return err;
}
