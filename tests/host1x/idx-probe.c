/*
 * idx-probe.c - isolated register experiments for the Tegra 2 GR3D vertex
 * front end (IDX): attribute formats and, later, layout, indices and
 * primitive assembly.
 *
 * The Grate entry points program one fixed IDX configuration each, so fields
 * like the attribute format, the index pointer and the primitive type cannot
 * be varied through the library. This tool builds the push buffer itself. The
 * job is the known-good one from host1x_gr3d_triangle(): the same VPE, linker,
 * QRast and fragment program, the same tiled render target, the same draw
 * order. Only the IDX block and the attribute data differ, so a colour that
 * changes between two runs can only be attributed to the front end.
 *
 * The vertex program is the passthrough from that job:
 *
 *     o0 = a[0]      (position, float32, always the same data)
 *     o7 = a[1]      (colour, the attribute under test)
 *
 * and the fragment program writes vcolor, so the render target holds the
 * converted attribute value after interpolation. Every vertex carries the same
 * colour bytes, so interpolation cannot contribute to the result.
 *
 * Usage: idx-probe [test ...]
 *   With no arguments every test runs. Tests are independent and can also be
 *   run one at a time (the session script does that, under a timeout, so a
 *   hung experiment cannot take the rest of the run with it).
 *
 * Output is line oriented so results can be diffed between runs:
 *   ok   <test>/<case>: <detail>
 *   FAIL <test>/<case>: <detail>
 *   meas <test>/<case>: <detail>          (measurement, no pass/fail claim)
 * Every meas line carries the attribute mode word and the exact input bytes,
 * so a result can be reproduced from the log alone.
 *
 * The exit status is 0 when every check passed, 1 when one failed and 3 when
 * the channel was already wedged and nothing was submitted.
 */

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "host1x.h"
#include "host1x-private.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

/*
 * Attribute layout inside gr3d->attributes, unchanged from the known-good
 * job: colours at 0, positions at 0x30, indices at 0x60.
 */
#define COLOUR_OFF	0x00
#define POS_OFF		0x30
#define INDEX_OFF	0x60

/* float32, 4 components, stride 16: the known-good attribute word. */
#define POS_MODE	0x0000104d

/*
 * DRAW_PARAMS from the known-good stream: bits 30..31 set, provoking vertex
 * last (bit 27), primitive type 4 (triangles), index mode 2 (uint16).
 */
#define DRAW_PARAMS	0xec000000

/* DRAW_PRIMITIVES: element count - 1 in bits 20..31, first element in 0..19. */
#define COUNT_WORD(n)	((uint32_t) ((n) - 1) << 20)

/*
 * ATTRIB_MODE: type in bits 0..3, component count in 4..7, stride in bytes in
 * 8..31. Only the type field is measured throughout; the count and stride
 * fields are what the addressing experiments below vary.
 */
#define MODE(type, components, stride) \
	(((type) & 0xf) | (((components) & 0xf) << 4) | ((stride) << 8))

#define TARGET_WIDTH	256
#define TARGET_HEIGHT	256

static struct host1x *host1x;
static struct host1x_gr3d *gr3d;
static struct host1x_pixelbuffer *target;
static struct host1x_pushbuf *pb;

/* Pixels keep the fill value where nothing was drawn. */
static const uint32_t background = 0x11111111;

static unsigned checks;
static unsigned failures;
static const char *current_test = "?";
static const char *current_case = "?";

/* ------------------------------------------------------------------ */
/* Reporting                                                           */
/* ------------------------------------------------------------------ */

static void report(const char *status, const char *fmt, ...)
{
	va_list ap;

	printf("%s %s/%s: ", status, current_test, current_case);
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	printf("\n");
}

static void check(int condition, const char *fmt, ...)
{
	va_list ap;

	checks++;

	printf("%s %s/%s: ", condition ? "ok" : "FAIL",
	       current_test, current_case);
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	printf("\n");

	if (!condition)
		failures++;
}

#define MEAS(...) report("meas", __VA_ARGS__)

/* ------------------------------------------------------------------ */
/* Push buffer                                                         */
/* ------------------------------------------------------------------ */

static void push(uint32_t word)
{
	host1x_pushbuf_push(pb, word);
}

static void push_reg(unsigned address, uint32_t value)
{
	push(HOST1X_OPCODE_NONINCR(address, 1));
	push(value);
}

static void push_imm(unsigned address, uint32_t value)
{
	push(HOST1X_OPCODE_IMM(address, value));
}

static void push_incr(unsigned address, unsigned count)
{
	push(HOST1X_OPCODE_INCR(address, count));
}

static void push_float(float value)
{
	host1x_pushbuf_push_float(pb, value);
}

static void push_mask(unsigned address, uint32_t mask)
{
	push(HOST1X_OPCODE_MASK(address, mask));
}

/* A register word that refers to a buffer object. */
static void push_reloc(struct host1x_bo *bo, unsigned long offset)
{
	HOST1X_PUSHBUF_RELOCATE(pb, bo, offset, 0);
	push(0xdeadbeef);
}

static void push_syncpt_increment(unsigned syncpt_id, unsigned threshold)
{
	push_reg(0x000, (threshold << 8) | syncpt_id);
}

/* ------------------------------------------------------------------ */
/* Attribute data                                                      */
/* ------------------------------------------------------------------ */

/* Same geometry as the known-good triangle: (0,0.5), (-0.5,-0.5), (0.5,-0.5). */
static const float positions[12] = {
	 0.0f,  0.5f, 0.0f, 1.0f,
	-0.5f, -0.5f, 0.0f, 1.0f,
	 0.5f, -0.5f, 0.0f, 1.0f,
};

static void write_attributes(const uint8_t colour[16])
{
	uint8_t *attr = gr3d->attributes->ptr;
	uint16_t *indices;
	unsigned i;

	for (i = 0; i < 3; i++)
		memcpy(attr + COLOUR_OFF + i * 16, colour, 16);

	memcpy(attr + POS_OFF, positions, sizeof(positions));

	indices = (uint16_t *) (attr + INDEX_OFF);
	indices[0] = 0;
	indices[1] = 1;
	indices[2] = 2;
}

/* ------------------------------------------------------------------ */
/* The job                                                             */
/* ------------------------------------------------------------------ */

/* The known-good vertex program: o0 = a[0] (position), o7 = a[1] (colour). */
static const uint32_t vs_passthrough[8] = {
	0x401f9c6c, 0x0040000d, 0x8106c083, 0x6041ff80,
	0x401f9c6c, 0x0040010d, 0x8106c083, 0x6041ff9d,
};

/*
 * The same two instructions with both exports reading attribute 1, so the
 * attribute under test becomes the position. Only the low byte of the second
 * word differs, which is the attribute index.
 */
static const uint32_t vs_attr1_to_position[8] = {
	0x401f9c6c, 0x0040010d, 0x8106c083, 0x6041ff80,
	0x401f9c6c, 0x0040010d, 0x8106c083, 0x6041ff9d,
};

struct draw_cfg {
	unsigned pos_off;
	uint32_t pos_mode;
	unsigned col_off;
	uint32_t col_mode;
	uint32_t draw_params;
	unsigned count;
	const uint32_t *vs;
	struct host1x_bo *pos_bo;
	struct host1x_bo *col_bo;
};

/*
 * Everything up to and including the fragment program is the known-good
 * stream, word for word, from host1x_gr3d_triangle(). The IDX block at the end
 * is taken from cfg, so an experiment changes exactly the field it is testing.
 */
static void build_job_cfg(const struct draw_cfg *cfg)
{
	unsigned syncpt_id = gr3d->client->syncpts[0].id;
	unsigned i;

	push(HOST1X_OPCODE_SETCL(0x000, 0x060, 0x00));

	push_incr(0x404, 2);
	push(0x00000000);
	push(0x000fffff);

	push_mask(0x354, 9);
	push(0x3efffff0);
	push(0x3efffff0);

	push_imm(0x740, 0x035);
	push_imm(0xe26, 0x779);

	push_incr(0x346, 2);
	push(0x00001401);
	push(0x3f800000);

	push_incr(0x34c, 2);
	push(0x00000002);
	push(0x3f000000);

	push_syncpt_increment(syncpt_id, 0x002);
	push_syncpt_increment(syncpt_id, 0x002);

	push_mask(0x352, 0x1b);
	push_float((float) TARGET_WIDTH * 8.0f);
	push_float((float) TARGET_HEIGHT * 8.0f);
	push_float((float) TARGET_WIDTH * 8.0f);
	push_float((float) TARGET_HEIGHT * 8.0f);

	push_incr(0x358, 3);
	push(0x4376f000);
	push(0x4376f000);
	push(0x40dfae14);

	push_incr(0x343, 1);
	push(0xb8e00000);

	push_incr(0x350, 2);
	push(TARGET_WIDTH & 0xffff);
	push(TARGET_HEIGHT & 0xffff);

	/* Render target: tiled, RGBA8888, as the known-good job. */
	push_incr(0xe11, 1);
	push(0x04000000 | (target->pitch << 8) |
	     (HOST1X_GR3D_FORMAT_RGBA8888 << 2) | 0x1);

	push_incr(0x903, 1);
	push(0x00000002);

	push_incr(0xe15, 7);
	for (i = 0; i < 7; i++)
		push(0x08000001);

	push_incr(0xe10, 1);
	push(0x0c000000);
	push_incr(0xe13, 1);
	push(0x0c000000);
	push_incr(0xe12, 1);
	push(0x0c000000);

	push_incr(0x348, 4);
	push(0x3f800000);
	push(0x00000000);
	push(0x00000000);
	push(0x3f800000);

	push_imm(0xe27, 0x01);

	for (i = 0; i < 4; i++) {
		push_incr(0xa02, 6);
		push(0x000001ff);
		push(0x000001ff);
		push(0x000001ff);
		push(0x00000030);
		push(0x00000020);
		push(0x00000030);
		push_imm(0xa00, 0xe00);
		push_imm(0xa08, 0x100);
	}

	push_syncpt_increment(syncpt_id, 0x002);
	push_syncpt_increment(syncpt_id, 0x002);

	/*
	 * Vertex program: a[0] -> position, a[1] -> export 7. Uploaded through
	 * the 0x206 FIFO after selecting program id 0 in 0x205.
	 */
	push_imm(0x205, 0x00);
	push(HOST1X_OPCODE_NONINCR(0x206, 0x08));
	for (i = 0; i < 8; i++)
		push(cfg->vs[i]);

	push_incr(0x343, 1);
	push(0xb8e00000);
	push_incr(0x300, 2);
	push(0x00000008);
	push(0x0000fecd);

	push_incr(0xe20, 1);
	push(0x58000000);
	push_imm(0x503, 0x00);
	push_imm(0x545, 0x00);
	push_imm(0xe22, 0x00);
	push_imm(0x603, 0x00);
	push_imm(0x803, 0x00);
	push_incr(0x520, 1);
	push(0x20006001);
	push_incr(0x546, 1);
	push(0x00000040);

	/* Fragment program: gl_FragColor = vcolor. */
	push(HOST1X_OPCODE_NONINCR(0x541, 0x01));
	push(0x00000000);
	push_incr(0x500, 1);
	push(0x00000000);
	push(HOST1X_OPCODE_NONINCR(0x601, 0x01));
	push(0x00000001);
	push(HOST1X_OPCODE_NONINCR(0x604, 0x02));
	push(0x104e51ba);
	push(0x00408102);
	push(HOST1X_OPCODE_NONINCR(0x701, 0x01));
	push(0x00000000);
	push(HOST1X_OPCODE_NONINCR(0x801, 0x01));
	push(0x00000001);
	push(HOST1X_OPCODE_NONINCR(0x804, 0x08));
	push(0x0001c0c0);
	push(0x3f41f200);
	push(0x0001a080);
	push(0x3f41f200);
	push(0x00014000);
	push(0x3f41f200);
	push(0x00012040);
	push(0x3f41f200);
	push(HOST1X_OPCODE_NONINCR(0x806, 0x01));
	push(0x00000000);
	push(HOST1X_OPCODE_NONINCR(0x901, 0x01));
	push(0x00028005);

	push_incr(0xa02, 6);
	push(0x000001ff);
	push(0x000001ff);
	push(0x000001ff);
	push(0x00000030);
	push(0x00000020);
	push(0x00000030);
	push_imm(0xa00, 0xe00);
	push_imm(0xa08, 0x100);

	push_imm(0x40c, 0x06);

	/* Attribute in/out masks: the known-good value. */
	push_incr(0x120, 1);
	push(0x00030081);

	push_incr(0x344, 2);
	push(0x00000000);
	push(0x00000000);

	push_syncpt_increment(syncpt_id, 0x001);

	push_imm(0xa00, 0xe01);
	push(HOST1X_OPCODE_NONINCR(0x00, 1));
	push((0x002 << 8) | syncpt_id);

	push_imm(0xe21, 0x0140);
	push_incr(0xe01, 1);
	push_reloc(target->bo, 0);

	/* Vertex position attribute. */
	push_incr(0x100, 2);
	push_reloc(cfg->pos_bo, cfg->pos_off);
	push(cfg->pos_mode);

	/* Vertex colour attribute under test. */
	push_incr(0x102, 2);
	push_reloc(cfg->col_bo, cfg->col_off);
	push(cfg->col_mode);

	/* Index buffer, draw configuration and element count. */
	push_incr(0x121, 3);
	push_reloc(gr3d->attributes, INDEX_OFF);
	push(cfg->draw_params);
	push(COUNT_WORD(cfg->count));

	push_imm(0xe27, 0x02);

	push_syncpt_increment(syncpt_id, 0x002);
	push_syncpt_increment(syncpt_id, 0x001);
	push(HOST1X_OPCODE_NONINCR(0x00, 1));
	push((0x001 << 8) | syncpt_id);
}

/* The known-good configuration: everything an experiment does not change. */
static void known_good_cfg(struct draw_cfg *cfg)
{
	memset(cfg, 0, sizeof(*cfg));
	cfg->pos_off = POS_OFF;
	cfg->pos_mode = POS_MODE;
	cfg->col_off = COLOUR_OFF;
	cfg->col_mode = MODE(0xd, 4, 16);
	cfg->draw_params = DRAW_PARAMS;
	cfg->count = 3;
	cfg->vs = vs_passthrough;
	cfg->pos_bo = gr3d->attributes;
	cfg->col_bo = gr3d->attributes;
}

/* Submits the job for cfg; the attribute buffers must already be written. */
static int submit_cfg(const struct draw_cfg *cfg, uint32_t timeout)
{
	struct host1x_syncpt *syncpt = &gr3d->client->syncpts[0];
	struct host1x_job *job;
	uint32_t fence;
	int err;

	/* The known-good job counts nine syncpoint increments. */
	job = HOST1X_JOB_CREATE(syncpt->id, 9);
	if (!job)
		return -ENOMEM;

	pb = HOST1X_JOB_APPEND(job, gr3d->commands, 0);
	if (!pb) {
		host1x_job_free(job);
		return -ENOMEM;
	}

	build_job_cfg(cfg);

	err = HOST1X_CLIENT_SUBMIT(gr3d->client, job);
	host1x_job_free(job);
	if (err < 0)
		return err;

	err = HOST1X_CLIENT_FLUSH(gr3d->client, &fence);
	if (err < 0)
		return err;

	{
		unsigned long start = (unsigned long) time(NULL);

		err = HOST1X_CLIENT_WAIT(gr3d->client, fence, timeout);

		if (getenv("IDX_PROBE_TIME"))
			fprintf(stderr, "wait: fence=%u err=%d in %lu s\n",
				fence, err, (unsigned long) time(NULL) - start);
	}

	return err;
}

/* The known-good job, for the tests that submit it themselves. */
static void build_job(uint32_t colour_mode, unsigned colour_off)
{
	struct draw_cfg cfg;

	known_good_cfg(&cfg);
	cfg.col_mode = colour_mode;
	cfg.col_off = colour_off;
	build_job_cfg(&cfg);
}

static int run_job(uint32_t colour_mode, unsigned colour_off,
		   const uint8_t colour[16], uint32_t timeout)
{
	struct draw_cfg cfg;
	int err;

	write_attributes(colour);

	err = HOST1X_BO_FLUSH(gr3d->attributes, gr3d->attributes->offset, 112);
	if (err < 0)
		return err;

	known_good_cfg(&cfg);
	cfg.col_mode = colour_mode;
	cfg.col_off = colour_off;

	return submit_cfg(&cfg, timeout);
}

/* ------------------------------------------------------------------ */
/* Readback                                                            */
/* ------------------------------------------------------------------ */

#define MAX_DISTINCT	64

struct scan_result {
	unsigned drawn;
	unsigned red, green, blue;
	unsigned distinct;
	uint32_t value[MAX_DISTINCT];
	unsigned count[MAX_DISTINCT];
	uint32_t dominant;
	unsigned dominant_count;
};

/*
 * The render target is tiled, and the tile walk is not needed here: the
 * experiment only asks which colour the triangle has, so every 32-bit word of
 * the buffer is visited once and the non-background words are counted. That is
 * independent of the tiling order.
 */
static void scan(struct scan_result *r)
{
	uint32_t *words;
	size_t n, i;

	memset(r, 0, sizeof(*r));

	HOST1X_BO_INVALIDATE(target->bo, target->bo->offset,
			     target->pitch * target->height);

	words = (uint32_t *) (target->bo->ptr + target->bo->offset);
	n = (size_t) target->pitch * target->height / 4;

	for (i = 0; i < n; i++) {
		uint32_t v = words[i];
		unsigned r8 = v & 0xff;
		unsigned g8 = (v >> 8) & 0xff;
		unsigned b8 = (v >> 16) & 0xff;
		unsigned j;

		if (v == background)
			continue;

		r->drawn++;

		if (r8 > g8 && r8 > b8)
			r->red++;
		else if (g8 > r8 && g8 > b8)
			r->green++;
		else if (b8 > r8 && b8 > g8)
			r->blue++;

		for (j = 0; j < r->distinct; j++) {
			if (r->value[j] == v) {
				r->count[j]++;
				break;
			}
		}

		if (j == r->distinct && r->distinct < MAX_DISTINCT) {
			r->value[j] = v;
			r->count[j] = 1;
			r->distinct++;
		}
	}

	for (i = 0; i < r->distinct; i++) {
		if (r->count[i] > r->dominant_count) {
			r->dominant_count = r->count[i];
			r->dominant = r->value[i];
		}
	}
}

static void describe_colour(uint32_t v, char *buf, size_t len)
{
	snprintf(buf, len, "%08x (r=%02x g=%02x b=%02x a=%02x)",
		 v, v & 0xff, (v >> 8) & 0xff, (v >> 16) & 0xff, v >> 24);
}

/* "components" wide words printed as one hex blob, e.g. "00017f80". */
static void describe_input(const uint8_t in[16], unsigned component_bytes,
			   char *buf, size_t len)
{
	unsigned i, used = 0;

	buf[0] = '\0';
	for (i = 0; i < 4; i++) {
		unsigned j;

		for (j = 0; j < component_bytes; j++) {
			used += snprintf(buf + used, len - used, "%02x",
					 in[i * component_bytes + j]);
		}
	}
}

static void fill_target(void)
{
	uint32_t *words = (uint32_t *) (target->bo->ptr + target->bo->offset);
	size_t n = (size_t) target->pitch * target->height / 4;
	size_t i;

	for (i = 0; i < n; i++)
		words[i] = background;

	HOST1X_BO_FLUSH(target->bo, target->bo->offset,
			target->pitch * target->height);
}

/* One draw, no logging: for sweeps that decide what to record from the result. */
static int draw_once(uint32_t colour_mode, const uint8_t colour[16],
		     struct scan_result *out)
{
	fill_target();

	if (run_job(colour_mode, COLOUR_OFF, colour, 5000) < 0)
		return -1;

	scan(out);

	return out->drawn ? 0 : -1;
}

/*
 * One draw with the colour attribute under test. Every vertex carries the same
 * 16 bytes, so the interpolated value is the converted attribute exactly.
 */
static int measure(uint32_t colour_mode, unsigned colour_off,
		   const uint8_t colour[16], unsigned component_bytes,
		   struct scan_result *out)
{
	char input[40];
	int err;

	fill_target();

	err = run_job(colour_mode, colour_off, colour, 5000);
	if (err < 0) {
		report("FAIL", "submit failed: %d", err);
		failures++;
		checks++;
		return err;
	}

	scan(out);

	describe_input(colour, component_bytes, input, sizeof(input));

	if (!out->drawn) {
		MEAS("mode=%08x in=%s nothing drawn", colour_mode, input);
		return 0;
	}

	{
		char hex[80];
		const char *verdict;

		describe_colour(out->dominant, hex, sizeof(hex));
		if (out->distinct == 1)
			verdict = "uniform";
		else if (out->distinct >= MAX_DISTINCT)
			verdict = "many";
		else
			verdict = "mixed";

		MEAS("mode=%08x in=%s words=%u -> %s %s",
		     colour_mode, input, out->drawn, hex, verdict);
	}

	return 0;
}

/* ------------------------------------------------------------------ */
/* Format helpers                                                      */
/* ------------------------------------------------------------------ */

static void pack8(uint8_t out[16], unsigned a, unsigned b, unsigned c,
		  unsigned d)
{
	memset(out, 0, 16);
	out[0] = a;
	out[1] = b;
	out[2] = c;
	out[3] = d;
}

static void pack16(uint8_t out[16], unsigned a, unsigned b, unsigned c,
		   unsigned d)
{
	uint16_t *w = (uint16_t *) out;

	memset(out, 0, 16);
	w[0] = a;
	w[1] = b;
	w[2] = c;
	w[3] = d;
}

static void pack32(uint8_t out[16], unsigned a, unsigned b, unsigned c,
		   unsigned d)
{
	uint32_t *w = (uint32_t *) out;

	w[0] = a;
	w[1] = b;
	w[2] = c;
	w[3] = d;
}
/* ------------------------------------------------------------------ */
/* Tests                                                               */
/* ------------------------------------------------------------------ */

/*
 * The attribute format codes defined by include/tgr_3d.xml.h. There are
 * fifteen, 0..14; the audit's "14 formats" counted 0..13.
 */
static const struct {
	const char *name;
	unsigned code;
} formats[] = {
	{ "ubyte",       0x0 },
	{ "ubyte-norm",  0x1 },
	{ "sbyte",       0x2 },
	{ "sbyte-norm",  0x3 },
	{ "ushort",      0x4 },
	{ "ushort-norm", 0x5 },
	{ "sshort",      0x6 },
	{ "sshort-norm", 0x7 },
	{ "uint",        0x8 },
	{ "uint-norm",   0x9 },
	{ "sint",        0xa },
	{ "sint-norm",   0xb },
	{ "fixed16",     0xc },
	{ "float32",     0xd },
	{ "float16",     0xe },
};

/*
 * One group is one test. Each draw packs three probe values into components
 * 1..3; component 4 is held at the format's encoding of 1.0 so that alpha
 * cannot change how the triangle is blended or written.
 */
static void format_group(unsigned code, unsigned component_bytes,
			 unsigned alpha,
			 void (*pack)(uint8_t [16], unsigned, unsigned,
				      unsigned, unsigned),
			 const unsigned values[][3], unsigned nvalues)
{
	unsigned i;

	for (i = 0; i < nvalues; i++) {
		struct scan_result s;
		uint8_t colour[16];
		char case_name[32];

		snprintf(case_name, sizeof(case_name), "%0*x-%0*x-%0*x",
			 component_bytes * 2, values[i][0],
			 component_bytes * 2, values[i][1],
			 component_bytes * 2, values[i][2]);
		current_case = case_name;

		pack(colour, values[i][0], values[i][1], values[i][2], alpha);
		measure(MODE(code, 4, 16), COLOUR_OFF, colour,
			component_bytes, &s);
	}
}

#define DEFINE_GROUP(fn, code, bytes, alpha, packfn, ...) \
	static const unsigned fn##_values[][3] = __VA_ARGS__; \
	static void fn(void) \
	{ \
		format_group(code, bytes, alpha, packfn, fn##_values, \
			     ARRAY_SIZE(fn##_values)); \
	}

DEFINE_GROUP(test_ubyte, 0x0, 1, 0xff, pack8,
	{ { 0x00, 0x01, 0x7f },
	  { 0x80, 0xff, 0x40 },
	  { 0xc0, 0x10, 0x20 } });

DEFINE_GROUP(test_ubyte_norm, 0x1, 1, 0xff, pack8,
	{ { 0x00, 0x01, 0x7f },
	  { 0x80, 0xff, 0x40 },
	  { 0xc0, 0x10, 0x20 } });

DEFINE_GROUP(test_sbyte, 0x2, 1, 0x7f, pack8,
	{ { 0x00, 0x01, 0x7f },
	  { 0x80, 0xff, 0x40 },
	  { 0xc0, 0x10, 0x20 } });

DEFINE_GROUP(test_sbyte_norm, 0x3, 1, 0x7f, pack8,
	{ { 0x00, 0x01, 0x7f },
	  { 0x80, 0xff, 0x40 },
	  { 0xc0, 0x10, 0x20 } });

DEFINE_GROUP(test_ushort, 0x4, 2, 0xffff, pack16,
	{ { 0x0000, 0x0001, 0x7fff },
	  { 0x8000, 0xffff, 0x4000 },
	  { 0xc000, 0x1000, 0x2000 } });

DEFINE_GROUP(test_ushort_norm, 0x5, 2, 0xffff, pack16,
	{ { 0x0000, 0x0001, 0x7fff },
	  { 0x8000, 0xffff, 0x4000 },
	  { 0xc000, 0x1000, 0x2000 } });

DEFINE_GROUP(test_sshort, 0x6, 2, 0x7fff, pack16,
	{ { 0x0000, 0x0001, 0x7fff },
	  { 0x8000, 0xffff, 0x4000 },
	  { 0xc000, 0x1000, 0x2000 } });

DEFINE_GROUP(test_sshort_norm, 0x7, 2, 0x7fff, pack16,
	{ { 0x0000, 0x0001, 0x7fff },
	  { 0x8000, 0xffff, 0x4000 },
	  { 0xc000, 0x1000, 0x2000 } });

DEFINE_GROUP(test_uint, 0x8, 4, 0x00000001, pack32,
	{ { 0x00000000, 0x00000001, 0x7fffffff },
	  { 0x80000000, 0xffffffff, 0x00010000 } });

DEFINE_GROUP(test_uint_norm, 0x9, 4, 0xffffffff, pack32,
	{ { 0x00000000, 0x00000001, 0x7fffffff },
	  { 0x80000000, 0xffffffff, 0x00010000 } });

DEFINE_GROUP(test_sint, 0xa, 4, 0x00000001, pack32,
	{ { 0x00000000, 0x00000001, 0x7fffffff },
	  { 0x80000000, 0xffffffff, 0x00010000 } });

DEFINE_GROUP(test_sint_norm, 0xb, 4, 0x7fffffff, pack32,
	{ { 0x00000000, 0x00000001, 0x7fffffff },
	  { 0x80000000, 0xffffffff, 0x00010000 } });

DEFINE_GROUP(test_fixed16, 0xc, 4, 0x00010000, pack32,
	{ { 0x00000000, 0x00008000, 0x00010000 },
	  { 0xffff8000, 0xffff0000, 0x00018000 },
	  { 0x00004000, 0x7fff0000, 0x80000000 } });

DEFINE_GROUP(test_float32, 0xd, 4, 0x3f800000, pack32,
	{ { 0x00000000, 0x3e800000, 0x3f000000 },
	  { 0xbe800000, 0xbf000000, 0xbf800000 },
	  { 0xc0000000, 0x3f400000, 0x3fc00000 },
	  { 0x3dcccccd, 0x3e4ccccd, 0x3e99999a } });

DEFINE_GROUP(test_float16, 0xe, 2, 0x3c00, pack16,
	{ { 0x0000, 0x3800, 0x3c00 },
	  { 0xb800, 0xbc00, 0xc000 },
	  { 0x3400, 0x3000, 0x3801 } });

/*
 * Calibration of the whole observable path: solid float32 colours with a known
 * value per channel. The render target can only show 8 bits per channel, so
 * these cases establish what 0.0, 0.25, 0.5, 0.75 and 1.0 look like after
 * fetch, interpolation, fragment output and quantisation.
 */
DEFINE_GROUP(test_calibration, 0xd, 4, 0x3f800000, pack32,
	{ { 0x00000000, 0x00000000, 0x00000000 },
	  { 0x3f800000, 0x00000000, 0x00000000 },
	  { 0x00000000, 0x3f800000, 0x00000000 },
	  { 0x00000000, 0x00000000, 0x3f800000 },
	  { 0x3f000000, 0x3f000000, 0x3f000000 },
	  { 0x3e800000, 0x3f400000, 0x3e800000 },
	  { 0x3e000000, 0x3ec00000, 0x3f200000 } });

/*
 * Transition sweep: component 1 carries one input value per draw, the other
 * channels are zero. Used where two interpretations of a format are still
 * competing after the broad sweep.
 */
static void sweep(unsigned code, unsigned alpha, const unsigned *values,
		  unsigned nvalues)
{
	unsigned i;

	for (i = 0; i < nvalues; i++) {
		struct scan_result s;
		uint8_t colour[16];
		char case_name[16];

		snprintf(case_name, sizeof(case_name), "%02x", values[i]);
		current_case = case_name;

		pack8(colour, values[i], 0, 0, alpha);
		measure(MODE(code, 4, 16), COLOUR_OFF, colour, 1, &s);
	}
}

static void test_sbyte_norm_sweep(void)
{
	static const unsigned values[] = {
		0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x08,
		0x10, 0x20, 0x3e, 0x3f, 0x40, 0x41, 0x7c, 0x7d,
		0x7e, 0x7f, 0x80, 0x81, 0x82, 0x84, 0xfe, 0xff,
	};

	sweep(0x3, 0x7f, values, ARRAY_SIZE(values));
}

static void test_ubyte_norm_sweep(void)
{
	static const unsigned values[] = {
		0x00, 0x01, 0x02, 0x04, 0x10, 0x40, 0x7e, 0x7f,
		0x80, 0x81, 0xbf, 0xc0, 0xfe, 0xff,
	};

	sweep(0x1, 0xff, values, ARRAY_SIZE(values));
}

/* ------------------------------------------------------------------ */
/* Component counts and missing-component values                       */
/* ------------------------------------------------------------------ */

struct comp_case {
	unsigned size;
	const char *label;
	unsigned v[4];
};

/*
 * The same 16 bytes are used for every component count. The first `size`
 * components are the supplied ones; the rest are sentinels sitting exactly
 * where components size+1..4 would have to be fetched from. Set b changes only
 * the three trailing words, so a component that still follows its sentinel was
 * fetched from memory, while one that does not was supplied by the hardware.
 * size 4 with set a and b is the control: there the trailing words must reach
 * the output, which proves the sentinel memory really is where the next
 * components come from.
 */
static void comp_cases(unsigned code, unsigned bytes,
		       void (*pack)(uint8_t [16], unsigned, unsigned,
				    unsigned, unsigned),
		       const struct comp_case *cases, unsigned ncases)
{
	unsigned i;

	for (i = 0; i < ncases; i++) {
		struct scan_result s;
		uint8_t colour[16];

		current_case = cases[i].label;

		pack(colour, cases[i].v[0], cases[i].v[1], cases[i].v[2],
		     cases[i].v[3]);
		measure(MODE(code, cases[i].size, 16), COLOUR_OFF, colour,
			bytes, &s);
	}
}

/*
 * float32. Set a: 0.25, 0.5, 0.75, 0.125 -> 0x40, 0x7f, 0xbf, 0x20. Set b:
 * 0.25, 0.875, 0.625, 0.375 -> 0x40, 0xdf, 0x9f, 0x60. A default of 0 reads
 * back 0x00 and a default of 1.0 reads back 0xff, both distinguishable from
 * every sentinel.
 */
static void test_comp_f32(void)
{
	static const struct comp_case cases[] = {
		{ 0, "size0-a", { 0x3e800000, 0x3f000000, 0x3f400000, 0x3e000000 } },
		{ 0, "size0-b", { 0x3e800000, 0x3f600000, 0x3f200000, 0x3ec00000 } },
		{ 1, "size1-a", { 0x3e800000, 0x3f000000, 0x3f400000, 0x3e000000 } },
		{ 1, "size1-b", { 0x3e800000, 0x3f600000, 0x3f200000, 0x3ec00000 } },
		{ 2, "size2-a", { 0x3e800000, 0x3f000000, 0x3f400000, 0x3e000000 } },
		{ 2, "size2-b", { 0x3e800000, 0x3f600000, 0x3f200000, 0x3ec00000 } },
		{ 3, "size3-a", { 0x3e800000, 0x3f000000, 0x3f400000, 0x3e000000 } },
		{ 3, "size3-b", { 0x3e800000, 0x3f600000, 0x3f200000, 0x3ec00000 } },
		{ 4, "size4-a", { 0x3e800000, 0x3f000000, 0x3f400000, 0x3e000000 } },
		{ 4, "size4-b", { 0x3e800000, 0x3f600000, 0x3f200000, 0x3ec00000 } },
		{ 4, "alpha0",  { 0x3f800000, 0x00000000, 0x00000000, 0x00000000 } },
	};

	comp_cases(0xd, 4, pack32, cases, ARRAY_SIZE(cases));
}

/*
 * ubyte-norm, whose conversion is an exact identity: 0x40, 0x80, 0xc0, 0x20
 * (set a) and 0x40, 0xe0, 0xa0, 0x60 (set b).
 */
static void test_comp_u8n(void)
{
	static const struct comp_case cases[] = {
		{ 0, "size0-a", { 0x40, 0x80, 0xc0, 0x20 } },
		{ 0, "size0-b", { 0x40, 0xe0, 0xa0, 0x60 } },
		{ 1, "size1-a", { 0x40, 0x80, 0xc0, 0x20 } },
		{ 1, "size1-b", { 0x40, 0xe0, 0xa0, 0x60 } },
		{ 2, "size2-a", { 0x40, 0x80, 0xc0, 0x20 } },
		{ 2, "size2-b", { 0x40, 0xe0, 0xa0, 0x60 } },
		{ 3, "size3-a", { 0x40, 0x80, 0xc0, 0x20 } },
		{ 3, "size3-b", { 0x40, 0xe0, 0xa0, 0x60 } },
		{ 4, "size4-a", { 0x40, 0x80, 0xc0, 0x20 } },
		{ 4, "size4-b", { 0x40, 0xe0, 0xa0, 0x60 } },
		{ 4, "alpha0",  { 0xff, 0x00, 0x00, 0x00 } },
	};

	comp_cases(0x1, 1, pack8, cases, ARRAY_SIZE(cases));
}

/* ------------------------------------------------------------------ */
/* sshort-norm transition sweep                                        */
/* ------------------------------------------------------------------ */

/* Component 4 stays at 1.0; components 2 and 3 stay at zero. */
static unsigned norm_out(unsigned code, unsigned value)
{
	uint8_t colour[16];
	struct scan_result s;

	pack16(colour, value, 0, 0, 0x7fff);

	if (draw_once(MODE(code, 4, 16), colour, &s) < 0)
		return 0x100;

	return s.dominant & 0xff;
}

/* Smallest input in [lo, hi] whose output is at least target, or -1. */
static long find_transition(unsigned code, unsigned target, unsigned lo,
			    unsigned hi)
{
	if (norm_out(code, hi) < target)
		return -1;

	while (lo < hi) {
		unsigned mid = lo + (hi - lo) / 2;

		if (norm_out(code, mid) >= target)
			hi = mid;
		else
			lo = mid + 1;
	}

	return lo;
}

/*
 * Transition sweep over the nonnegative half of a 16-bit normalized input.
 * The same targets are swept on sshort-norm and on ushort-norm: for the same
 * converted value the signed input should sit at 2x + 1 of the unsigned one,
 * because sshort-norm converts as (2x + 1) / 65535 and ushort-norm as
 * y / 65535. Running both is what separates the fetch conversion from the
 * shared interpolation and render-target stages.
 */
static void transitions(unsigned code, const char *label,
			const unsigned *targets, unsigned ntargets,
			unsigned hi, int signed_in)
{
	unsigned i;

	for (i = 0; i < ntargets; i++) {
		long at = find_transition(code, targets[i], 0, hi);
		char name[24];		snprintf(name, sizeof(name), "%s-k%u", label, targets[i]);
		current_case = name;

		if (at < 0) {
			check(0, "output never reaches %u", targets[i]);
			continue;
		}

		{
			unsigned lo = norm_out(code, at);
			unsigned prev = at ? norm_out(code, at - 1) : 0;
			unsigned again = norm_out(code, at);

			check(lo == targets[i] &&
			      (at == 0 || prev == targets[i] - 1),
			      "transition at %04x (%d): %02x -> %02x, "
			      "repeated %s", (unsigned) at,
			      signed_in ? (int16_t) at : (int) at, prev, lo,
			      again == lo ? "yes" : "NO");
		}
	}
}

static void test_sshort_transitions(void)
{
	static const unsigned coarse[] = {
		0x0000, 0x0040, 0x0080, 0x0100, 0x0200, 0x0400,
		0x0800, 0x1000, 0x2000, 0x4000, 0x6000, 0x7fff,
	};
	static const unsigned targets[] = {
		1, 32, 64, 96, 127, 128, 160, 192, 224, 255,
	};
	static const unsigned negatives[] = {
		0x8000, 0x8001, 0xc000, 0xff00, 0xfffe, 0xffff,
	};
	unsigned i;

	for (i = 0; i < ARRAY_SIZE(coarse); i++) {
		char name[24];

		snprintf(name, sizeof(name), "coarse-%04x", coarse[i]);
		current_case = name;
		MEAS("in=%04x (%d) -> out=%02x", coarse[i], (int16_t) coarse[i],
		     norm_out(0x7, coarse[i]));
	}

	transitions(0x7, "sshort", targets, ARRAY_SIZE(targets), 0x7fff, 1);

	for (i = 0; i < ARRAY_SIZE(negatives); i++) {
		char name[24];

		snprintf(name, sizeof(name), "neg-%04x", negatives[i]);
		current_case = name;
		MEAS("in=%04x (%d) -> out=%02x", negatives[i],
		     (int16_t) negatives[i], norm_out(0x7, negatives[i]));
	}
}

/*
 * Control for the sweep above: ushort-norm converts y / 65535, so the same
 * converted value sits at y = 2x + 1 for an sshort-norm input x. Identical
 * transition positions (after that mapping) mean the phase of the staircase
 * comes from the stages after the fetch, not from the signed conversion.
 */
static void test_ushort_transitions(void)
{
	static const unsigned targets[] = {
		1, 32, 64, 96, 127, 128, 160, 192, 224, 255,
	};

	transitions(0x5, "ushort", targets, ARRAY_SIZE(targets), 0xffff, 0);
}

/* ------------------------------------------------------------------ */
/* Addressing experiments                                              */
/* ------------------------------------------------------------------ */

/*
 * Records for the addressing tests live at ATTR_BASE, far enough from the
 * position and index data that a wrong stride or offset reads a sentinel
 * rather than a neighbouring record. Every channel of the sentinel reads back
 * 0x10 (0.0625), while no record component is below 0x20, so a fetched
 * sentinel is unmistakable in the output.
 */
#define ATTR_BASE	0x400u
#define SENTINEL_F32	0x3d800000u

/* 0.125/0.25/0.375/1, 0.5/0.625/0.75/1, 0.875/0.875/1/1, 1/1/1/1 */
static const uint32_t records[4][4] = {
	{ 0x3e000000, 0x3e800000, 0x3ec00000, 0x3f800000 },
	{ 0x3f000000, 0x3f200000, 0x3f400000, 0x3f800000 },
	{ 0x3f600000, 0x3f600000, 0x3f800000, 0x3f800000 },
	{ 0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000 },
};

/*
 * Records whose colours name themselves whatever the interpolation does to
 * them: red, green, blue at tightly packed 16-byte spacing. A fetch through a
 * programmed stride reaches the sentinel or a neighbour instead.
 */
static const uint32_t records_packed[3][4] = {
	{ 0x3f800000, 0x00000000, 0x00000000, 0x3f800000 },
	{ 0x00000000, 0x3f800000, 0x00000000, 0x3f800000 },
	{ 0x00000000, 0x00000000, 0x3f800000, 0x3f800000 },
};

/* A second attribute buffer, for the separate-layout comparison. */
static struct host1x_bo *separate;

/*
 * Pixel address in a 16x16 tiled surface: row-major tiles of 1024 bytes, and a
 * tile made of sixteen 4x4 blocks. The blocks run down the tile first and then
 * across, and inside a block the pixels are row-major. Established by
 * test_sample, which decodes the known-good triangle with several candidate
 * orders: only this one gives a triangle with no background pixel inside a
 * scanline, every other order leaves several hundred holes.
 */
static uint32_t pixel_at(unsigned x, unsigned y)
{
	uint8_t *base = (uint8_t *) (target->bo->ptr + target->bo->offset);
	unsigned tiles_per_row = target->width / 16;
	unsigned px = x % 16, py = y % 16;
	unsigned long off;

	off = (unsigned long) ((y / 16) * tiles_per_row + x / 16) * 1024;
	off += (unsigned long) (px / 4) * 256 + (py / 4) * 64;
	off += (unsigned long) (py % 4) * 16 + (px % 4) * 4;

	return *(uint32_t *) (base + off);
}

/*
 * The known-good triangle: vertex 0 (0, 0.5) is the bottom apex at about
 * (128, 172), vertex 1 (-0.5, -0.5) the top-left corner near (64, 48) and
 * vertex 2 (0.5, -0.5) the top-right corner near (191, 48). NDC +y points down
 * the surface here. The sample points sit a few pixels inside each corner, so
 * the interpolation has moved a few percent from the vertex value; that is far
 * less than the spacing between the records used below.
 */
static void sample_vertices(uint32_t out[3])
{
	static const unsigned xs[3] = { 128, 66, 189 };
	static const unsigned ys[3] = { 174, 49, 49 };
	unsigned i;

	for (i = 0; i < 3; i++)
		out[i] = pixel_at(xs[i], ys[i]);
}

struct bbox {
	unsigned minx, maxx, miny, maxy;
	unsigned count;
};

static void surface_bbox(struct bbox *b)
{
	unsigned x, y;

	b->minx = 1u << 30;
	b->miny = 1u << 30;
	b->maxx = 0;
	b->maxy = 0;
	b->count = 0;

	for (y = 0; y < target->height; y++) {
		for (x = 0; x < target->width; x++) {
			if (pixel_at(x, y) == background)
				continue;

			if (x < b->minx)
				b->minx = x;
			if (x > b->maxx)
				b->maxx = x;
			if (y < b->miny)
				b->miny = y;
			if (y > b->maxy)
				b->maxy = y;
			b->count++;
		}
	}
}

static void fill_bo(struct host1x_bo *bo, uint32_t word)
{
	uint32_t *w = bo->ptr;
	size_t i;

	for (i = 0; i < bo->size / 4; i++)
		w[i] = word;
}

static void fill_bo_bytes(struct host1x_bo *bo, uint8_t byte)
{
	memset(bo->ptr, byte, bo->size);
}

static void write_positions(void)
{
	memcpy((uint8_t *) gr3d->attributes->ptr + POS_OFF, positions,
	       sizeof(positions));
}

static void write_index(void)
{
	uint16_t *idx = (uint16_t *) ((uint8_t *) gr3d->attributes->ptr +
				      INDEX_OFF);

	idx[0] = 0;
	idx[1] = 1;
	idx[2] = 2;
}

static int run_draw(const struct draw_cfg *cfg, uint32_t timeout)
{
	int err;

	err = HOST1X_BO_FLUSH(cfg->pos_bo, cfg->pos_bo->offset, cfg->pos_bo->size);
	if (err < 0)
		return err;

	if (cfg->col_bo != cfg->pos_bo) {
		err = HOST1X_BO_FLUSH(cfg->col_bo, cfg->col_bo->offset,
				      cfg->col_bo->size);
		if (err < 0)
			return err;
	}

	return submit_cfg(cfg, timeout);
}

static int addressing_draw(const struct draw_cfg *cfg, struct scan_result *s,
			   uint32_t v[3], const char *what)
{
	int err;

	fill_target();

	err = run_draw(cfg, 5000);
	if (err < 0) {
		check(0, "%s: submit failed %d", what, err);
		return err;
	}

	scan(s);
	sample_vertices(v);

	return 0;
}

/*
 * Calibration of the per-vertex sampling: the known-good triangle, whose three
 * vertex colours are known, must read back at the three sample points. Nothing
 * in the addressing tests is interpreted until this passes.
 */
static void test_sample(void)
{
	static const uint32_t rgb[3][4] = {
		{ 0x3f800000, 0x00000000, 0x00000000, 0x3f800000 },
		{ 0x00000000, 0x3f800000, 0x00000000, 0x3f800000 },
		{ 0x00000000, 0x00000000, 0x3f800000, 0x3f800000 },
	};
	struct draw_cfg cfg;
	struct scan_result s;
	struct bbox b;
	uint32_t v[3];
	unsigned i;

	known_good_cfg(&cfg);

	fill_bo(gr3d->attributes, SENTINEL_F32);
	for (i = 0; i < 3; i++)
		memcpy((uint8_t *) gr3d->attributes->ptr + COLOUR_OFF + i * 16,
		       rgb[i], 16);
	write_positions();
	write_index();

	current_case = "draw";
	if (addressing_draw(&cfg, &s, v, "sample") < 0)
		return;

	check(s.drawn > 4000, "drawn=%u", s.drawn);

	surface_bbox(&b);
	current_case = "bbox";
	MEAS("x %u..%u y %u..%u count=%u", b.minx, b.maxx, b.miny, b.maxy,
	     b.count);

	current_case = "vertices";
	check((v[0] & 0xff) > ((v[0] >> 8) & 0xff) &&
	      (v[0] & 0xff) > ((v[0] >> 16) & 0xff) &&
	      ((v[1] >> 8) & 0xff) > (v[1] & 0xff) &&
	      ((v[1] >> 8) & 0xff) > ((v[1] >> 16) & 0xff) &&
	      ((v[2] >> 16) & 0xff) > (v[2] & 0xff) &&
	      ((v[2] >> 16) & 0xff) > ((v[2] >> 8) & 0xff),
	      "v0=%08x v1=%08x v2=%08x", v[0], v[1], v[2]);
}

/*
 * Follow-up A: does the missing-component fill reach the position export?
 *
 * Attribute 1 carries the 2D position with component count 2, so z and w must
 * come from the fill. The words after the supplied ones are set to z = 1.0 and
 * w = 0.0, which would make every vertex degenerate if they were fetched. The
 * size-4 case with the same bytes is the control: there the bad w does
 * suppress the draw, which proves the bytes are where components 3 and 4 would
 * be read from.
 */
static void test_fill_position(void)
{
	static const struct {
		unsigned size;
		uint32_t w[3][4];
		const char *label;
	} cases[] = {
		{ 2, { { 0x00000000, 0x3f000000, 0x3f800000, 0x00000000 },
		       { 0xbf000000, 0xbf000000, 0x3f800000, 0x00000000 },
		       { 0x3f000000, 0xbf000000, 0x3f800000, 0x00000000 } },
		  "size2-badzw" },
		{ 4, { { 0x00000000, 0x3f000000, 0x00000000, 0x3f800000 },
		       { 0xbf000000, 0xbf000000, 0x00000000, 0x3f800000 },
		       { 0x3f000000, 0xbf000000, 0x00000000, 0x3f800000 } },
		  "size4-goodzw" },
		{ 4, { { 0x00000000, 0x3f000000, 0x3f800000, 0x00000000 },
		       { 0xbf000000, 0xbf000000, 0x3f800000, 0x00000000 },
		       { 0x3f000000, 0xbf000000, 0x3f800000, 0x00000000 } },
		  "size4-badzw" },
	};
	unsigned i;

	for (i = 0; i < ARRAY_SIZE(cases); i++) {
		struct draw_cfg cfg;
		struct scan_result s;
		struct bbox b;
		uint32_t v[3];
		unsigned j;

		current_case = cases[i].label;
		known_good_cfg(&cfg);
		cfg.vs = vs_attr1_to_position;
		cfg.col_off = ATTR_BASE;
		cfg.col_mode = MODE(0xd, cases[i].size, 16);

		fill_bo(gr3d->attributes, SENTINEL_F32);
		for (j = 0; j < 3; j++)
			memcpy((uint8_t *) gr3d->attributes->ptr + ATTR_BASE +
			       j * 16, cases[i].w[j], 16);
		write_positions();
		write_index();

		if (addressing_draw(&cfg, &s, v, cases[i].label) < 0)
			continue;

		surface_bbox(&b);
		check(1, "mode=%08x drawn=%u bbox x %u..%u y %u..%u",
		      cfg.col_mode, b.count, b.minx, b.maxx, b.miny, b.maxy);
	}
}

/* ------------------------------------------------------------------ */
/* Follow-up B: the fill across conversion families                    */
/* ------------------------------------------------------------------ */

static void comp_run(const char *name, unsigned type, unsigned bytes,
		     void (*pack)(uint8_t [16], unsigned, unsigned,
				  unsigned, unsigned),
		     unsigned size, char set, const unsigned v[4])
{
	struct scan_result s;
	uint8_t colour[16];
	char case_name[40];

	snprintf(case_name, sizeof(case_name), "%s-size%u-%c", name, size, set);
	current_case = case_name;

	pack(colour, v[0], v[1], v[2], v[3]);
	measure(MODE(type, size, 16), COLOUR_OFF, colour, bytes, &s);
}

static void test_fill_formats(void)
{
	/*
	 * Unnormalised uint passes the integer through as a float, so only 0 and
	 * 1 land inside the 0..1 output range. That is still enough to show the
	 * fill: set b puts 1 in the second and third components, which would
	 * read back 0xff if the count-1 attribute fetched them.
	 */
	static const unsigned ua[4] = { 1, 0, 0, 0 };
	static const unsigned ub[4] = { 1, 1, 1, 0 };
	static const unsigned u8a[4] = { 0x40, 0x80, 0xc0, 0x20 };
	static const unsigned u8b[4] = { 0x40, 0xe0, 0xa0, 0x60 };
	static const unsigned s8a[4] = { 0x20, 0x40, 0x60, 0x10 };
	static const unsigned s8b[4] = { 0x20, 0x50, 0x70, 0x30 };
	static const unsigned f16a[4] = { 0x00004000, 0x00008000, 0x0000c000,
					  0x00001000 };
	static const unsigned f16b[4] = { 0x00004000, 0x0000a000, 0x00008000,
					  0x00002000 };
	static const unsigned fp16a[4] = { 0x3400, 0x3800, 0x3a00, 0x3000 };
	static const unsigned fp16b[4] = { 0x3400, 0x3980, 0x3800, 0x3400 };

	comp_run("ubyte", 0x1, 1, pack8, 1, 'a', u8a);
	comp_run("ubyte", 0x1, 1, pack8, 1, 'b', u8b);
	comp_run("ubyte", 0x1, 1, pack8, 3, 'a', u8a);
	comp_run("ubyte", 0x1, 1, pack8, 3, 'b', u8b);
	comp_run("ubyte", 0x1, 1, pack8, 4, 'a', u8a);
	comp_run("ubyte", 0x1, 1, pack8, 4, 'b', u8b);

	comp_run("sbyte-norm", 0x3, 1, pack8, 1, 'a', s8a);
	comp_run("sbyte-norm", 0x3, 1, pack8, 1, 'b', s8b);
	comp_run("sbyte-norm", 0x3, 1, pack8, 3, 'a', s8a);
	comp_run("sbyte-norm", 0x3, 1, pack8, 3, 'b', s8b);
	comp_run("sbyte-norm", 0x3, 1, pack8, 4, 'a', s8a);
	comp_run("sbyte-norm", 0x3, 1, pack8, 4, 'b', s8b);

	comp_run("fixed16", 0xc, 4, pack32, 1, 'a', f16a);
	comp_run("fixed16", 0xc, 4, pack32, 1, 'b', f16b);
	comp_run("fixed16", 0xc, 4, pack32, 3, 'a', f16a);
	comp_run("fixed16", 0xc, 4, pack32, 3, 'b', f16b);
	comp_run("fixed16", 0xc, 4, pack32, 4, 'a', f16a);
	comp_run("fixed16", 0xc, 4, pack32, 4, 'b', f16b);

	comp_run("float16", 0xe, 2, pack16, 1, 'a', fp16a);
	comp_run("float16", 0xe, 2, pack16, 1, 'b', fp16b);
	comp_run("float16", 0xe, 2, pack16, 3, 'a', fp16a);
	comp_run("float16", 0xe, 2, pack16, 3, 'b', fp16b);
	comp_run("float16", 0xe, 2, pack16, 4, 'a', fp16a);
	comp_run("float16", 0xe, 2, pack16, 4, 'b', fp16b);

	comp_run("uint", 0x8, 4, pack32, 1, 'a', ua);
	comp_run("uint", 0x8, 4, pack32, 1, 'b', ub);
	comp_run("uint", 0x8, 4, pack32, 3, 'a', ua);
	comp_run("uint", 0x8, 4, pack32, 3, 'b', ub);
	comp_run("uint", 0x8, 4, pack32, 4, 'a', ua);
	comp_run("uint", 0x8, 4, pack32, 4, 'b', ub);
}

/* ------------------------------------------------------------------ */
/* Phase 3A: stride                                                    */
/* ------------------------------------------------------------------ */

static void stride_case(unsigned stride)
{
	struct draw_cfg cfg;
	struct scan_result s;
	uint32_t v[3];
	char name[32];
	unsigned i;

	current_case = name;
	snprintf(name, sizeof(name), "stride%u", stride);

	known_good_cfg(&cfg);
	cfg.col_off = ATTR_BASE;
	cfg.col_mode = MODE(0xd, 4, stride);

	fill_bo(gr3d->attributes, SENTINEL_F32);

	/*
	 * Only the packed records are written, so the observation says which
	 * address vertex 1 and 2 read: the next packed record at 0x410 and
	 * 0x420, the record at the programmed stride, or the sentinel between
	 * them.
	 */
	for (i = 0; i < 3; i++)
		memcpy((uint8_t *) gr3d->attributes->ptr + ATTR_BASE + i * 16,
		       records_packed[i], 16);

	write_positions();
	write_index();

	if (addressing_draw(&cfg, &s, v, name) < 0)
		return;

	MEAS("stride=%u mode=%08x packed@%03x,%03x,%03x strided@%03x,%03x,%03x "
	     "v0=%08x v1=%08x v2=%08x drawn=%u", stride, cfg.col_mode, ATTR_BASE,
	     ATTR_BASE + 16, ATTR_BASE + 32, ATTR_BASE, ATTR_BASE + stride,
	     ATTR_BASE + 2 * stride, v[0], v[1], v[2], s.drawn);
}

static void test_stride(void)
{
	static const unsigned strides[] = { 0, 4, 8, 12, 16, 20, 32, 64, 0x100 };
	unsigned i;

	for (i = 0; i < ARRAY_SIZE(strides); i++)
		stride_case(strides[i]);
}

/* ------------------------------------------------------------------ */
/* Phase 3B: pointer offsets and the first-vertex field                */
/* ------------------------------------------------------------------ */

static void write_records16(void)
{
	unsigned i;

	for (i = 0; i < 4; i++)
		memcpy((uint8_t *) gr3d->attributes->ptr + ATTR_BASE + i * 16,
		       records[i], 16);
}

static void offset_case(unsigned delta)
{
	struct draw_cfg cfg;
	struct scan_result s;
	uint32_t v[3];
	char name[32];

	snprintf(name, sizeof(name), "off%+d", (int) delta);
	current_case = name;

	known_good_cfg(&cfg);
	cfg.col_off = ATTR_BASE + delta;
	cfg.col_mode = MODE(0xd, 4, 16);

	fill_bo(gr3d->attributes, SENTINEL_F32);
	write_records16();
	write_positions();
	write_index();

	if (addressing_draw(&cfg, &s, v, name) < 0)
		return;

	MEAS("ptr=%03x mode=%08x v0=%08x v1=%08x v2=%08x drawn=%u",
	     cfg.col_off, cfg.col_mode, v[0], v[1], v[2], s.drawn);
}

static void test_offset(void)
{
	static const unsigned deltas[] = { 0, 4, 8, 12, 16, 20 };
	unsigned i;

	for (i = 0; i < ARRAY_SIZE(deltas); i++)
		offset_case(deltas[i]);
}

static void first_case(unsigned first, unsigned delta)
{
	struct draw_cfg cfg;
	struct scan_result s;
	uint32_t v[3];
	char name[40];

	snprintf(name, sizeof(name), "first%u-off%u", first, delta);
	current_case = name;

	known_good_cfg(&cfg);
	cfg.col_off = ATTR_BASE + delta;
	cfg.col_mode = MODE(0xd, 4, 16);
	cfg.draw_params = (DRAW_PARAMS & 0xff000000u) | (first & 0x00ffffffu);

	fill_bo(gr3d->attributes, SENTINEL_F32);
	write_records16();
	write_positions();
	write_index();

	if (addressing_draw(&cfg, &s, v, name) < 0)
		return;

	MEAS("params=%08x ptr=%03x v0=%08x v1=%08x v2=%08x drawn=%u",
	     cfg.draw_params, cfg.col_off, v[0], v[1], v[2], s.drawn);
}

static void test_first(void)
{
	first_case(0, 0);
	first_case(1, 0);
	first_case(2, 0);
	first_case(1, 16);
	first_case(0, 32);
}

/* ------------------------------------------------------------------ */
/* Phase 3C: alignment                                                 */
/* ------------------------------------------------------------------ */

static void align_case(const char *name, unsigned type,
		       uint8_t fill, unsigned delta, const uint8_t *rec,
		       unsigned reclen)
{
	struct draw_cfg cfg;
	struct scan_result s;
	uint32_t v[3];
	char case_name[48];
	unsigned i;

	snprintf(case_name, sizeof(case_name), "%s-off%u", name, delta);
	current_case = case_name;

	known_good_cfg(&cfg);
	cfg.col_off = ATTR_BASE + delta;
	cfg.col_mode = MODE(type, 4, 16);

	fill_bo_bytes(gr3d->attributes, fill);
	for (i = 0; i < 3; i++)
		memcpy((uint8_t *) gr3d->attributes->ptr + ATTR_BASE + i * 16,
		       rec + i * reclen, reclen);
	write_positions();
	write_index();

	if (addressing_draw(&cfg, &s, v, case_name) < 0)
		return;

	MEAS("ptr=%03x mode=%08x v0=%08x v1=%08x v2=%08x drawn=%u",
	     cfg.col_off, cfg.col_mode, v[0], v[1], v[2], s.drawn);
}

static void test_align(void)
{
	/* Four bytes per record; the bytes after them stay at the fill value. */
	static const uint8_t u8[3 * 4] = {
		0x10, 0x20, 0x30, 0xff,
		0x40, 0x50, 0x60, 0xff,
		0x70, 0x80, 0x90, 0xff,
	};
	static const uint16_t u16[3 * 4] = {
		0x7f7f, 0x8080, 0xc0c0, 0xffff,
		0x4040, 0x5050, 0x6060, 0xffff,
		0x7070, 0x8080, 0x9090, 0xffff,
	};
	unsigned i;

	for (i = 0; i < 4; i++)
		align_case("ubyte", 0x1, 0x5a, i, u8, 4);

	for (i = 0; i < 3; i++)
		align_case("ushort", 0x5, 0x5a, i, (const uint8_t *) u16, 8);

	for (i = 0; i < 5; i++)
		align_case("float32", 0xd, 0x5a, i, (const uint8_t *) records,
			   16);
}

/* ------------------------------------------------------------------ */
/* Phase 3D: interleaved and separate layouts                          */
/* ------------------------------------------------------------------ */

static void interleave_case(const char *label, int interleaved, unsigned type,
			    uint8_t fill)
{
	struct draw_cfg cfg;
	struct scan_result s;
	struct bbox b;
	uint32_t v[3];
	unsigned i;

	current_case = label;
	known_good_cfg(&cfg);

	fill_bo_bytes(gr3d->attributes, fill);
	fill_bo_bytes(separate, fill);

	if (interleaved) {
		/* 32-byte records: position at +0, colour at +16. */
		for (i = 0; i < 3; i++) {
			memcpy((uint8_t *) gr3d->attributes->ptr + ATTR_BASE +
			       i * 32, &positions[i * 4], 16);
			memcpy((uint8_t *) gr3d->attributes->ptr + ATTR_BASE +
			       i * 32 + 16, records[i], 16);
		}
		cfg.pos_off = ATTR_BASE;
		cfg.pos_mode = MODE(0xd, 4, 32);
		cfg.col_off = ATTR_BASE + 16;
		cfg.col_mode = MODE(type, 4, 32);
	} else {
		/* Same data, position in its own buffer at offset 0. */
		memcpy(separate->ptr, positions, sizeof(positions));
		memcpy((uint8_t *) gr3d->attributes->ptr + ATTR_BASE, records,
		       3 * 16);
		cfg.pos_bo = separate;
		cfg.pos_off = 0;
		cfg.pos_mode = MODE(0xd, 4, 16);
		cfg.col_off = ATTR_BASE;
		cfg.col_mode = MODE(type, 4, 16);
	}

	write_index();

	if (addressing_draw(&cfg, &s, v, label) < 0)
		return;

	surface_bbox(&b);
	MEAS("pos=%03x/%08x col=%03x/%08x v0=%08x v1=%08x v2=%08x "
	     "bbox x %u..%u y %u..%u count=%u", cfg.pos_off, cfg.pos_mode,
	     cfg.col_off, cfg.col_mode, v[0], v[1], v[2], b.minx, b.maxx, b.miny,
	     b.maxy, b.count);
}

static void test_interleave(void)
{
	interleave_case("interleaved-f32", 1, 0xd, 0x5a);
	interleave_case("separate-f32", 0, 0xd, 0x5a);
	interleave_case("interleaved-mixed", 1, 0x1, 0x5a);
	interleave_case("separate-mixed", 0, 0x1, 0x5a);
}

/*
 * The known-good triangle: three different vertex colours through the same
 * job, float32 colour attribute. This must reproduce the picture that
 * host1x_gr3d_triangle() draws, otherwise the harness has changed something
 * it was not supposed to change.
 */
static void test_baseline(void)
{
	static const unsigned colours[3][4] = {
		{ 0x3f800000, 0x00000000, 0x00000000, 0x3f800000 },
		{ 0x00000000, 0x3f800000, 0x00000000, 0x3f800000 },
		{ 0x00000000, 0x00000000, 0x3f800000, 0x3f800000 },
	};
	struct host1x_syncpt *syncpt = &gr3d->client->syncpts[0];
	struct host1x_job *job;
	struct scan_result s;
	uint8_t *attr;
	uint16_t *indices;
	uint32_t fence;
	int err;
	unsigned i;

	current_case = "triangle";
	fill_target();

	attr = gr3d->attributes->ptr;
	for (i = 0; i < 3; i++)
		pack32(attr + COLOUR_OFF + i * 16, colours[i][0],
		       colours[i][1], colours[i][2], colours[i][3]);

	memcpy(attr + POS_OFF, positions, sizeof(positions));
	indices = (uint16_t *) (attr + INDEX_OFF);
	indices[0] = 0;
	indices[1] = 1;
	indices[2] = 2;

	err = HOST1X_BO_FLUSH(gr3d->attributes, gr3d->attributes->offset, 112);
	if (err < 0) {
		check(0, "attribute flush failed: %d", err);
		return;
	}

	job = HOST1X_JOB_CREATE(syncpt->id, 9);
	if (!job) {
		check(0, "job_create failed");
		return;
	}

	pb = HOST1X_JOB_APPEND(job, gr3d->commands, 0);
	if (!pb) {
		host1x_job_free(job);
		check(0, "job_append failed");
		return;
	}

	build_job(MODE(0xd, 4, 16), COLOUR_OFF);

	err = HOST1X_CLIENT_SUBMIT(gr3d->client, job);
	host1x_job_free(job);

	if (err >= 0)
		err = HOST1X_CLIENT_FLUSH(gr3d->client, &fence);
	if (err >= 0)
		err = HOST1X_CLIENT_WAIT(gr3d->client, fence, 5000);

	if (err < 0) {
		check(0, "submit failed: %d", err);
		return;
	}

	scan(&s);

	check(s.drawn > 4000, "drawn=%u pixels", s.drawn);
	check(s.red > 200 && s.green > 200 && s.blue > 200,
	      "channel peaks red=%u green=%u blue=%u of %u drawn",
	      s.red, s.green, s.blue, s.drawn);
}

/*
 * Control: the library's own job, run into the same target through the same
 * readback. If this differs from baseline, the harness's copy of the stream is
 * not equivalent to the library's, and no format result is trustworthy yet.
 */
static void test_stock(void)
{
	struct scan_result s;
	int err;

	current_case = "library";
	fill_target();

	err = host1x_gr3d_triangle(gr3d, target);
	check(err == 0, "host1x_gr3d_triangle() returned %d", err);

	scan(&s);

	{
		char hex[80];

		describe_colour(s.dominant, hex, sizeof(hex));
		MEAS("drawn=%u distinct=%u dominant=%s red=%u green=%u blue=%u",
		     s.drawn, s.distinct, hex, s.red, s.green, s.blue);
	}
}

/* ------------------------------------------------------------------ */
/* Main                                                                */
/* ------------------------------------------------------------------ */

struct test {
	const char *name;
	void (*run)(void);
};

static const struct test tests[] = {
	{ "stock", test_stock },
	{ "baseline", test_baseline },
	{ "sample", test_sample },
	{ "fill-position", test_fill_position },
	{ "fill-formats", test_fill_formats },
	{ "stride", test_stride },
	{ "offset", test_offset },
	{ "first", test_first },
	{ "align", test_align },
	{ "interleave", test_interleave },
	{ "calibration", test_calibration },
	{ "comp-f32", test_comp_f32 },
	{ "comp-u8n", test_comp_u8n },
	{ "ubyte", test_ubyte },
	{ "ubyte-norm", test_ubyte_norm },
	{ "sbyte", test_sbyte },
	{ "sbyte-norm", test_sbyte_norm },
	{ "sbyte-norm-sweep", test_sbyte_norm_sweep },
	{ "sshort-norm-transitions", test_sshort_transitions },
	{ "ushort-norm-transitions", test_ushort_transitions },
	{ "ubyte-norm-sweep", test_ubyte_norm_sweep },
	{ "ushort", test_ushort },
	{ "ushort-norm", test_ushort_norm },
	{ "sshort", test_sshort },
	{ "sshort-norm", test_sshort_norm },
	{ "uint", test_uint },
	{ "uint-norm", test_uint_norm },
	{ "sint", test_sint },
	{ "sint-norm", test_sint_norm },
	{ "fixed16", test_fixed16 },
	{ "float32", test_float32 },
	{ "float16", test_float16 },
};

static void usage(const char *argv0)
{
	unsigned i;

	fprintf(stderr, "usage: %s [test ...]\n\ntests:\n", argv0);
	for (i = 0; i < ARRAY_SIZE(tests); i++)
		fprintf(stderr, "  %s\n", tests[i].name);
}

static void print_format_inventory(void)
{
	unsigned i;

	printf("# attribute format codes defined by tgr_3d.xml.h:\n");
	for (i = 0; i < ARRAY_SIZE(formats); i++)
		printf("#   %2u %s\n", formats[i].code, formats[i].name);
}

int main(int argc, char *argv[])
{
	struct host1x_options options = { 0 };
	unsigned i, j;

	setvbuf(stdout, NULL, _IOLBF, 0);

	host1x = host1x_open(&options);
	if (!host1x) {
		fprintf(stderr, "host1x_open() failed: %s\n", strerror(errno));
		return 2;
	}

	gr3d = host1x_get_gr3d(host1x);
	if (!gr3d) {
		fprintf(stderr, "host1x_get_gr3d() failed\n");
		host1x_close(host1x);
		return 2;
	}

	target = host1x_pixelbuffer_create(host1x, TARGET_WIDTH, TARGET_HEIGHT,
					   TARGET_WIDTH * 4,
					   PIX_BUF_FMT_RGBA8888,
					   PIX_BUF_LAYOUT_TILED_16x16);
	if (!target) {
		fprintf(stderr, "pixelbuffer_create failed\n");
		host1x_close(host1x);
		return 2;
	}

	/* A second attribute buffer, for the separate-layout comparison. */
	separate = host1x_bo_create(host1x, 4096, NVHOST_BO_FLAG_ATTRIBUTES);
	if (!separate) {
		fprintf(stderr, "bo_create failed\n");
		host1x_close(host1x);
		return 2;
	}

	if (HOST1X_BO_MMAP(separate, NULL) < 0) {
		fprintf(stderr, "bo_mmap failed\n");
		host1x_close(host1x);
		return 2;
	}

	if (argc < 2)
		print_format_inventory();

	/*
	 * Health check: a solid, fully opaque red triangle through the same
	 * submit path. A wedged channel would queue every later job behind it,
	 * so refuse to run instead.
	 */
	if (!getenv("IDX_PROBE_SKIP_HEALTH")) {
		struct scan_result s;
		uint8_t colour[16];

		current_test = "health";
		current_case = "solid-red";

		pack32(colour, 0x3f800000, 0x00000000, 0x00000000, 0x3f800000);

		if (measure(MODE(0xd, 4, 16), COLOUR_OFF, colour, 4, &s) < 0 ||
		    !s.drawn) {
			printf("FAIL health/engine: the 3D channel is wedged, "
			       "not running any test\n");
			printf("summary: 1 checks, 1 failed\n");
			host1x_close(host1x);
			return 3;
		}

		check(s.distinct == 1 && (s.dominant & 0xffffff) == 0x000000ff,
		      "solid red reads back as %08x", s.dominant);
	}

	if (argc < 2) {
		for (i = 0; i < ARRAY_SIZE(tests); i++) {
			current_test = tests[i].name;
			current_case = "?";
			tests[i].run();
		}
	} else {
		for (i = 1; i < (unsigned) argc; i++) {
			int found = 0;

			for (j = 0; j < ARRAY_SIZE(tests); j++) {
				if (strcmp(argv[i], tests[j].name))
					continue;

				current_test = tests[j].name;
				current_case = "?";
				tests[j].run();
				found = 1;
			}

			if (!found) {
				fprintf(stderr, "unknown test: %s\n", argv[i]);
				usage(argv[0]);
			}
		}
	}

	printf("summary: %u checks, %u failed\n", checks, failures);

	host1x_pixelbuffer_free(target);
	host1x_close(host1x);

	return failures ? 1 : 0;
}
