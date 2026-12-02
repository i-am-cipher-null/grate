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

/*
 * The colour link instruction at 0x300, as the two words the FIFO receives.
 * word0 names the export and carries the per-component "constant across
 * length" flags in bits 17, 21, 25 and 29; word1 names the TRAM row and carries
 * the per-component triangle-interpolation-disable flags in bits 16..19. The
 * smooth pair is the known-good one, so leaving the selection alone reproduces
 * every earlier session word for word.
 */
struct interp_cfg {
	const char *name;
	uint32_t w0, w1;
};

static const struct interp_cfg interp_cfgs[] = {
	{ "smooth",   0x00000008, 0x0000fecd },
	{ "flat-cl",  0x22220008, 0x0000fecd },
	{ "flat-dis", 0x00000008, 0x000ffecd },
};

enum { INTERP_SMOOTH = 0, INTERP_FLAT_CL, INTERP_FLAT_DIS };
static unsigned interp = INTERP_SMOOTH;

struct draw_cfg {
	unsigned pos_off;
	uint32_t pos_mode;
	unsigned col_off;
	uint32_t col_mode;
	uint32_t draw_params;
	unsigned count;
	unsigned index_off;      /* offset of the index buffer in the attributes BO */
	uint32_t draw_word;      /* DRAW_PRIMITIVES, when draw_word_valid is set */
	int draw_word_valid;
	const uint32_t *vs;
	struct host1x_bo *pos_bo;
	struct host1x_bo *col_bo;
	uint32_t link0, link1;   /* the colour link instruction at 0x300 */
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
	push(cfg->link0);
	push(cfg->link1);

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
	push_reloc(gr3d->attributes,
		   cfg->index_off ? cfg->index_off : INDEX_OFF);
	push(cfg->draw_params);
	push(cfg->draw_word_valid ? cfg->draw_word : COUNT_WORD(cfg->count));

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
	cfg->link0 = interp_cfgs[interp].w0;
	cfg->link1 = interp_cfgs[interp].w1;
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
static uint32_t pixel_in(const uint8_t *base, unsigned x, unsigned y)
{
	unsigned tiles_per_row = target->width / 16;
	unsigned px = x % 16, py = y % 16;
	unsigned long off;

	off = (unsigned long) ((y / 16) * tiles_per_row + x / 16) * 1024;
	off += (unsigned long) (px / 4) * 256 + (py / 4) * 64;
	off += (unsigned long) (py % 4) * 16 + (px % 4) * 4;

	return *(uint32_t *) (base + off);
}

static uint32_t pixel_at(unsigned x, unsigned y)
{
	return pixel_in((uint8_t *) (target->bo->ptr + target->bo->offset),
			x, y);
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

/*
 * Indexed vertex fetch.
 *
 * One allocation, explicitly partitioned: position records at 0x0000, colour
 * records at 0x4100 and index data at 0x8200, each region 0x4020 bytes for
 * 1026 records of 16 bytes. Records 0..1025 are all initialised, so no index
 * the tests use can fetch unallocated data, and the record for an index is
 * whatever the index names.
 */
#define IPOS_OFF	0x0000
#define ICOL_OFF	0x4100
#define IIDX_OFF	0x8200
#define IREC_SIZE	16
#define IREC_COUNT	1026
#define IREGION_SIZE	(IREC_COUNT * IREC_SIZE)
#define IATTR_SIZE	0x9000

/* Sample points inside the candidate corners, in the measured screen space. */
#define SAMPLE_A_X	128
#define SAMPLE_A_Y	172
#define SAMPLE_B_X	66
#define SAMPLE_B_Y	49
#define SAMPLE_C_X	189
#define SAMPLE_C_Y	49
#define SAMPLE_D_X	186
#define SAMPLE_D_Y	170
#define SAMPLE_E_X	69
#define SAMPLE_E_Y	170

static void ipos(unsigned rec, float x, float y, float z, float w)
{
	float v[4] = { x, y, z, w };

	if (rec >= IREC_COUNT ||
	    IPOS_OFF + (rec + 1) * IREC_SIZE > ICOL_OFF) {
		check(0, "position record %u out of range", rec);
		return;
	}
	memcpy((uint8_t *) gr3d->attributes->ptr + IPOS_OFF + rec * IREC_SIZE,
	       v, IREC_SIZE);
}

static void icol(unsigned rec, uint32_t r, uint32_t g, uint32_t b, uint32_t a)
{
	uint32_t v[4] = { r, g, b, a };

	if (rec >= IREC_COUNT ||
	    ICOL_OFF + (rec + 1) * IREC_SIZE > IIDX_OFF) {
		check(0, "colour record %u out of range", rec);
		return;
	}
	memcpy((uint8_t *) gr3d->attributes->ptr + ICOL_OFF + rec * IREC_SIZE,
	       v, IREC_SIZE);
}

/* Saturated vertex colours, easy to name from a corner sample. */
#define CRED	0x3f800000, 0x00000000, 0x00000000, 0x3f800000
#define CGREEN	0x00000000, 0x3f800000, 0x00000000, 0x3f800000
#define CBLUE	0x00000000, 0x00000000, 0x3f800000, 0x3f800000
#define CYELLOW	0x3f800000, 0x3f800000, 0x00000000, 0x3f800000
#define CCYAN	0x00000000, 0x3f800000, 0x3f800000, 0x3f800000
#define CMAGENTA 0x3f800000, 0x00000000, 0x3f800000, 0x3f800000
#define CORANGE	0x3f800000, 0x3f000000, 0x00000000, 0x3f800000
#define CVIOLET	0x3f000000, 0x00000000, 0x3f800000, 0x3f800000
#define CAZURE	0x00000000, 0x3f000000, 0x3f800000, 0x3f800000
#define CGREY	0x3f000000, 0x3f000000, 0x3f000000, 0x3f800000

/* 0.5,-0.5,0.5,-0.5 is the known-good triangle; the top half is the second. */
static void write_index_records(void)
{
	unsigned i;

	/* Every record starts as a copy of record 0, which is in bounds. */
	for (i = 0; i < IREC_COUNT; i++) {
		ipos(i, 0.0f, 0.5f, 0.0f, 1.0f);
		icol(i, CRED);
	}

	/* Known-good triangle. */
	ipos(0, 0.0f, 0.5f, 0.0f, 1.0f);
	ipos(1, -0.5f, -0.5f, 0.0f, 1.0f);
	ipos(2, 0.5f, -0.5f, 0.0f, 1.0f);
	icol(0, CRED);
	icol(1, CGREEN);
	icol(2, CBLUE);

	/* Second triangle sharing record 2: (0.5,-0.5), (0.5,0.5), (-0.5,0.5). */
	ipos(3, 0.5f, 0.5f, 0.0f, 1.0f);
	ipos(4, -0.5f, 0.5f, 0.0f, 1.0f);
	icol(3, CYELLOW);
	icol(4, CCYAN);

	/* Byte-order discriminator: triangle (0, 256, 512). */
	ipos(256, 0.5f, 0.5f, 0.0f, 1.0f);
	icol(256, CMAGENTA);
	ipos(512, -0.5f, 0.5f, 0.0f, 1.0f);
	icol(512, CORANGE);

	/* Byte-offset candidate: triangle (257, 258, 259), record 260 beside it. */
	/*
	 * Record 257 sits on record 258's position, so the byte-offset candidate
	 * [257,258,259] of the offset-2 discriminator is collinear and draws
	 * nothing, while the element candidate [258,259,260] is a full triangle.
	 * The two readings then differ in pixel count, not only in colours.
	 */
	ipos(257, -0.5f, -0.5f, 0.0f, 1.0f);
	ipos(258, -0.5f, -0.5f, 0.0f, 1.0f);
	ipos(259, 0.5f, -0.5f, 0.0f, 1.0f);
	ipos(260, 0.0f, 0.5f, 0.0f, 1.0f);
	icol(257, CYELLOW);
	icol(258, CCYAN);
	icol(259, CMAGENTA);
	icol(260, CGREY);

	/* Element-offset candidate: triangle (513, 769, 1025). */
	ipos(513, 0.0f, 0.5f, 0.0f, 1.0f);
	ipos(769, -0.5f, -0.5f, 0.0f, 1.0f);
	ipos(1025, 0.5f, -0.5f, 0.0f, 1.0f);
	icol(513, CORANGE);
	icol(769, CVIOLET);
	icol(1025, CAZURE);
}

static void iwrite(unsigned rel, const unsigned char *bytes, unsigned n,
		   const char *what)
{
	if (IIDX_OFF + rel + n > IATTR_SIZE || n > 0x100) {
		check(0, "%s outside the index area", what);
		return;
	}

	memcpy((uint8_t *) gr3d->attributes->ptr + IIDX_OFF + rel, bytes, n);
}

/* The five sample points: the known-good corners plus the lower two. */
static void sample5(uint32_t out[5])
{
	out[0] = pixel_at(SAMPLE_A_X, SAMPLE_A_Y);
	out[1] = pixel_at(SAMPLE_B_X, SAMPLE_B_Y);
	out[2] = pixel_at(SAMPLE_C_X, SAMPLE_C_Y);
	out[3] = pixel_at(SAMPLE_D_X, SAMPLE_D_Y);
	out[4] = pixel_at(SAMPLE_E_X, SAMPLE_E_Y);
}

static void index_draw(const char *label, unsigned ptr_rel,
		       uint32_t draw_params,
		       uint32_t draw_word, const unsigned char *index)
{
	struct draw_cfg cfg;
	struct scan_result s;
	struct bbox b;
	uint32_t v[5];
	uint8_t pb[8];
	unsigned long addr;

	current_case = label;

	known_good_cfg(&cfg);
	cfg.pos_off = IPOS_OFF;
	cfg.pos_mode = MODE(0xd, 4, IREC_SIZE);
	cfg.col_off = ICOL_OFF;
	cfg.col_mode = MODE(0xd, 4, IREC_SIZE);
	cfg.index_off = IIDX_OFF + ptr_rel;
	cfg.draw_params = draw_params;
	cfg.draw_word = draw_word;
	cfg.draw_word_valid = 1;
	cfg.count = (draw_word >> 20) + 1;

	/*
	 * Health check and submission through the established path. The index
	 * pointer is a raw relocation at the region's own offset, so nothing
	 * in this measurement goes through the driver's index setup.
	 */
	if (addressing_draw(&cfg, &s, v, label) < 0)
		return;

	sample5(v);
	surface_bbox(&b);
	addr = gr3d->attributes->offset + cfg.index_off;
	memcpy(pb, (uint8_t *) gr3d->attributes->ptr + cfg.index_off, 8);
	MEAS("%s: mode=%08x dp=%08x ptr_off=%03x gpu=%08lx idx=%02x%02x%02x "
	     "%02x%02x%02x pb=%02x%02x%02x%02x%02x%02x%02x%02x drawn=%u "
	     "bbox x %u..%u y %u..%u A=%08x B=%08x "
	     "C=%08x D=%08x E=%08x r=%u g=%u b=%u", label, cfg.draw_params,
	     cfg.draw_word, cfg.index_off, addr, index[0], index[1],
	     index[2], index[3], index[4], index[5], pb[0], pb[1], pb[2],
	     pb[3], pb[4], pb[5], pb[6], pb[7], s.drawn, b.minx,
	     b.maxx, b.miny, b.maxy, v[0], v[1], v[2], v[3], v[4], s.red,
	     s.green, s.blue);
}

/* Index areas, per the assignment's byte layout. */
static const unsigned char idx_u16_base[6] = { 0x00, 0x00, 0x01, 0x00,
					       0x02, 0x00 };
static const unsigned char idx_u8_base[3] = { 0x00, 0x01, 0x02 };
static const unsigned char idx_bswap[6] = { 0x00, 0x00, 0x00, 0x01,
					    0x00, 0x02 };
/* [257, 258, 259] if OFFSET is bytes, [513, 769, 1025] if elements. */
static const unsigned char idx_off1[8] = { 0xee, 0x01, 0x01, 0x02,
					   0x01, 0x03, 0x01, 0x04 };
/* [257, 258, 259] in bytes, [258, 259, 260] in elements. */
static const unsigned char idx_off2[10] = { 0xee, 0xee, 0x01, 0x01, 0x02,
					    0x01, 0x03, 0x01, 0x04, 0x01 };
static const unsigned char idx_count[12] = { 0x00, 0x00, 0x01, 0x00, 0x02, 0x00,
					     0x02, 0x00, 0x03, 0x00, 0x04, 0x00 };
static const unsigned char idx_perm_a[6] = { 0x02, 0x00, 0x00, 0x00,
					     0x01, 0x00 };
static const unsigned char idx_perm_b[6] = { 0x01, 0x00, 0x02, 0x00,
					     0x00, 0x00 };
static const unsigned char idx_rep0[6] = { 0x00, 0x00, 0x00, 0x00,
					   0x00, 0x00 };
static const unsigned char idx_rep2[6] = { 0x02, 0x00, 0x00, 0x00,
					   0x02, 0x00 };

#define U16PARAMS	0xec000000
#define U8PARAMS	0xdc000000
#define DP3		0x00200000

/* The baseline gate on its own: layout, records and the U16 [0,1,2] draw. */
static void test_index_base(void)
{
	uint8_t *attr = gr3d->attributes->ptr;
	unsigned i;

	MEAS("layout: bo=%u bytes pos=%04x..%04x col=%04x..%04x idx=%04x..%04x "
	     "records=%u", (unsigned) gr3d->attributes->size, IPOS_OFF,
	     IPOS_OFF + IREGION_SIZE - 1, ICOL_OFF, ICOL_OFF + IREGION_SIZE - 1,
	     IIDX_OFF, IIDX_OFF + 0xff, IREC_COUNT);

	if (gr3d->attributes->size < IATTR_SIZE || IREGION_SIZE != 0x4020) {
		check(0, "layout %u bytes, region %u",
		      (unsigned) gr3d->attributes->size, IREGION_SIZE);
		return;
	}

	fill_bo(gr3d->attributes, SENTINEL_F32);
	write_index_records();
	for (i = 0; i < 0x100; i++)
		attr[IIDX_OFF + i] = 0x00;
	iwrite(0x00, idx_u16_base, sizeof(idx_u16_base), "u16 baseline");

	index_draw("u16-012", 0x00, U16PARAMS, DP3, idx_u16_base);
}

static void test_index(void)
{
	uint8_t *attr = gr3d->attributes->ptr;
	unsigned i;

	/* Layout, logged once so the log carries the addresses used. */
	MEAS("layout: bo=%u bytes pos=%04x..%04x col=%04x..%04x idx=%04x..%04x "
	     "records=%u", (unsigned) gr3d->attributes->size, IPOS_OFF,
	     IPOS_OFF + IREGION_SIZE - 1, ICOL_OFF, ICOL_OFF + IREGION_SIZE - 1,
	     IIDX_OFF, IIDX_OFF + 0xff, IREC_COUNT);

	check(gr3d->attributes->size >= IATTR_SIZE, "allocation %u bytes",
	      (unsigned) gr3d->attributes->size);
	check(IREGION_SIZE == 0x4020, "region size %u", IREGION_SIZE);
	if (gr3d->attributes->size < IATTR_SIZE || IREGION_SIZE != 0x4020)
		return;

	fill_bo(gr3d->attributes, SENTINEL_F32);
	write_index_records();

	/* Unused index bytes decode as index 0, never as an out-of-range value. */
	for (i = 0; i < 0x100; i++)
		attr[IIDX_OFF + i] = 0x00;

	iwrite(0x00, idx_u16_base, sizeof(idx_u16_base), "u16 baseline");
	iwrite(0x20, idx_u8_base, sizeof(idx_u8_base), "u8 baseline");
	iwrite(0x40, idx_bswap, sizeof(idx_bswap), "u16 byte order");
	iwrite(0x61, idx_u16_base, sizeof(idx_u16_base), "u16 ptr+1");
	iwrite(0x82, idx_u16_base, sizeof(idx_u16_base), "u16 ptr+2");
	iwrite(0xa0, idx_off1, sizeof(idx_off1), "draw offset 1");
	iwrite(0xc0, idx_off2, sizeof(idx_off2), "draw offset 2");
	iwrite(0xe0, idx_count, sizeof(idx_count), "count sequence");
	iwrite(0x10, idx_perm_a, sizeof(idx_perm_a), "permutation a");
	iwrite(0x18, idx_perm_b, sizeof(idx_perm_b), "permutation b");
	iwrite(0x28, idx_rep0, sizeof(idx_rep0), "repeat zero");
	iwrite(0x30, idx_rep2, sizeof(idx_rep2), "repeat two");

	index_draw("u16-012", 0x00, U16PARAMS, DP3, idx_u16_base);
	index_draw("u16-201", 0x10, U16PARAMS, DP3, idx_perm_a);
	index_draw("u16-120", 0x18, U16PARAMS, DP3, idx_perm_b);
	index_draw("u16-rep0", 0x28, U16PARAMS, DP3, idx_rep0);
	index_draw("u16-rep2", 0x30, U16PARAMS, DP3, idx_rep2);
	index_draw("u16-shared", 0xe0, U16PARAMS, 0x00500000, idx_count);
	index_draw("u8-012", 0x20, U8PARAMS, DP3, idx_u8_base);
	index_draw("u16-bswap", 0x40, U16PARAMS, DP3, idx_bswap);
	index_draw("u16-ptr+1", 0x60, U16PARAMS, DP3, idx_u16_base);
	index_draw("u16-ptr+2", 0x80, U16PARAMS, DP3, idx_u16_base);
	index_draw("u16-off1", 0xa0, U16PARAMS, 0x00200001, idx_off1);
	index_draw("u16-off2", 0xc0, U16PARAMS, 0x00200002, idx_off2);
	index_draw("u16-count2", 0xe0, U16PARAMS, 0x00100000, idx_count);
	index_draw("u16-count3", 0xe0, U16PARAMS, 0x00200000, idx_count);
	index_draw("u16-count4", 0xe0, U16PARAMS, 0x00300000, idx_count);
	index_draw("u16-count5", 0xe0, U16PARAMS, 0x00400000, idx_count);
	index_draw("u16-count6", 0xe0, U16PARAMS, 0x00500000, idx_count);

	/*
	 * Control for the permutation result: the same indices with the colours of
	 * records 0 and 1 exchanged. If the corner samples move here, the sampling
	 * does see the fetched records, so a permutation that does not move them
	 * says something about index order rather than about the readback.
	 */
	icol(0, CGREEN);
	icol(1, CRED);
	index_draw("ctl-swap", 0x00, U16PARAMS, DP3, idx_u16_base);
}

/*
 * Clarification experiments: U16 pointer alignment, index byte order and
 * DRAW_PRIMITIVES.OFFSET. Every candidate sequence of each discriminator is
 * first drawn from an aligned pointer at zero offset, so a draw that shows
 * none of them is evidence about the field and not about the test data.
 */

static void index_layout_ok(void)
{
	MEAS("layout: bo=%u bytes pos=%04x..%04x col=%04x..%04x idx=%04x..%04x "
	     "records=%u", (unsigned) gr3d->attributes->size, IPOS_OFF,
	     IPOS_OFF + IREGION_SIZE - 1, ICOL_OFF, ICOL_OFF + IREGION_SIZE - 1,
	     IIDX_OFF, IIDX_OFF + 0xff, IREC_COUNT);
}

/* Sentinel fill plus an all-zero index area, then the caller's records. */
static void index_reset(void)
{
	uint8_t *attr = gr3d->attributes->ptr;
	unsigned i;

	fill_bo(gr3d->attributes, SENTINEL_F32);
	for (i = 0; i < 0x100; i++)
		attr[IIDX_OFF + i] = 0x00;
}

static int index_ready(void)
{
	if (gr3d->attributes->size < IATTR_SIZE || IREGION_SIZE != 0x4020) {
		check(0, "layout %u bytes, region %u",
		      (unsigned) gr3d->attributes->size, IREGION_SIZE);
		return 0;
	}
	index_layout_ok();
	index_reset();
	return 1;
}

/* --- A: index-pointer alignment -------------------------------------- */

/* [0,1,2], [256,512,768] and [1,2,3] as literal U16 bytes. */
static const unsigned char idx_a1[6] = { 0x00, 0x00, 0x01, 0x00, 0x02, 0x00 };
static const unsigned char idx_a2[6] = { 0x00, 0x01, 0x00, 0x02, 0x00, 0x03 };
static const unsigned char idx_a3[6] = { 0x01, 0x00, 0x02, 0x00, 0x03, 0x00 };
/*
 * 00 00 01 00 02 00 03 00 read from P is [0,1,2], from P+1 it is
 * [256,512,768], and from P+2 it is [1,2,3].
 */
static const unsigned char idx_a_odd[8] = { 0x00, 0x00, 0x01, 0x00,
					   0x02, 0x00, 0x03, 0x00 };
static const unsigned char idx_a_u8[6] = { 0x00, 0x01, 0x02, 0x00, 0x00, 0x00 };

static void write_align_records(void)
{
	write_index_records();

	/* Record 3 makes a visibly taller triangle with records 1 and 2. */
	ipos(3, -0.65f, 0.55f, 0.0f, 1.0f);
	icol(3, CYELLOW);

	/* Same positions as records 1, 2 and 3 with their own colours. */
	ipos(256, -0.5f, -0.5f, 0.0f, 1.0f);
	icol(256, CCYAN);
	ipos(512, 0.5f, -0.5f, 0.0f, 1.0f);
	icol(512, CMAGENTA);
	ipos(768, -0.65f, 0.55f, 0.0f, 1.0f);
	icol(768, CORANGE);
}

static void test_idx_align(void)
{
	if (!index_ready())
		return;
	write_align_records();

	iwrite(0x00, idx_a1, sizeof(idx_a1), "A1 [0,1,2]");
	iwrite(0x10, idx_a2, sizeof(idx_a2), "A2 [256,512,768]");
	iwrite(0x20, idx_a3, sizeof(idx_a3), "A3 [1,2,3]");
	iwrite(0x40, idx_a_odd, sizeof(idx_a_odd), "odd-pointer payload");
	iwrite(0x62, idx_a1, sizeof(idx_a1), "u16 pointer +2 payload");
	iwrite(0x81, idx_a_u8, sizeof(idx_a_u8), "u8 pointer +1 payload");

	/* Controls: each candidate must render before the odd pointer is read. */
	index_draw("A1-u16-012", 0x00, U16PARAMS, DP3, idx_a1);
	index_draw("A2-u16-hi", 0x10, U16PARAMS, DP3, idx_a2);
	index_draw("A3-u16-123", 0x20, U16PARAMS, DP3, idx_a3);

	/* The discriminator: pointer one byte past the payload. */
	index_draw("A4-u16-ptr+1", 0x41, U16PARAMS, DP3, idx_a_odd);

	/* Pointer path controls, no draw-level offset in any of these. */
	index_draw("A5-u16-ptr+2", 0x62, U16PARAMS, DP3, idx_a1);
	index_draw("A6-u8-ptr+1", 0x81, U8PARAMS, DP3, idx_a_u8);
}

/* --- B: index byte order --------------------------------------------- */

/* [0,1,2] and the same bytes as [0,256,512] read little-endian. */
static const unsigned char idx_b_lo[6] = { 0x00, 0x00, 0x01, 0x00, 0x02, 0x00 };
static const unsigned char idx_b_hi[6] = { 0x00, 0x00, 0x00, 0x01, 0x00, 0x02 };

static void write_order_records(void)
{
	write_index_records();

	/* 256 sits on record 1's position, 512 on record 2's. */
	ipos(256, -0.5f, -0.5f, 0.0f, 1.0f);
	icol(256, CMAGENTA);
	ipos(512, 0.5f, -0.5f, 0.0f, 1.0f);
	icol(512, CORANGE);
}

static void test_idx_order(void)
{
	if (!index_ready())
		return;
	write_order_records();

	iwrite(0x00, idx_b_lo, sizeof(idx_b_lo), "B1 [0,1,2]");
	iwrite(0x10, idx_b_hi, sizeof(idx_b_hi), "B2 [0,256,512]");
	iwrite(0x40, idx_b_hi, sizeof(idx_b_hi), "ambiguous payload");

	/*
	 * Both candidates are drawn directly first: they share geometry, so the
	 * only difference in the readback is which colours reach the corners.
	 */
	index_draw("B1-u16-012", 0x00, U16PARAMS, DP3, idx_b_lo);
	index_draw("B2-u16-0-256-512", 0x10, U16PARAMS, DP3, idx_b_hi);

	/*
	 * 00 00 00 01 00 02: little-endian is [0,256,512] and big-endian is
	 * [0,1,2]. Whichever colour signature comes back names the byte order.
	 */
	index_draw("B3-u16-bytes", 0x40, U16PARAMS, DP3, idx_b_hi);
}

/* --- C: DRAW_PRIMITIVES.OFFSET --------------------------------------- */

/* 00 00 02 00 04 00 01 00 03 00 is [0,2,4,1,3]. */
static const unsigned char idx_c_range[10] = { 0x00, 0x00, 0x02, 0x00, 0x04, 0x00,
					       0x01, 0x00, 0x03, 0x00 };
static const unsigned char idx_c_u8[6] = { 0x00, 0x02, 0x04, 0x01, 0x03, 0x00 };

static const unsigned char idx_c0[6] = { 0x00, 0x00, 0x02, 0x00, 0x04, 0x00 };
static const unsigned char idx_c1[6] = { 0x00, 0x02, 0x00, 0x04, 0x00, 0x01 };
static const unsigned char idx_c2[6] = { 0x02, 0x00, 0x04, 0x00, 0x01, 0x00 };
static const unsigned char idx_c3[6] = { 0x01, 0x00, 0x03, 0x00, 0x05, 0x00 };
static const unsigned char idx_c4[6] = { 0x04, 0x00, 0x01, 0x00, 0x03, 0x00 };
static const unsigned char idx_c5[6] = { 0x02, 0x00, 0x04, 0x00, 0x06, 0x00 };

static const unsigned char idx_c0_u8[6] = { 0x00, 0x02, 0x04, 0, 0, 0 };
static const unsigned char idx_c2_u8[6] = { 0x02, 0x04, 0x01, 0, 0, 0 };
static const unsigned char idx_c3_u8[6] = { 0x01, 0x03, 0x05, 0, 0, 0 };
static const unsigned char idx_c4_u8[6] = { 0x04, 0x01, 0x03, 0, 0, 0 };
static const unsigned char idx_c5_u8[6] = { 0x02, 0x04, 0x06, 0, 0, 0 };

static void write_offset_records(void)
{
	unsigned i;

	for (i = 0; i < IREC_COUNT; i++) {
		ipos(i, 0.0f, 0.5f, 0.0f, 1.0f);
		icol(i, CRED);
	}

	ipos(0, -0.65f, -0.55f, 0.0f, 1.0f);
	ipos(1, 0.65f, -0.55f, 0.0f, 1.0f);
	ipos(2, -0.65f, 0.55f, 0.0f, 1.0f);
	ipos(3, 0.65f, 0.55f, 0.0f, 1.0f);
	ipos(4, 0.0f, -0.75f, 0.0f, 1.0f);
	ipos(5, 0.0f, 0.75f, 0.0f, 1.0f);
	ipos(6, 0.85f, 0.0f, 0.0f, 1.0f);

	icol(0, CRED);
	icol(1, CGREEN);
	icol(2, CBLUE);
	icol(3, CYELLOW);
	icol(4, CCYAN);
	icol(5, CMAGENTA);
	icol(6, CORANGE);

	/* Record 512 repeats record 0, 1024 repeats record 2, 256 repeats 4. */
	ipos(512, -0.65f, -0.55f, 0.0f, 1.0f);
	icol(512, CAZURE);
	ipos(1024, -0.65f, 0.55f, 0.0f, 1.0f);
	icol(1024, CGREY);
	ipos(256, 0.0f, -0.75f, 0.0f, 1.0f);
	icol(256, CVIOLET);
}

static void test_idx_offset(void)
{
	if (!index_ready())
		return;
	write_offset_records();

	/* The sweep payloads, then the direct controls beside them. */
	iwrite(0x00, idx_c_range, sizeof(idx_c_range), "u16 sweep [0,2,4,1,3]");
	iwrite(0x20, idx_c_u8, sizeof(idx_c_u8), "u8 sweep [0,2,4,1,3]");
	iwrite(0x30, idx_c0, sizeof(idx_c0), "C0 [0,2,4]");
	iwrite(0x38, idx_c1, sizeof(idx_c1), "C1 [512,1024,256]");
	iwrite(0x40, idx_c2, sizeof(idx_c2), "C2 [2,4,1]");
	iwrite(0x48, idx_c3, sizeof(idx_c3), "C3 [1,3,5]");
	iwrite(0x50, idx_c4, sizeof(idx_c4), "C4 [4,1,3]");
	iwrite(0x58, idx_c5, sizeof(idx_c5), "C5 [2,4,6]");
	iwrite(0x60, idx_c0_u8, sizeof(idx_c0_u8), "C0-u8");
	iwrite(0x68, idx_c2_u8, sizeof(idx_c2_u8), "C2-u8");
	iwrite(0x70, idx_c3_u8, sizeof(idx_c3_u8), "C3-u8");
	iwrite(0x78, idx_c4_u8, sizeof(idx_c4_u8), "C4-u8");
	iwrite(0x80, idx_c5_u8, sizeof(idx_c5_u8), "C5-u8");

	/* Aligned, zero-offset controls: every candidate must render here. */
	index_draw("C0-u16-024", 0x30, U16PARAMS, DP3, idx_c0);
	index_draw("C1-u16-hi", 0x38, U16PARAMS, DP3, idx_c1);
	index_draw("C2-u16-241", 0x40, U16PARAMS, DP3, idx_c2);
	index_draw("C3-u16-135", 0x48, U16PARAMS, DP3, idx_c3);
	index_draw("C4-u16-413", 0x50, U16PARAMS, DP3, idx_c4);
	index_draw("C5-u16-246", 0x58, U16PARAMS, DP3, idx_c5);
	index_draw("C0-u8-024", 0x60, U8PARAMS, DP3, idx_c0_u8);
	index_draw("C2-u8-241", 0x68, U8PARAMS, DP3, idx_c2_u8);
	index_draw("C3-u8-135", 0x70, U8PARAMS, DP3, idx_c3_u8);
	index_draw("C4-u8-413", 0x78, U8PARAMS, DP3, idx_c4_u8);
	index_draw("C5-u8-246", 0x80, U8PARAMS, DP3, idx_c5_u8);

	/* Pointer fixed at 0x00; only the draw word changes. */
	index_draw("D1-u16-off0", 0x00, U16PARAMS, 0x00200000, idx_c_range);
	index_draw("D2-u16-off1", 0x00, U16PARAMS, 0x00200001, idx_c_range);
	index_draw("D3-u16-off2", 0x00, U16PARAMS, 0x00200002, idx_c_range);

	/* Pointer fixed at 0x20, U8: byte and element offsets coincide. */
	index_draw("D4-u8-off0", 0x20, U8PARAMS, 0x00200000, idx_c_u8);
	index_draw("D5-u8-off1", 0x20, U8PARAMS, 0x00200001, idx_c_u8);
	index_draw("D6-u8-off2", 0x20, U8PARAMS, 0x00200002, idx_c_u8);
}

/* ------------------------------------------------------------------ */
/* Non-indexed vertex selection                                        */
/* ------------------------------------------------------------------ */

/*
 * Non-indexed draws keep the known-good attribute configuration and change
 * only DRAW_PARAMS.INDEX_MODE (bits 28..29) to 0. Every other high bit is the
 * one the indexed baseline measured.
 */
#define NONIDXPARAMS	0xcc000000

#define INDEX_MODE_OF(w)	(((w) >> 28) & 3u)
#define FIRST_OF(w)		((w) & 0x00ffffffu)
#define OFFSET_OF(w)		((w) & 0x000fffffu)
#define COUNT_OF(w)		(((w) >> 20) + 1u)

/*
 * The assignment's record table. Records 0..2 are the known-good baseline
 * records (write_index_records writes them unchanged), records 3..6 make the
 * five consecutive three-vertex sequences non-degenerate, and 256..258 repeat
 * the positions of 0..2 with different colours so FIRST = 256 stays
 * recognisable as geometry as well as as colour.
 */
static void write_nonindexed_records(void)
{
	write_index_records();

	ipos(3, 0.78f, -0.70f, 0.0f, 1.0f);
	ipos(4, 0.92f, 0.55f, 0.0f, 1.0f);
	ipos(5, 0.72f, 0.90f, 0.0f, 1.0f);
	ipos(6, 0.35f, 0.20f, 0.0f, 1.0f);
	/* Distinct saturated colours, none of them the colour of 0..2. */
	 icol(3, CYELLOW);
	 icol(4, CCYAN);
	 icol(5, CMAGENTA);
	 icol(6, CORANGE);

	/* Same positions as records 0..2, different colours. */
	ipos(256, 0.0f, 0.5f, 0.0f, 1.0f);
	ipos(257, -0.5f, -0.5f, 0.0f, 1.0f);
	ipos(258, 0.5f, -0.5f, 0.0f, 1.0f);
	 icol(256, CVIOLET);
	 icol(257, CAZURE);
	 icol(258, CGREY);
}

static const uint16_t nidx_012[3] = { 0, 1, 2 };
static const uint16_t nidx_123[3] = { 1, 2, 3 };
static const uint16_t nidx_234[3] = { 2, 3, 4 };
static const uint16_t nidx_345[3] = { 3, 4, 5 };
static const uint16_t nidx_456[3] = { 4, 5, 6 };
static const uint16_t nidx_hi[3] = { 256, 257, 258 };
static const uint16_t nidx_desc[3] = { 5, 4, 3 };
static const uint16_t nidx_six[6] = { 0, 1, 2, 3, 4, 5 };

/* Little-endian U16 index payload, at rel bytes into the index area. */
static void iwrite_u16(unsigned rel, const uint16_t *idx, unsigned n,
		       const char *what)
{
	unsigned char buf[32];
	unsigned i;

	if (n > ARRAY_SIZE(buf) / 2) {
		check(0, "%s: %u indices do not fit", what, n);
		return;
	}

	for (i = 0; i < n; i++) {
		buf[2 * i] = idx[i] & 0xff;
		buf[2 * i + 1] = idx[i] >> 8;
	}
	iwrite(rel, buf, 2 * n, what);
}

/* Fixed index slots, so every non-indexed case keeps the same pointer. */
#define NI_REF0	0x00
#define NI_REF1	0x10
#define NI_REF2	0x20
#define NI_REF3	0x30
#define NI_REF4	0x40
#define NI_REF256 0x50
#define NI_REF543 0x60
#define NI_REF6	0x70

/*
 * The records every case below can select, as the raw words the fetch reads.
 * Logged once per process so the log carries the input data, not only the
 * offsets that name it.
 */
static void dump_nonindexed_records(void)
{
	static const unsigned recs[] = { 0, 1, 2, 3, 4, 5, 6, 256, 257, 258 };
	const uint8_t *pos = (const uint8_t *) gr3d->attributes->ptr + IPOS_OFF;
	const uint8_t *col = (const uint8_t *) gr3d->attributes->ptr + ICOL_OFF;
	unsigned i;

	for (i = 0; i < ARRAY_SIZE(recs); i++) {
		const uint32_t *p = (const uint32_t *)
			(pos + (unsigned long) recs[i] * IREC_SIZE);
		const uint32_t *c = (const uint32_t *)
			(col + (unsigned long) recs[i] * IREC_SIZE);

		MEAS("record %u: pos=%08x %08x %08x %08x "
		     "col=%08x %08x %08x %08x", recs[i], p[0], p[1], p[2],
		     p[3], c[0], c[1], c[2], c[3]);
	}
}

static int nonindexed_setup(void)
{
	if (!index_ready())
		return 0;

	write_nonindexed_records();
	dump_nonindexed_records();
	iwrite_u16(NI_REF0, nidx_012, 3, "REF0");
	iwrite_u16(NI_REF1, nidx_123, 3, "REF1");
	iwrite_u16(NI_REF2, nidx_234, 3, "REF2");
	iwrite_u16(NI_REF3, nidx_345, 3, "REF3");
	iwrite_u16(NI_REF4, nidx_456, 3, "REF4");
	iwrite_u16(NI_REF256, nidx_hi, 3, "REF256");
	iwrite_u16(NI_REF543, nidx_desc, 3, "REF543");
	iwrite_u16(NI_REF6, nidx_six, 6, "REF6");

	return 1;
}

struct vsig {
	unsigned drawn;
	struct bbox b;
	uint32_t v[5];
	uint64_t hash;
};

#define MAX_REFS	16
static struct {
	const char *name;
	struct vsig sig;
} refs[MAX_REFS];
static unsigned ref_count;
static unsigned submissions;

static void ref_clear(void)
{
	ref_count = 0;
}

/*
 * The whole readback as one 64-bit FNV-1a value. Two draws that match here,
 * in pixel count and in bounding box, have produced the same surface; the
 * index-pointer experiment additionally memcmps the saved bytes.
 */
static uint64_t surface_hash(void)
{
	const uint8_t *p = target->bo->ptr + target->bo->offset;
	size_t n = (size_t) target->pitch * target->height;
	uint64_t h = 1469598103934665603ull;
	size_t i;

	HOST1X_BO_INVALIDATE(target->bo, target->bo->offset, n);

	for (i = 0; i < n; i++) {
		h ^= p[i];
		h *= 1099511628211ull;
	}

	return h;
}

static uint8_t surface_snap[TARGET_WIDTH * TARGET_HEIGHT * 4];

static size_t surface_bytes(void)
{
	return (size_t) target->pitch * target->height;
}

static void surface_save(void)
{
	size_t n = surface_bytes();

	if (n != sizeof(surface_snap)) {
		check(0, "surface %u bytes, snapshot %u", (unsigned) n,
		      (unsigned) sizeof(surface_snap));
		return;
	}

	HOST1X_BO_INVALIDATE(target->bo, target->bo->offset, n);
	memcpy(surface_snap, target->bo->ptr + target->bo->offset, n);
}

static int surface_same(void)
{
	size_t n = surface_bytes();

	if (n != sizeof(surface_snap))
		return 0;

	HOST1X_BO_INVALIDATE(target->bo, target->bo->offset, n);

	return !memcmp(surface_snap, target->bo->ptr + target->bo->offset, n);
}

/*
 * Lists the pixels in which the current surface differs from the saved one, so
 * that a same-count, same-bbox but different-hash result is a located set of
 * pixels rather than an unexplained digest.
 */
static void surface_diff(const char *label)
{
	unsigned x, y, n = 0;

	for (y = 0; y < target->height; y++) {
		for (x = 0; x < target->width; x++) {
			uint32_t got = pixel_at(x, y);
			uint32_t want = pixel_in(surface_snap, x, y);

			if (got == want)
				continue;

			if (n < 8)
				MEAS("%s: pixel %u,%u got %08x want %08x",
				     label, x, y, got, want);
			n++;
		}
	}

	MEAS("%s: %u of %u pixels differ", label, n,
	     target->width * target->height);
}

/*
 * One submission through the established path. pos_delta and col_delta are
 * byte adjustments to the two attribute pointers; index_rel and idx only
 * describe the index buffer, which stays populated in non-indexed mode so the
 * experiment can show whether it is read at all.
 */
static int vsig_draw(const char *label, uint32_t params, uint32_t draw_word,
		     unsigned index_rel, int pos_delta, int col_delta,
		     const uint16_t *idx, unsigned nidx, struct vsig *out)
{
	struct draw_cfg cfg;
	struct scan_result s;
	unsigned long addr;
	uint8_t pb[8];
	char idxbuf[80];
	unsigned used = 0, i;

	current_case = label;

	known_good_cfg(&cfg);
	cfg.pos_off = IPOS_OFF + pos_delta;
	cfg.pos_mode = MODE(0xd, 4, IREC_SIZE);
	cfg.col_off = ICOL_OFF + col_delta;
	cfg.col_mode = MODE(0xd, 4, IREC_SIZE);
	cfg.index_off = IIDX_OFF + index_rel;
	cfg.draw_params = params;
	cfg.draw_word = draw_word;
	cfg.draw_word_valid = 1;
	cfg.count = COUNT_OF(draw_word);

	for (i = 0; i < 5; i++)
		out->v[i] = 0;
	memset(&out->b, 0, sizeof(out->b));
	out->drawn = 0;
	out->hash = 0;

	if (addressing_draw(&cfg, &s, out->v, label) < 0)
		return -1;

	submissions++;
	sample5(out->v);
	surface_bbox(&out->b);
	out->drawn = s.drawn;
	out->hash = surface_hash();

	addr = gr3d->attributes->offset + cfg.index_off;
	memcpy(pb, (uint8_t *) gr3d->attributes->ptr + cfg.index_off, 8);

	idxbuf[0] = '\0';
	for (i = 0; i < nidx; i++)
		used += snprintf(idxbuf + used, sizeof(idxbuf) - used, "%s%u",
				 i ? "," : "", idx[i]);

	MEAS("mode=%08x im=%u first=%u dp=%08x count=%u off=%u "
	     "pos=%04x:%08x col=%04x:%08x idxptr=%04x gpu=%08lx "
	     "pb=%02x%02x%02x%02x%02x%02x%02x%02x idx=[%s] "
	     "drawn=%u bbox x %u..%u y %u..%u A=%08x B=%08x C=%08x "
	     "D=%08x E=%08x r=%u g=%u b=%u hash=%016llx",
	     params, INDEX_MODE_OF(params), FIRST_OF(params), draw_word,
	     COUNT_OF(draw_word), OFFSET_OF(draw_word), cfg.pos_off,
	     cfg.pos_mode, cfg.col_off, cfg.col_mode, cfg.index_off, addr,
	     pb[0], pb[1], pb[2], pb[3], pb[4], pb[5], pb[6], pb[7],
	     idxbuf, out->drawn, out->b.minx, out->b.maxx, out->b.miny,
	     out->b.maxy, out->v[0], out->v[1], out->v[2], out->v[3], out->v[4],
	     s.red, s.green, s.blue, (unsigned long long) out->hash);

	return 0;
}

static int sig_same(const struct vsig *a, const struct vsig *b)
{
	return a->hash == b->hash && a->drawn == b->drawn &&
	       a->b.minx == b->b.minx && a->b.maxx == b->b.maxx &&
	       a->b.miny == b->b.miny && a->b.maxy == b->b.maxy;
}

static int ref_keep(const char *name, const struct vsig *out)
{
	if (ref_count >= MAX_REFS) {
		check(0, "reference table full at %s", name);
		return -1;
	}

	refs[ref_count].name = name;
	refs[ref_count].sig = *out;
	ref_count++;

	return 0;
}

/* Draws an indexed control and keeps its signature for the comparisons. */
static int ref_draw(const char *name, uint32_t params, unsigned rel,
		    int pos_delta, int col_delta, const uint16_t *idx,
		    unsigned n, struct vsig *out)
{
	if (vsig_draw(name, params, DP3, rel, pos_delta, col_delta, idx, n,
		      out) < 0)
		return -1;

	return ref_keep(name, out);
}

/* Same, for a control whose draw word is not the three-vertex DP3. */
static int ref_draw_word(const char *name, uint32_t params,
			 uint32_t draw_word, unsigned rel, const uint16_t *idx,
			 unsigned n, struct vsig *out)
{
	if (vsig_draw(name, params, draw_word, rel, 0, 0, idx, n, out) < 0)
		return -1;

	return ref_keep(name, out);
}

/* Names of the references this result reproduced, in reference order. */
static void matched_names(const struct vsig *got, char *buf, size_t len)
{
	unsigned i, used = 0;

	buf[0] = '\0';
	for (i = 0; i < ref_count; i++) {
		if (sig_same(got, &refs[i].sig))
			used += snprintf(buf + used, len - used, "%s%s",
					 used ? "," : "", refs[i].name);
	}

	if (!used)
		snprintf(buf, len, "none");
}

/*
 * Prints this case against every reference drawn in this process. Which
 * candidate a configuration selected is the measurement, so a difference from
 * the expected one is recorded, not failed: only the gate and the setup
 * invariants are checks. A reference is listed as matching only when pixels,
 * bounding box and the whole-surface hash all agree.
 */
static void compare(const char *label, const struct vsig *got,
		    const char *expected, const char *note)
{
	char buf[240], names[80];
	unsigned used = 0, i;

	buf[0] = '\0';
	for (i = 0; i < ref_count; i++) {
		used += snprintf(buf + used, sizeof(buf) - used, "%s%s:%s",
				 i ? " " : "", refs[i].name,
				 sig_same(got, &refs[i].sig) ? "match" : "differ");
	}

	matched_names(got, names, sizeof(names));

	MEAS("%s: cmp expected=%s %s matched=%s%s%s", label,
	     expected ? expected : "-", buf, names, note ? " note=" : "",
	     note ? note : "");
}

/* Assignment §3: the indexed reference signatures. */
static void test_nonindexed_refs(void)
{
	static const struct {
		const char *name;
		unsigned rel;
		const uint16_t *idx;
	} ctl[] = {
		{ "REF0", NI_REF0, nidx_012 },
		{ "REF1", NI_REF1, nidx_123 },
		{ "REF2", NI_REF2, nidx_234 },
		{ "REF3", NI_REF3, nidx_345 },
		{ "REF4", NI_REF4, nidx_456 },
		{ "REF256", NI_REF256, nidx_hi },
	};
	struct vsig s;
	unsigned i, j;
	int distinct = 1;

	if (!nonindexed_setup())
		return;

	ref_clear();
	for (i = 0; i < ARRAY_SIZE(ctl); i++) {
		if (ref_draw(ctl[i].name, U16PARAMS, ctl[i].rel, 0, 0,
			     ctl[i].idx, 3, &s) < 0)
			return;

		check(s.drawn > 0, "%s drew %u pixels, bbox x %u..%u y %u..%u",
		      ctl[i].name, s.drawn, s.b.minx, s.b.maxx, s.b.miny,
		      s.b.maxy);
	}

	for (i = 0; i < ref_count; i++) {
		for (j = i + 1; j < ref_count; j++) {
			if (sig_same(&refs[i].sig, &refs[j].sig)) {
				MEAS("reference collision %s == %s",
				     refs[i].name, refs[j].name);
				distinct = 0;
			}
		}
	}

	check(distinct, "the %u references are mutually distinct", ref_count);
	MEAS("health=ok submissions=%u refs=%u", submissions, ref_count);
}

/*
 * §4 and §5: the non-indexed baseline gate, then FIRST. FIRST is varied alone,
 * with the draw offset at zero and the attribute pointers unchanged, and each
 * result is compared against the indexed control for the records the additive
 * rule would select.
 */
static void test_nonindexed_base(void)
{
	struct vsig ref, got;
	int gate;

	if (!nonindexed_setup())
		return;

	ref_clear();
	if (ref_draw("REF0", U16PARAMS, NI_REF0, 0, 0, nidx_012, 3, &ref) < 0)
		return;
	surface_save();

	if (vsig_draw("NI-first0", NONIDXPARAMS, DP3, NI_REF0, 0, 0,
		      nidx_012, 3, &got) < 0)
		return;

	gate = sig_same(&got, &ref) && surface_same();
	compare("NI-first0", &got, "REF0", "gate");

	check(gate, "FIRST=0 OFFSET=0 in non-indexed mode reproduces REF0 "
	      "byte for byte (hash %016llx vs %016llx)",
	      (unsigned long long) got.hash, (unsigned long long) ref.hash);

	MEAS("health=ok submissions=%u gate=%s", submissions,
	     gate ? "pass" : "fail");
}

static void test_nonindexed_first(void)
{
	static const struct {
		const char *name;
		uint32_t params;
		const char *ref;
		unsigned rel;
		const uint16_t *idx;
	} cases[] = {
		{ "FIRST0", 0xcc000000, "REF0", NI_REF0, nidx_012 },
		{ "FIRST1", 0xcc000001, "REF1", NI_REF1, nidx_123 },
		{ "FIRST2", 0xcc000002, "REF2", NI_REF2, nidx_234 },
		{ "FIRST3", 0xcc000003, "REF3", NI_REF3, nidx_345 },
		{ "FIRST256", 0xcc000100, "REF256", NI_REF256, nidx_hi },
	};
	struct vsig s, got;
	unsigned i;

	if (!nonindexed_setup())
		return;

	ref_clear();
	for (i = 0; i < ARRAY_SIZE(cases); i++) {
		if (ref_draw(cases[i].ref, U16PARAMS, cases[i].rel, 0, 0,
			     cases[i].idx, 3, &s) < 0)
			return;
	}

	for (i = 0; i < ARRAY_SIZE(cases); i++) {
		char names[80];

		if (vsig_draw(cases[i].name, cases[i].params, DP3, NI_REF0, 0, 0,
			      nidx_012, 3, &got) < 0)
			return;

		compare(cases[i].name, &got, cases[i].ref, NULL);
		matched_names(&got, names, sizeof(names));
		MEAS("FIRST %u -> %s", FIRST_OF(cases[i].params), names);
	}

	MEAS("health=ok submissions=%u", submissions);
}

/* §6: DRAW_PRIMITIVES.OFFSET with FIRST held at zero. */
static void test_nonindexed_offset(void)
{
	static const struct {
		const char *name;
		uint32_t draw_word;
		const char *ref;
		unsigned rel;
		const uint16_t *idx;
	} cases[] = {
		{ "OFFSET0", 0x00200000, "REF0", NI_REF0, nidx_012 },
		{ "OFFSET1", 0x00200001, "REF1", NI_REF1, nidx_123 },
		{ "OFFSET2", 0x00200002, "REF2", NI_REF2, nidx_234 },
	};
	struct vsig s, got;
	unsigned i;

	if (!nonindexed_setup())
		return;

	ref_clear();
	for (i = 0; i < ARRAY_SIZE(cases); i++) {
		if (ref_draw(cases[i].ref, U16PARAMS, cases[i].rel, 0, 0,
			     cases[i].idx, 3, &s) < 0)
			return;
	}

	for (i = 0; i < ARRAY_SIZE(cases); i++) {
		char names[80];

		if (vsig_draw(cases[i].name, NONIDXPARAMS, cases[i].draw_word,
			      NI_REF0, 0, 0, nidx_012, 3, &got) < 0)
			return;

		compare(cases[i].name, &got, cases[i].ref, NULL);
		matched_names(&got, names, sizeof(names));
		MEAS("OFFSET %u -> %s", OFFSET_OF(cases[i].draw_word), names);
	}

	MEAS("health=ok submissions=%u", submissions);
}

/* §7: FIRST and OFFSET together. */
static void test_nonindexed_combo(void)
{
	static const struct {
		const char *name;
		uint32_t params;
		uint32_t draw_word;
		const char *ref;
		unsigned rel;
		const uint16_t *idx;
	} cases[] = {
		{ "COMBO11", 0xcc000001, 0x00200001, "REF2", NI_REF2, nidx_234 },
		{ "COMBO21", 0xcc000002, 0x00200001, "REF3", NI_REF3, nidx_345 },
		{ "COMBO12", 0xcc000001, 0x00200002, "REF3", NI_REF3, nidx_345 },
	};
	struct vsig s, got;
	unsigned i;

	if (!nonindexed_setup())
		return;

	/*
	 * REF1..REF4, not only the three candidate references: the measured
	 * FIRST=0 result makes [1,2,3] a candidate for COMBO11 as well, and a
	 * table that cannot express it would log a match as "none".
	 */
	ref_clear();
	if (ref_draw("REF1", U16PARAMS, NI_REF1, 0, 0, nidx_123, 3, &s) < 0 ||
	    ref_draw("REF2", U16PARAMS, NI_REF2, 0, 0, nidx_234, 3, &s) < 0 ||
	    ref_draw("REF3", U16PARAMS, NI_REF3, 0, 0, nidx_345, 3, &s) < 0 ||
	    ref_draw("REF4", U16PARAMS, NI_REF4, 0, 0, nidx_456, 3, &s) < 0)
		return;

	for (i = 0; i < ARRAY_SIZE(cases); i++) {
		char names[80];

		if (vsig_draw(cases[i].name, cases[i].params, cases[i].draw_word,
			      NI_REF0, 0, 0, nidx_012, 3, &got) < 0)
			return;

		compare(cases[i].name, &got, cases[i].ref, NULL);
		matched_names(&got, names, sizeof(names));
		MEAS("first=%u offset=%u -> %s", FIRST_OF(cases[i].params),
		     OFFSET_OF(cases[i].draw_word), names);
	}

	MEAS("health=ok submissions=%u", submissions);
}

/*
 * §8: FIRST against the byte-granular attribute pointer adjustments. The
 * asymmetric case is the one that separates a vertex number shared by both
 * attributes from a position-only adjustment.
 */
static void test_nonindexed_ptrs(void)
{
	struct vsig ref0, ref1, ref2, ref0c, base, first, shift, combined, asym;

	if (!nonindexed_setup())
		return;

	/*
	 * REF0C is the indexed control for the asymmetric case: records 0,1,2
	 * for position, with the colour pointer one record further on, so that
	 * positions come from 0,1,2 and colours from 1,2,3.
	 */
	ref_clear();
	if (ref_draw("REF0", U16PARAMS, NI_REF0, 0, 0, nidx_012, 3, &ref0) < 0 ||
	    ref_draw("REF1", U16PARAMS, NI_REF1, 0, 0, nidx_123, 3, &ref1) < 0 ||
	    ref_draw("REF2", U16PARAMS, NI_REF2, 0, 0, nidx_234, 3, &ref2) < 0 ||
	    ref_draw("REF0C", U16PARAMS, NI_REF0, 0, 16, nidx_012, 3,
		     &ref0c) < 0)
		return;

	if (vsig_draw("PTR_BASE", NONIDXPARAMS, DP3, NI_REF0, 0, 0,
		      nidx_012, 3, &base) < 0 ||
	    vsig_draw("PTR_FIRST", 0xcc000001, DP3, NI_REF0, 0, 0,
		      nidx_012, 3, &first) < 0 ||
	    vsig_draw("PTR_SHIFT", NONIDXPARAMS, DP3, NI_REF0, 16, 16,
		      nidx_012, 3, &shift) < 0 ||
	    vsig_draw("PTR_COMBINED", 0xcc000001, DP3, NI_REF0, 16, 16,
		      nidx_012, 3, &combined) < 0 ||
	    vsig_draw("PTR_ASYM", 0xcc000001, DP3, NI_REF0, 0, 16,
		      nidx_012, 3, &asym) < 0)
		return;

	compare("PTR_BASE", &base, "REF0", NULL);
	compare("PTR_FIRST", &first, "REF1", NULL);
	compare("PTR_SHIFT", &shift, "REF1", NULL);
	compare("PTR_COMBINED", &combined, "REF2", NULL);
	compare("PTR_ASYM", &asym, "REF0C",
		"REF0 would mean the colour pointer offset did not apply");

	MEAS("PTR_FIRST vs PTR_SHIFT: %s (hash %016llx vs %016llx)",
	     sig_same(&first, &shift) ? "identical" : "different",
	     (unsigned long long) first.hash, (unsigned long long) shift.hash);
	MEAS("health=ok submissions=%u", submissions);
}

/* §9: draw counts one through six, with FIRST and OFFSET at zero. */
static void test_nonindexed_count(void)
{
	static const struct {
		const char *name;
		unsigned count;
		uint32_t draw_word;
		const char *ref;
	} cases[] = {
		{ "COUNT1", 1, 0x00000000, NULL },
		{ "COUNT2", 2, 0x00100000, NULL },
		{ "COUNT3", 3, 0x00200000, "REF0" },
		{ "COUNT4", 4, 0x00300000, "REF0" },
		{ "COUNT5", 5, 0x00400000, "REF0" },
		{ "COUNT6", 6, 0x00500000, "REF6" },
	};
	struct vsig ref0, ref6, cnt[6];
	unsigned i;

	if (!nonindexed_setup())
		return;

	ref_clear();
	if (ref_draw("REF0", U16PARAMS, NI_REF0, 0, 0, nidx_012, 3, &ref0) < 0)
		return;
	if (ref_draw_word("REF6", U16PARAMS, 0x00500000, NI_REF6, nidx_six, 6,
			  &ref6) < 0)
		return;
	surface_save();

	for (i = 0; i < ARRAY_SIZE(cases); i++) {
		char names[80];

		if (vsig_draw(cases[i].name, NONIDXPARAMS,
			      cases[i].draw_word, NI_REF0, 0, 0, nidx_012, 3,
			      &cnt[i]) < 0)
			return;

		compare(cases[i].name, &cnt[i], cases[i].ref, NULL);
		matched_names(&cnt[i], names, sizeof(names));
		MEAS("count %u -> %s", cases[i].count, names);
	}

	if (!sig_same(&cnt[5], &ref6))
		surface_diff("COUNT6-vs-REF6");

	/* Counts 1 and 2 cannot complete a triangle. */
	for (i = 0; i < 2; i++)
		MEAS("COUNT%u: drawn=%u bbox x %u..%u y %u..%u %s", i + 1,
		     cnt[i].drawn, cnt[i].b.minx, cnt[i].b.maxx, cnt[i].b.miny,
		     cnt[i].b.maxy, cnt[i].drawn ? "non-empty" : "empty");

	MEAS("health=ok submissions=%u", submissions);
}

/* §10: the index buffer must not select the non-indexed vertices. */
static void test_nonindexed_idxptr(void)
{
	struct vsig ref0, ref543, a, b;
	int same;

	if (!nonindexed_setup())
		return;

	ref_clear();
	if (ref_draw("REF0", U16PARAMS, NI_REF0, 0, 0, nidx_012, 3, &ref0) < 0)
		return;
	if (ref_draw("REF543", U16PARAMS, NI_REF543, 0, 0, nidx_desc, 3,
		     &ref543) < 0)
		return;

	if (vsig_draw("NI-ptr-012", NONIDXPARAMS, DP3, NI_REF0, 0, 0,
		      nidx_012, 3, &a) < 0)
		return;
	surface_save();

	if (vsig_draw("NI-ptr-543", NONIDXPARAMS, DP3, NI_REF543, 0, 0,
		      nidx_desc, 3, &b) < 0)
		return;

	same = surface_same();

	compare("NI-ptr-012", &a, "REF0", NULL);
	compare("NI-ptr-543", &b, "REF0",
		"the index pointer moved but the same records must be used");
	MEAS("NI-ptr-012 vs NI-ptr-543: %s (memcmp %s, hash %016llx vs %016llx)",
	     sig_same(&a, &b) ? "identical" : "different",
	     same ? "equal" : "unequal", (unsigned long long) a.hash,
	     (unsigned long long) b.hash);

	check(sig_same(&a, &b) && same,
	      "the two index buffers produce the same non-indexed surface");
	check(!sig_same(&b, &ref543),
	      "the [5,4,3] index buffer did not select REF543");

	MEAS("health=ok submissions=%u", submissions);
}

/* ------------------------------------------------------------------ */
/* Primitive assembly and topology                                     */
/* ------------------------------------------------------------------ */

/*
 * DRAW_PARAMS bits 24..26 carry the primitive type (tgr_3d.xml.h
 * TGR3D_DRAW_PARAMS_PRIMITIVE_TYPE, mask 0x07000000). The indexed known-good
 * word 0xec000000 is index mode 2, provoking vertex last in bit 27 and type 4,
 * so a topology case changes those three bits and nothing else; TP_PARAMS(4)
 * is the gate word, which the gate test checks rather than assumes.
 */
#define TP_POINTS	0u
#define TP_LINES	1u
#define TP_LENC2	2u
#define TP_LENC3	3u
#define TP_TRIS		4u
#define TP_TENC5	5u
#define TP_TENC6	6u

#define TP_PARAMS(type)	(0xe8000000u | ((uint32_t) (type) << 24))

/*
 * The two line encodings are named by number, not by name: tgr_3d.xml.h calls
 * 2 LINE_LOOP and 3 LINE_STRIP, the assignment's table calls 2 line strip and
 * 3 line loop. Which encoding closed the loop is measured, not assumed.
 */
static const char *tp_name(unsigned type)
{
	static const char *names[] = { "points", "lines", "line-enc-2",
				       "line-enc-3", "triangles",
				       "tri-enc-5", "tri-enc-6" };

	return type < ARRAY_SIZE(names) ? names[type] : "?";
}

/*
 * §4 record table. Records 16..36 are not used by any earlier probe. Records
 * 20..22 are collinear so that a collinear triangle can be drawn, and record
 * 36 gives the strip and fan count-5 cases a fifth vertex.
 */
static void write_topology_records(void)
{
	write_index_records();

	/* Line and point path A -> B -> C -> D. */
	ipos(16, -0.75f, -0.60f, 0.0f, 1.0f);
	ipos(17, -0.25f, -0.60f, 0.0f, 1.0f);
	ipos(18, -0.25f, 0.00f, 0.0f, 1.0f);
	ipos(19, 0.25f, 0.00f, 0.0f, 1.0f);
	 icol(16, CRED);
	 icol(17, CGREEN);
	 icol(18, CBLUE);
	 icol(19, CYELLOW);

	/* Collinear help: (-0.5,-0.5), (0,0), (0.5,0.5). */
	ipos(20, -0.50f, -0.50f, 0.0f, 1.0f);
	ipos(21, 0.00f, 0.00f, 0.0f, 1.0f);
	ipos(22, 0.50f, 0.50f, 0.0f, 1.0f);
	 icol(20, 0x3f800000, 0x3f000000, 0x3f000000, 0x3f800000);
	 icol(21, 0x3f000000, 0x3f800000, 0x3f800000, 0x3f800000);
	 icol(22, 0x3f000000, 0x3f000000, 0x3f800000, 0x3f800000);

	/*
	 * Duplicate positions with different colours: 23 sits on 17's position
	 * and 30 on 34's, so a single-point draw of either pair shows whether
	 * the outcome follows the position or the record.
	 */
	ipos(23, -0.25f, -0.60f, 0.0f, 1.0f);
	 icol(23, 0x3f000000, 0x00000000, 0x3f800000, 0x3f800000);
	ipos(30, 0.80f, 0.60f, 0.0f, 1.0f);
	 icol(30, 0x3f000000, 0x3f000000, 0x3f000000, 0x3f800000);

	/* Two spatially separate triangles. */
	ipos(24, -0.80f, -0.55f, 0.0f, 1.0f);
	ipos(25, -0.20f, -0.55f, 0.0f, 1.0f);
	ipos(26, -0.50f, 0.10f, 0.0f, 1.0f);
	ipos(27, 0.20f, -0.55f, 0.0f, 1.0f);
	ipos(28, 0.80f, -0.55f, 0.0f, 1.0f);
	ipos(29, 0.50f, 0.10f, 0.0f, 1.0f);
	 icol(24, CCYAN);
	 icol(25, CMAGENTA);
	 icol(26, CORANGE);
	 icol(27, CVIOLET);
	 icol(28, CAZURE);
	 icol(29, 0x3f000000, 0x3f800000, 0x00000000, 0x3f800000);

	/* Quadrilateral A (bottom-left) B (bottom-right) C (top-right) D (top-left). */
	ipos(32, -0.80f, -0.60f, 0.0f, 1.0f);
	ipos(33, 0.80f, -0.60f, 0.0f, 1.0f);
	ipos(34, 0.80f, 0.60f, 0.0f, 1.0f);
	ipos(35, -0.80f, 0.60f, 0.0f, 1.0f);
	 icol(32, 0x3f800000, 0x3f400000, 0x00000000, 0x3f800000);
	 icol(33, 0x00000000, 0x3f800000, 0x3f000000, 0x3f800000);
	 icol(34, 0x3e800000, 0x00000000, 0x3f800000, 0x3f800000);
	 icol(35, 0x3f800000, 0x00000000, 0x3f000000, 0x3f800000);

	/* Fifth vertex for the count-5 strip and fan cases, at the quad centre. */
	ipos(36, 0.00f, 0.00f, 0.0f, 1.0f);
	 icol(36, 0x00000000, 0x3f000000, 0x3f000000, 0x3f800000);
}

/* Every sequence the topology tests submit. */
static const uint16_t tp_l_ab[2] = { 16, 17 };
static const uint16_t tp_l_bc[2] = { 17, 18 };
static const uint16_t tp_l_cd[2] = { 18, 19 };
static const uint16_t tp_l_da[2] = { 19, 16 };
static const uint16_t tp_l_rev[2] = { 17, 16 };
static const uint16_t tp_l_rep[4] = { 16, 16, 18, 19 };
static const uint16_t tp_l_rep2[4] = { 16, 17, 17, 19 };

static const uint16_t tp_p1[1] = { 16 };
static const uint16_t tp_p2[2] = { 16, 17 };
static const uint16_t tp_p3[3] = { 16, 17, 18 };
static const uint16_t tp_p4[4] = { 16, 17, 18, 19 };
static const uint16_t tp_p_rep[4] = { 16, 16, 18, 18 };
static const uint16_t tp_p5[5] = { 16, 17, 18, 19, 16 };
static const uint16_t tp_p7[7] = { 16, 17, 18, 19, 16, 17, 18 };

static const uint16_t tp_l1[1] = { 16 };
static const uint16_t tp_l2[2] = { 16, 17 };
static const uint16_t tp_l3[3] = { 16, 17, 18 };
static const uint16_t tp_l4[4] = { 16, 17, 18, 19 };
static const uint16_t tp_l5[5] = { 16, 17, 18, 19, 16 };

static const uint16_t tp_tri_l[3] = { 24, 25, 26 };
static const uint16_t tp_tri_r[3] = { 27, 28, 29 };
static const uint16_t tp_tri_swap[3] = { 24, 26, 25 };
static const uint16_t tp_tri4[4] = { 24, 25, 26, 27 };
static const uint16_t tp_tri5[5] = { 24, 25, 26, 27, 28 };
static const uint16_t tp_tri6[6] = { 24, 25, 26, 27, 28, 29 };
/* The six-element sequence plus record 36 as the seventh, trailing vertex. */
static const uint16_t tp_tri7[7] = { 24, 25, 26, 27, 28, 29, 36 };
static const uint16_t tp_tri_rep[6] = { 24, 24, 26, 27, 28, 29 };
static const uint16_t tp_tri_col[3] = { 20, 21, 22 };
static const uint16_t tp_tri_col2[6] = { 24, 25, 26, 20, 21, 22 };

static const uint16_t tp_q_abc[3] = { 32, 33, 34 };
static const uint16_t tp_q_acd[3] = { 32, 34, 35 };
static const uint16_t tp_q_cbd[3] = { 34, 33, 35 };
static const uint16_t tp_q_abd[3] = { 32, 33, 35 };
static const uint16_t tp_q_strip6[6] = { 32, 33, 34, 34, 33, 35 };
static const uint16_t tp_q_fan6[6] = { 32, 33, 34, 32, 34, 35 };

static const uint16_t tp_q1[1] = { 32 };
static const uint16_t tp_q2[2] = { 32, 33 };
static const uint16_t tp_q3[3] = { 32, 33, 34 };
static const uint16_t tp_q4[4] = { 32, 33, 34, 35 };
static const uint16_t tp_q5[5] = { 32, 33, 34, 35, 36 };
static const uint16_t tp_q4r[4] = { 35, 34, 33, 32 };
static const uint16_t tp_q_deg_a[4] = { 32, 33, 33, 35 };
static const uint16_t tp_q_deg_b[4] = { 32, 33, 34, 34 };

/*
 * The sequences a type-6 draw produces if it appends index 0, which is what
 * the type-6 results are compared against as a type-5 draw.
 */
static const uint16_t tp_f_app2[3] = { 32, 33, 0 };
static const uint16_t tp_f_app3[4] = { 32, 33, 34, 0 };
static const uint16_t tp_f_app4[5] = { 32, 33, 34, 35, 0 };
static const uint16_t tp_f_app5[6] = { 32, 33, 34, 35, 36, 0 };
static const uint16_t tp_f_appd[5] = { 32, 33, 33, 35, 0 };

/* Triangle lists with index 0 as the first vertex of every triangle. */
static const uint16_t tp_f_0_2[3] = { 0, 32, 33 };
static const uint16_t tp_f_0_3[6] = { 0, 32, 33, 0, 33, 34 };
static const uint16_t tp_f_0_4[9] = { 0, 32, 33, 0, 33, 34, 0, 34, 35 };
static const uint16_t tp_f_0_5[12] = { 0, 32, 33, 0, 33, 34, 0, 34, 35,
				     0, 35, 36 };
static const uint16_t tp_f_0_d[9] = { 0, 32, 33, 0, 33, 33, 0, 33, 35 };

/* Raw words of every topology record, so the log carries the input data. */
static void dump_topology_records(void)
{
	static const unsigned recs[] = { 16, 17, 18, 19, 20, 21, 22, 23, 24,
					 25, 26, 27, 28, 29, 30, 32, 33, 34, 35, 36 };
	const uint8_t *pos = (const uint8_t *) gr3d->attributes->ptr + IPOS_OFF;
	const uint8_t *col = (const uint8_t *) gr3d->attributes->ptr + ICOL_OFF;
	unsigned i;

	for (i = 0; i < ARRAY_SIZE(recs); i++) {
		const uint32_t *p = (const uint32_t *)
			(pos + (unsigned long) recs[i] * IREC_SIZE);
		const uint32_t *c = (const uint32_t *)
			(col + (unsigned long) recs[i] * IREC_SIZE);

		MEAS("record %u: pos=%08x %08x %08x %08x "
		     "col=%08x %08x %08x %08x", recs[i], p[0], p[1], p[2],
		     p[3], c[0], c[1], c[2], c[3]);
	}
}

static int tp_setup(void)
{
	if (!index_ready())
		return 0;

	write_topology_records();
	dump_topology_records();

	return 1;
}

/*
 * Sampling. The clip-to-pixel mapping is fitted from two measured line
 * bounding boxes rather than from assumed viewport registers, so a sample
 * point is only used once the two controls that define it have drawn.
 */
static float map_ax = 1.0f, map_bx, map_ay, map_by;
static int map_ok;

static int tp_screen(float cx, float cy, unsigned *sx, unsigned *sy)
{
	float px = map_ax * cx + map_bx;
	float py = map_ay * cy + map_by;

	if (!map_ok || px < 0.0f || py < 0.0f ||
	    px >= (float) TARGET_WIDTH || py >= (float) TARGET_HEIGHT)
		return 0;

	*sx = (unsigned) px;
	*sy = (unsigned) py;

	return 1;
}

static void tp_probe(const char *what, float cx, float cy)
{
	uint32_t v;
	unsigned sx, sy;

	if (!tp_screen(cx, cy, &sx, &sy)) {
		MEAS("sample %s clip %+.3f,%+.3f: outside the mapped viewport",
		     what, cx, cy);
		return;
	}

	v = pixel_at(sx, sy);
	MEAS("sample %s clip %+.3f,%+.3f px %u,%u = %08x %s", what, cx, cy,
	     sx, sy, v, v == background ? "(background)" : "(drawn)");
}

/* Compares the current surface with the saved one at one clip position. */
static void tp_probe_saved(const char *what, float cx, float cy)
{
	uint32_t now, was;
	unsigned sx, sy;

	if (!tp_screen(cx, cy, &sx, &sy)) {
		MEAS("sample %s clip %+.3f,%+.3f: outside the mapped viewport",
		     what, cx, cy);
		return;
	}

	now = pixel_at(sx, sy);
	was = pixel_in(surface_snap, sx, sy);

	MEAS("sample %s clip %+.3f,%+.3f px %u,%u: now %08x, saved %08x %s",
	     what, cx, cy, sx, sy, now, was,
	     now == was ? "(same)" : "(DIFFERENT)");
}

/*
 * Lists the pixels that changed since the last surface_save(), so two draws
 * that cover the same area but hash differently can be told apart.
 */
static void tp_diff_saved(const char *label, unsigned max)
{
	unsigned x, y, n = 0;

	for (y = 0; y < target->height; y++) {
		for (x = 0; x < target->width; x++) {
			uint32_t now = pixel_at(x, y);
			uint32_t was = pixel_in(surface_snap, x, y);

			if (now == was)
				continue;

			if (n < max)
				MEAS("%s: differs at %u,%u now %08x saved %08x",
				     label, x, y, now, was);
			n++;
		}
	}

	MEAS("%s: %u pixels differ%s", label, n,
	     n > max ? " (list truncated)" : "");
}

/*
 * Lists every non-background pixel up to max. Used where the whole result is a
 * handful of pixels (points), so the log carries the exact locations and
 * colours instead of only a bounding box.
 */
static void tp_dump_pixels(const char *label, unsigned max)
{
	unsigned x, y, n = 0;

	for (y = 0; y < target->height; y++) {
		for (x = 0; x < target->width; x++) {
			uint32_t v = pixel_at(x, y);

			if (v == background)
				continue;

			if (n < max)
				MEAS("%s: pixel %u,%u = %08x", label, x, y, v);
			n++;
		}
	}

	MEAS("%s: %u pixels%s", label, n, n > max ? " (list truncated)" : "");
}

/*
 * The per-case name printed after each report line is the label buffer of the
 * draw that produced it, so a summary line printed after those buffers have
 * gone out of scope needs a stable name of its own.
 */
static void tp_summary(void)
{
	current_case = "summary";
}

/*
 * The index sequences all go through one slot: the payload for a case is part
 * of what that case submits, and rewriting it per draw keeps the log's raw
 * bytes describing the current draw only.
 */
#define TP_SLOT	0x180

static int tp_draw(const char *label, unsigned type, const uint16_t *idx,
		   unsigned n, uint32_t offset, struct vsig *out)
{
	struct scan_result sc;
	uint32_t params = TP_PARAMS(type);
	uint32_t draw_word = COUNT_WORD(n) | offset;
	char colours[220];
	char seq[80];
	unsigned i, used;

	iwrite_u16(TP_SLOT, idx, n, label);

	if (vsig_draw(label, params, draw_word, TP_SLOT, 0, 0, idx, n, out) < 0)
		return -1;

	scan(&sc);

	used = 0;
	seq[0] = '\0';
	for (i = 0; i < n; i++)
		used += snprintf(seq + used, sizeof(seq) - used, "%s%u",
				 i ? "," : "", idx[i]);

	used = 0;
	colours[0] = '\0';
	for (i = 0; i < sc.distinct && i < 8; i++)
		used += snprintf(colours + used, sizeof(colours) - used,
				 "%s%08x*%u", i ? " " : "", sc.value[i],
				 sc.count[i]);

	MEAS("%s: type=%u (%s) params=%08x dp=%08x n=%u off=%u seq=[%s] "
	     "slot=%03x drawn=%u distinct=%u colours=[%s%s]", label, type,
	     tp_name(type), params, draw_word, n, offset, seq, TP_SLOT,
	     out->drawn, sc.distinct, colours, sc.distinct > 8 ? " ..." : "");

	return 0;
}

/*
 * Fits clip -> pixel x from L-AB (clip -0.75 .. -0.25) and y from L-BC
 * (clip -0.60 .. 0.00). Pixel centres: the leftmost lit pixel of a line is
 * floor(x) and the rightmost ceil(x)-1, so +0.5 puts both back on the
 * continuous coordinate.
 */
static void tp_map_from(const struct vsig *hab, const struct vsig *vbc)
{
	float xa, xb, ya, yb;

	if (!hab->drawn || !vbc->drawn || hab->b.maxx <= hab->b.minx ||
	    vbc->b.maxy <= vbc->b.miny) {
		MEAS("mapping: controls L-AB drawn=%u x %u..%u, L-BC drawn=%u "
		     "y %u..%u; midpoint sampling disabled", hab->drawn,
		     hab->b.minx, hab->b.maxx, vbc->drawn, vbc->b.miny,
		     vbc->b.maxy);
		return;
	}

	xa = (float) hab->b.minx + 0.5f;
	xb = (float) hab->b.maxx + 0.5f;
	ya = (float) vbc->b.miny + 0.5f;
	yb = (float) vbc->b.maxy + 0.5f;

	map_ax = (xb - xa) / 0.50f;
	map_bx = xa - map_ax * -0.75f;
	map_ay = (yb - ya) / 0.60f;
	map_by = ya - map_ay * -0.60f;
	map_ok = 1;

	MEAS("mapping from L-AB/L-BC: x = %.3f*clipx %+.3f, y = %.3f*clipy %+.3f "
	     "(rec16 -> %.1f,%.1f; rec34 -> %.1f,%.1f)", map_ax, map_bx, map_ay,
	     map_by, map_ax * -0.75f + map_bx, map_ay * -0.60f + map_by,
	     map_ax * 0.80f + map_bx, map_ay * 0.60f + map_by);
}

static int tp_ref(const char *name, unsigned type, const uint16_t *idx,
		  unsigned n)
{
	struct vsig s;

	if (tp_draw(name, type, idx, n, 0, &s) < 0)
		return -1;

	check(s.drawn > 0, "%s drew %u pixels, bbox x %u..%u y %u..%u", name,
	      s.drawn, s.b.minx, s.b.maxx, s.b.miny, s.b.maxy);

	return ref_keep(name, &s);
}

/*
 * §5 controls, drawn before any topology result is interpreted. TRI-L and
 * TRI-R are single triangles, Q-* the quadrilateral's candidate triangles, and
 * Q-STRIP6/Q-FAN6 are the two candidate triangulations as one triangle-list
 * draw, which is what a strip or fan result is compared against.
 */
static int tp_refs(void)
{
	struct vsig ab, bc;

	ref_clear();

	if (tp_draw("L-AB", TP_LINES, tp_l_ab, 2, 0, &ab) < 0)
		return 0;
	if (tp_draw("L-BC", TP_LINES, tp_l_bc, 2, 0, &bc) < 0)
		return 0;

	tp_map_from(&ab, &bc);
	ref_keep("L-AB", &ab);
	ref_keep("L-BC", &bc);

	if (tp_ref("L-CD", TP_LINES, tp_l_cd, 2) < 0)
		return 0;
	if (tp_ref("L-DA", TP_LINES, tp_l_da, 2) < 0)
		return 0;

	if (tp_ref("TRI-L", TP_TRIS, tp_tri_l, 3) < 0)
		return 0;
	if (tp_ref("TRI-R", TP_TRIS, tp_tri_r, 3) < 0)
		return 0;

	if (tp_ref("Q-ABC", TP_TRIS, tp_q_abc, 3) < 0)
		return 0;
	if (tp_ref("Q-ACD", TP_TRIS, tp_q_acd, 3) < 0)
		return 0;
	if (tp_ref("Q-CBD", TP_TRIS, tp_q_cbd, 3) < 0)
		return 0;
	if (tp_ref("Q-ABD", TP_TRIS, tp_q_abd, 3) < 0)
		return 0;

	if (tp_ref("Q-STRIP6", TP_TRIS, tp_q_strip6, 6) < 0)
		return 0;
	if (tp_ref("Q-FAN6", TP_TRIS, tp_q_fan6, 6) < 0)
		return 0;

	MEAS("references=%u submissions=%u", ref_count, submissions);

	return 1;
}

/* §3: the known-good indexed triangle, before any topology result. */
static void test_prim_gate(void)
{
	struct vsig s;
	int pass;

	if (!tp_setup())
		return;

	check(TP_PARAMS(TP_TRIS) == DRAW_PARAMS,
	      "TP_PARAMS(4) is the known-good DRAW_PARAMS %08x",
	      TP_PARAMS(TP_TRIS));

	ref_clear();
	if (tp_draw("GATE", TP_TRIS, nidx_012, 3, 0, &s) < 0)
		return;

	pass = s.drawn == 8192 && s.b.minx == 64 && s.b.maxx == 191 &&
	       s.b.miny == 48 && s.b.maxy == 174 &&
	       s.hash == 0x5eaef4479bdb63c3ull;

	check(pass, "baseline: drawn=%u bbox x %u..%u y %u..%u "
	      "hash=%016llx (expected 8192, x 64..191, y 48..174, "
	      "5eaef4479bdb63c3)", s.drawn, s.b.minx, s.b.maxx, s.b.miny,
	      s.b.maxy, (unsigned long long) s.hash);

	tp_summary();
	MEAS("health=ok submissions=%u gate=%s", submissions,
	     pass ? "pass" : "fail");
}

static void test_prim_refs(void)
{
	if (!tp_setup())
		return;
	if (!tp_refs())
		return;

	tp_summary();
	MEAS("health=ok submissions=%u refs=%u", submissions, ref_count);
}

/* §6: points. */
static void tp_point_case(const char *label, const uint16_t *idx,
			  unsigned n)
{
	struct vsig s;
	struct scan_result sc;

	if (tp_draw(label, TP_POINTS, idx, n, 0, &s) < 0)
		return;

	scan(&sc);
	MEAS("%s: drawn=%u distinct=%u bbox x %u..%u y %u..%u", label, s.drawn,
	     sc.distinct, s.b.minx, s.b.maxx, s.b.miny, s.b.maxy);

	tp_dump_pixels(label, 12);
}

static void test_prim_points(void)
{
	if (!tp_setup())
		return;
	if (!tp_refs())
		return;

	/*
	 * One vertex at a time, over records spread across the surface: a point
	 * is a single-pixel primitive, so every record shows whether that vertex
	 * rasterised, where, and with which colour.
	 */
	{
		static const uint16_t singles[] = { 16, 17, 18, 19, 20, 21, 23, 24,
						    26, 28, 30, 32, 34, 35 };
		char label[16];
		unsigned i;

		for (i = 0; i < ARRAY_SIZE(singles); i++) {
			snprintf(label, sizeof(label), "PT-r%u", singles[i]);
			tp_point_case(label, &singles[i], 1);
		}
	}

	/* Prefixes of the four-vertex sequence. */
	tp_point_case("PT-n1", tp_p1, 1);
	tp_point_case("PT-n2", tp_p2, 2);
	tp_point_case("PT-n3", tp_p3, 3);
	tp_point_case("PT-n4", tp_p4, 4);

	/* Above four vertices, to see how the sequence is grouped. */
	tp_point_case("PT-n5", tp_p5, 5);
	tp_point_case("PT-n7", tp_p7, 7);

	/* Repeated vertices. */
	tp_point_case("PT-rep", tp_p_rep, 4);

	tp_summary();
	MEAS("health=ok submissions=%u", submissions);
}

/* §7: independent lines. */
static void test_prim_lines(void)
{
	struct vsig s;

	if (!tp_setup())
		return;
	if (!tp_refs())
		return;

	if (tp_draw("L-n1", TP_LINES, tp_l1, 1, 0, &s) < 0)
		return;
	MEAS("L-n1: drawn=%u", s.drawn);

	if (tp_draw("L-n2", TP_LINES, tp_l2, 2, 0, &s) < 0)
		return;
	compare("L-n2", &s, "L-AB", "two vertices, one line");

	if (tp_draw("L-n3", TP_LINES, tp_l3, 3, 0, &s) < 0)
		return;
	compare("L-n3", &s, "L-AB", "third vertex is a trailing half-line");

	if (tp_draw("L-n4", TP_LINES, tp_l4, 4, 0, &s) < 0)
		return;
	compare("L-n4", &s, "L-AB and L-CD, no single-control hash match",
		"the pairing is measured by the samples below");
	tp_probe("AB-mid", -0.50f, -0.60f);
	tp_probe("BC-mid", -0.25f, -0.15f);
	tp_probe("CD-mid", 0.00f, 0.00f);

	if (tp_draw("L-n5", TP_LINES, tp_l5, 5, 0, &s) < 0)
		return;
	compare("L-n5", &s, "L-AB and L-CD",
		"fifth vertex is a trailing half-line");

	if (tp_draw("L-rep", TP_LINES, tp_l_rep, 4, 0, &s) < 0)
		return;
	compare("L-rep", &s, "L-CD",
		"[16,16] is a degenerate line, [18,19] must still draw");

	if (tp_draw("L-rev", TP_LINES, tp_l_rev, 2, 0, &s) < 0)
		return;
	compare("L-rev", &s, "L-AB",
		"[17,16] against [16,17]: interpolation is symmetric");

	tp_summary();
	MEAS("health=ok submissions=%u", submissions);
}

/*
 * The same path drawn as independent lines in path order, which is what a
 * strip or loop has to reproduce pixel for pixel. With close set, the edge
 * from the last vertex back to the first is appended in its own position, so
 * the closing edge is only present in the control that asks for it.
 */
static int tp_path_union(const char *label, const uint16_t *path, unsigned n,
			 int close, struct vsig *out)
{
	uint16_t buf[8];
	unsigned i, k = 0;

	if (n < 2)
		return -1;

	for (i = 0; i + 1 < n; i++) {
		if (k + 2 > ARRAY_SIZE(buf))
			return -1;
		buf[k++] = path[i];
		buf[k++] = path[i + 1];
	}
	if (close) {
		if (k + 2 > ARRAY_SIZE(buf))
			return -1;
		buf[k++] = path[n - 1];
		buf[k++] = path[0];
	}

	return tp_draw(label, TP_LINES, buf, k, 0, out);
}

static void tp_line_verdict(const char *label, const struct vsig *s,
			    const struct vsig *open,
			    const struct vsig *closed)
{
	MEAS("%s: drawn=%u bbox x %u..%u y %u..%u hash=%016llx "
	     "open=%s closed=%s", label, s->drawn, s->b.minx, s->b.maxx,
	     s->b.miny, s->b.maxy, (unsigned long long) s->hash,
	     open ? (open->hash == s->hash ? "match" : "differ") : "-",
	     closed ? (closed->hash == s->hash ? "match" : "differ") : "-");
}

/* §8 and §9: one line-strip/loop encoding, run with the same data. */
static void tp_line_case(const char *tag, unsigned type)
{
	struct vsig s, uo, uc;
	char label[32], ulab[32];

	snprintf(label, sizeof(label), "%s-n2", tag);
	if (tp_draw(label, type, tp_l2, 2, 0, &s) < 0)
		return;
	compare(label, &s, "L-AB", "two vertices, one segment");
	tp_probe("AB-mid", -0.50f, -0.60f);

	snprintf(label, sizeof(label), "%s-n3", tag);
	if (tp_draw(label, type, tp_l3, 3, 0, &s) < 0)
		return;
	tp_probe("AB-mid", -0.50f, -0.60f);
	tp_probe("BC-mid", -0.25f, -0.30f);
	tp_probe("CA-mid", -0.50f, -0.30f);
	snprintf(ulab, sizeof(ulab), "%s-u3o", tag);
	if (tp_path_union(ulab, tp_l3, 3, 0, &uo) < 0)
		return;
	snprintf(ulab, sizeof(ulab), "%s-u3c", tag);
	if (tp_path_union(ulab, tp_l3, 3, 1, &uc) < 0)
		return;
	tp_line_verdict(label, &s, &uo, &uc);

	snprintf(label, sizeof(label), "%s-n4", tag);
	if (tp_draw(label, type, tp_l4, 4, 0, &s) < 0)
		return;
	tp_probe("AB-mid", -0.50f, -0.60f);
	tp_probe("BC-mid", -0.25f, -0.30f);
	tp_probe("CD-mid", 0.00f, 0.00f);
	tp_probe("DA-mid", 0.00f, -0.15f);
	tp_probe("centre", 0.00f, -0.30f);
	/*
	 * Halfway from each vertex to record 0's position (0, 0.5), the default
	 * fill of the record table: a segment to index 0 shows up here.
	 */
	tp_probe("X-A0", -0.375f, -0.05f);
	tp_probe("X-B0", -0.125f, -0.05f);
	tp_probe("X-C0", -0.125f, 0.25f);
	tp_probe("X-D0", 0.125f, 0.25f);
	snprintf(ulab, sizeof(ulab), "%s-u4o", tag);
	if (tp_path_union(ulab, tp_l4, 4, 0, &uo) < 0)
		return;
	snprintf(ulab, sizeof(ulab), "%s-u4c", tag);
	if (tp_path_union(ulab, tp_l4, 4, 1, &uc) < 0)
		return;
	tp_line_verdict(label, &s, &uo, &uc);

	/* Five vertices, the fifth back at A. */
	snprintf(label, sizeof(label), "%s-n5", tag);
	if (tp_draw(label, type, tp_l5, 5, 0, &s) < 0)
		return;
	tp_probe("DA-mid", 0.00f, -0.15f);
	tp_probe("X-A0", -0.375f, -0.05f);
	snprintf(ulab, sizeof(ulab), "%s-u5", tag);
	if (tp_path_union(ulab, tp_l5, 5, 0, &uo) < 0)
		return;
	tp_line_verdict(label, &s, &uo, NULL);

	snprintf(label, sizeof(label), "%s-n1", tag);
	if (tp_draw(label, type, tp_l1, 1, 0, &s) < 0)
		return;
	MEAS("%s: drawn=%u", label, s.drawn);
	tp_dump_pixels(label, 48);

	/* [16,17,17,19]: a repeated adjacent vertex, then B to D. */
	snprintf(label, sizeof(label), "%s-rep", tag);
	if (tp_draw(label, type, tp_l_rep2, 4, 0, &s) < 0)
		return;
	tp_probe("AB-mid", -0.50f, -0.60f);
	tp_probe("BD-mid", 0.00f, -0.30f);
	{
		static const uint16_t bd[3] = { 16, 17, 19 };

		snprintf(ulab, sizeof(ulab), "%s-urep", tag);
		if (tp_path_union(ulab, bd, 3, 0, &uo) < 0)
			return;
	}
	tp_line_verdict(label, &s, &uo, NULL);
}

static void test_prim_linestrip(void)
{
	if (!tp_setup())
		return;
	if (!tp_refs())
		return;

	tp_line_case("ENC2", TP_LENC2);

	/*
	 * A one-vertex type-2 draw rasterises a line to a vertex that was never
	 * submitted. Pre-loading the slot with a known sequence and then
	 * submitting a single index shows whether the extra vertex is read from
	 * the index slot past the submitted count.
	 */
	{
		static const uint16_t pre[3] = { 24, 25, 26 };
		struct vsig s;

		iwrite_u16(TP_SLOT, pre, 3, "ENC2-pre");
		if (tp_draw("ENC2-n1-stale", TP_LENC2, tp_l1, 1, 0, &s) < 0)
			return;
		tp_dump_pixels("ENC2-n1-stale", 48);
	}

	/*
	 * The same three sequences beside an explicit lines-mode control that
	 * appends the segment from the last vertex to record 0, so the grouping
	 * is decided by a whole-surface hash and not by a pixel count.
	 */
	{
		static const uint16_t w1[2] = { 16, 0 };
		static const uint16_t w2[4] = { 16, 17, 17, 0 };
		static const uint16_t w3[6] = { 16, 17, 17, 18, 18, 0 };
		static const uint16_t w4[8] = { 16, 17, 17, 18, 18, 19, 19, 0 };
		static const uint16_t *w[4] = { w1, w2, w3, w4 };
		static const unsigned wn[4] = { 2, 4, 6, 8 };
		static const uint16_t *e[4] = { tp_l1, tp_l2, tp_l3, tp_l4 };
		static const unsigned en[4] = { 1, 2, 3, 4 };
		struct vsig a, b;
		char la[32], lb[32];
		unsigned i;

		for (i = 0; i < 4; i++) {
			snprintf(la, sizeof(la), "ENC2-g%u", i + 1);
			if (tp_draw(la, TP_LENC2, e[i], en[i], 0, &a) < 0)
				return;
			snprintf(lb, sizeof(lb), "ENC2-c%u", i + 1);
			if (tp_draw(lb, TP_LINES, w[i], wn[i], 0, &b) < 0)
				return;
			MEAS("%s: %u px hash=%016llx | %s: %u px "
			     "hash=%016llx wholesurface=%s", la, a.drawn,
			     (unsigned long long) a.hash, lb, b.drawn,
			     (unsigned long long) b.hash,
			     a.hash == b.hash ? "match" : "differ");
		}
	}

	tp_summary();
	MEAS("health=ok submissions=%u", submissions);
}

static void test_prim_lineloop(void)
{
	if (!tp_setup())
		return;
	if (!tp_refs())
		return;

	tp_line_case("ENC3", TP_LENC3);

	tp_summary();
	MEAS("health=ok submissions=%u", submissions);
}

/* §10: independent triangles. */
static void test_prim_tris(void)
{
	struct vsig s, pair;
	uint64_t pair_hash;
	unsigned pair_drawn;

	if (!tp_setup())
		return;
	if (!tp_refs())
		return;

	if (tp_draw("T-n1", TP_TRIS, tp_tri_l, 1, 0, &s) < 0)
		return;
	MEAS("T-n1: drawn=%u", s.drawn);

	if (tp_draw("T-n2", TP_TRIS, tp_tri_l, 2, 0, &s) < 0)
		return;
	MEAS("T-n2: drawn=%u", s.drawn);

	if (tp_draw("T-n3", TP_TRIS, tp_tri_l, 3, 0, &s) < 0)
		return;
	compare("T-n3", &s, "TRI-L", "three vertices, one triangle");

	if (tp_draw("T-n4", TP_TRIS, tp_tri4, 4, 0, &s) < 0)
		return;
	compare("T-n4", &s, "TRI-L", "one triangle plus one trailing vertex");

	if (tp_draw("T-n5", TP_TRIS, tp_tri5, 5, 0, &s) < 0)
		return;
	compare("T-n5", &s, "TRI-L", "one triangle plus two trailing vertices");

	/* Both triangles in one draw: the saved surface is the union. */
	if (tp_draw("T-n6", TP_TRIS, tp_tri6, 6, 0, &pair) < 0)
		return;
	surface_save();
	pair_hash = pair.hash;
	pair_drawn = pair.drawn;
	MEAS("T-n6: drawn=%u bbox x %u..%u y %u..%u hash=%016llx", pair.drawn,
	     pair.b.minx, pair.b.maxx, pair.b.miny, pair.b.maxy,
	     (unsigned long long) pair.hash);

	/* Each triangle alone must reproduce its half of the union. */
	if (tp_draw("TRI-L-ctrl", TP_TRIS, tp_tri_l, 3, 0, &s) < 0)
		return;
	tp_probe_saved("TRI-L-centroid", -0.500f, -0.333f);

	if (tp_draw("TRI-R-ctrl", TP_TRIS, tp_tri_r, 3, 0, &s) < 0)
		return;
	tp_probe_saved("TRI-R-centroid", 0.500f, -0.333f);

	if (tp_draw("T-n7", TP_TRIS, tp_tri7, 7, 0, &s) < 0)
		return;
	MEAS("T-n7 [six vertices plus record 36]: drawn=%u hash=%016llx, T-n6 "
	     "drawn=%u hash=%016llx -> %s", s.drawn,
	     (unsigned long long) s.hash, pair_drawn,
	     (unsigned long long) pair_hash,
	     s.hash == pair_hash && s.drawn == pair_drawn ? "unchanged" :
	     "changed");

	if (tp_draw("T-rep", TP_TRIS, tp_tri_rep, 6, 0, &s) < 0)
		return;
	compare("T-rep", &s, "TRI-R",
		"[24,24,26] is degenerate, [27,28,29] must still draw");

	if (tp_draw("T-col", TP_TRIS, tp_tri_col, 3, 0, &s) < 0)
		return;
	MEAS("T-col [20,21,22] collinear: drawn=%u bbox x %u..%u y %u..%u",
	     s.drawn, s.b.minx, s.b.maxx, s.b.miny, s.b.maxy);

	if (tp_draw("T-col2", TP_TRIS, tp_tri_col2, 6, 0, &s) < 0)
		return;
	compare("T-col2", &s, "TRI-L",
		"a collinear group after a valid triangle draws nothing");

	tp_summary();
	MEAS("health=ok submissions=%u", submissions);
}

/* §11: the triangle encoding 5. */
static void test_prim_tristrip(void)
{
	struct vsig s;

	if (!tp_setup())
		return;
	if (!tp_refs())
		return;

	if (tp_draw("S-n1", TP_TENC5, tp_q1, 1, 0, &s) < 0)
		return;
	MEAS("S-n1: drawn=%u", s.drawn);

	if (tp_draw("S-n2", TP_TENC5, tp_q2, 2, 0, &s) < 0)
		return;
	MEAS("S-n2: drawn=%u", s.drawn);

	if (tp_draw("S-n3", TP_TENC5, tp_q3, 3, 0, &s) < 0)
		return;
	compare("S-n3", &s, "Q-ABC", "three vertices, the first triangle");

	if (tp_draw("S-n4", TP_TENC5, tp_q4, 4, 0, &s) < 0)
		return;
	compare("S-n4", &s, "Q-STRIP6 (ABC+CBD) or Q-FAN6 (ABC+ACD)",
		"four vertices, two triangles");
	tp_probe("ABC-centroid", 0.267f, -0.200f);
	tp_probe("CBD-centroid", 0.267f, 0.200f);
	tp_probe("left-gap", -0.500f, 0.000f);

	if (tp_draw("S-n5", TP_TENC5, tp_q5, 5, 0, &s) < 0)
		return;
	compare("S-n5", &s, "Q-STRIP6 plus record 36 as a fifth vertex",
		"five vertices");

	if (tp_draw("S-deg-a", TP_TENC5, tp_q_deg_a, 4, 0, &s) < 0)
		return;
	MEAS("S-deg-a [32,33,33,35]: drawn=%u bbox x %u..%u y %u..%u",
	     s.drawn, s.b.minx, s.b.maxx, s.b.miny, s.b.maxy);

	if (tp_draw("S-deg-b", TP_TENC5, tp_q_deg_b, 4, 0, &s) < 0)
		return;
	compare("S-deg-b", &s, "Q-ABC",
		"[32,33,34,34]: second triangle degenerate, first must survive");

	/*
	 * The five-vertex strip adds (34,35,36), which lies inside the second
	 * triangle and so rewrites its pixels instead of covering new ones. The
	 * control draws that third triangle after the two-triangle reference.
	 */
	{
		struct vsig a, b;

		/* All three triangles in one draw, as the strip assembles them. */
		static const uint16_t three[9] = { 32, 33, 34, 34, 33, 35, 34, 35, 36 };

		if (tp_draw("S-n5r", TP_TENC5, tp_q5, 5, 0, &a) < 0)
			return;
		if (tp_draw("S-n5c", TP_TRIS, three, 9, 0, &b) < 0)
			return;
		MEAS("S-n5: strip %u px hash=%016llx | ABC,CBD,CDE as one "
		     "list %u px hash=%016llx wholesurface=%s", a.drawn,
		     (unsigned long long) a.hash, b.drawn,
		     (unsigned long long) b.hash,
		     a.hash == b.hash ? "match" : "differ");
	}

	tp_summary();
	MEAS("health=ok submissions=%u", submissions);
}

/* §12: the triangle encoding 6. */
/*
 * Draws one type-6 case beside the two candidate assemblies as single draws:
 * a type-5 strip with index 0 appended, and a triangle list that puts index 0
 * first in every triangle. The whole surface decides between them.
 */
static void tp_fan_case(const char *label, const uint16_t *fan, unsigned fn,
			const uint16_t *app, unsigned an,
			const uint16_t *fan0, unsigned f0n)
{
	struct vsig a, b;
	char lb[32];

	if (tp_draw(label, TP_TENC6, fan, fn, 0, &a) < 0)
		return;
	tp_probe("apex", 0.0f, 0.45f);
	tp_probe("axis-mid", 0.0f, 0.10f);

	surface_save();
	snprintf(lb, sizeof(lb), "%s-app0", label);
	if (tp_draw(lb, TP_TENC5, app, an, 0, &b) < 0)
		return;
	MEAS("%s: type6 %u px hash=%016llx | strip+index0 %u px "
	     "hash=%016llx wholesurface=%s", label, a.drawn,
	     (unsigned long long) a.hash, b.drawn, (unsigned long long) b.hash,
	     a.hash == b.hash ? "match" : "differ");
	tp_diff_saved(lb, 6);

	surface_save();
	snprintf(lb, sizeof(lb), "%s-fan0", label);
	if (tp_draw(lb, TP_TRIS, fan0, f0n, 0, &b) < 0)
		return;
	MEAS("%s: type6 %u px hash=%016llx | triangles with index0 "
	     "first %u px hash=%016llx wholesurface=%s", label, a.drawn,
	     (unsigned long long) a.hash, b.drawn, (unsigned long long) b.hash,
	     a.hash == b.hash ? "match" : "differ");
}

static void test_prim_trifan(void)
{
	struct vsig s;

	if (!tp_setup())
		return;
	if (!tp_refs())
		return;

	if (tp_draw("F-n1", TP_TENC6, tp_q1, 1, 0, &s) < 0)
		return;
	MEAS("F-n1: drawn=%u", s.drawn);

	if (tp_draw("F-n2", TP_TENC6, tp_q2, 2, 0, &s) < 0)
		return;
	MEAS("F-n2: drawn=%u bbox x %u..%u y %u..%u (no reference draws "
	     "a triangle from two vertices)", s.drawn, s.b.minx, s.b.maxx,
	     s.b.miny, s.b.maxy);

	if (tp_draw("F-n3", TP_TENC6, tp_q3, 3, 0, &s) < 0)
		return;
	MEAS("F-n3: drawn=%u bbox x %u..%u y %u..%u (Q-ABC alone is %u)",
	     s.drawn, s.b.minx, s.b.maxx, s.b.miny, s.b.maxy,
	     refs[6].sig.drawn);

	if (tp_draw("F-n4", TP_TENC6, tp_q4, 4, 0, &s) < 0)
		return;
	MEAS("F-n4: drawn=%u bbox x %u..%u y %u..%u (Q-STRIP6 %u)",
	     s.drawn, s.b.minx, s.b.maxx, s.b.miny, s.b.maxy,
	     refs[10].sig.drawn);
	tp_probe("ABC-centroid", 0.267f, -0.200f);
	tp_probe("ACD-centroid", -0.267f, 0.200f);
	tp_probe("left-gap", -0.500f, 0.000f);

	if (tp_draw("F-n5", TP_TENC6, tp_q5, 5, 0, &s) < 0)
		return;
	MEAS("F-n5: drawn=%u bbox x %u..%u y %u..%u", s.drawn, s.b.minx,
	     s.b.maxx, s.b.miny, s.b.maxy);

	if (tp_draw("F-deg", TP_TENC6, tp_q_deg_a, 4, 0, &s) < 0)
		return;
	MEAS("F-deg [32,33,33,35]: drawn=%u bbox x %u..%u y %u..%u",
	     s.drawn, s.b.minx, s.b.maxx, s.b.miny, s.b.maxy);

	/* Does type 6 equal type 5 with index 0 appended? */
	tp_fan_case("F-app2", tp_q2, 2, tp_f_app2, 3, tp_f_0_2, 3);
	tp_fan_case("F-app3", tp_q3, 3, tp_f_app3, 4, tp_f_0_3, 6);
	tp_fan_case("F-app4", tp_q4, 4, tp_f_app4, 5, tp_f_0_4, 9);
	tp_fan_case("F-app5", tp_q5, 5, tp_f_app5, 6, tp_f_0_5, 12);
	tp_fan_case("F-appd", tp_q_deg_a, 4, tp_f_appd, 5, tp_f_0_d, 9);

	tp_summary();
	MEAS("health=ok submissions=%u", submissions);
}

/* §13 and §14: ordering and shared vertices. */
static void test_prim_order(void)
{
	struct vsig s, ab, sr;
	int same;

	if (!tp_setup())
		return;
	if (!tp_refs())
		return;

	if (tp_draw("ORD-L-AB", TP_LINES, tp_l_ab, 2, 0, &ab) < 0)
		return;
	surface_save();

	if (tp_draw("ORD-L-BA", TP_LINES, tp_l_rev, 2, 0, &s) < 0)
		return;
	same = surface_same();
	MEAS("ORD-L-BA vs ORD-L-AB: %s (memcmp %s, hash %016llx vs %016llx)",
	     sig_same(&s, &ab) ? "identical" : "different",
	     same ? "equal" : "unequal", (unsigned long long) s.hash,
	     (unsigned long long) ab.hash);

	if (tp_draw("ORD-T-ABC", TP_TRIS, tp_tri_l, 3, 0, &s) < 0)
		return;
	compare("ORD-T-ABC", &s, "TRI-L", NULL);

	if (tp_draw("ORD-T-ACB", TP_TRIS, tp_tri_swap, 3, 0, &s) < 0)
		return;
	compare("ORD-T-ACB", &s, "TRI-L",
		"[24,26,25]: the same triangle with the opposite winding");

	/* Shared vertices of the two-triangle draw: 33 and 34, across edge BC. */
	if (tp_draw("ORD-S", TP_TENC5, tp_q4, 4, 0, &s) < 0)
		return;
	compare("ORD-S", &s, "Q-STRIP6", NULL);
	tp_probe("B-inside-ABC", 0.500f, -0.300f);
	tp_probe("B-outside-ABC", 0.700f, -0.100f);
	tp_probe("C-inside-ABC", 0.500f, 0.300f);
	tp_probe("C-outside-ABC", 0.700f, 0.100f);

	/* The same four vertices in reverse order: binding order is the question. */
	if (tp_draw("ORD-Sr", TP_TENC5, tp_q4r, 4, 0, &sr) < 0)
		return;
	MEAS("ORD-Sr [35,34,33,32]: %u px hash=%016llx vs ORD-S %u px "
	     "hash=%016llx wholesurface=%s", sr.drawn,
	     (unsigned long long) sr.hash, s.drawn,
	     (unsigned long long) s.hash, sr.hash == s.hash ? "match" : "differ");

	if (tp_draw("ORD-F", TP_TENC6, tp_q4, 4, 0, &s) < 0)
		return;
	if (tp_draw("ORD-F-ctl", TP_TRIS, tp_f_0_4, 9, 0, &ab) < 0)
		return;
	MEAS("ORD-F (fan): %u px hash=%016llx | triangles with index0 first "
	     "%u px hash=%016llx wholesurface=%s", s.drawn,
	     (unsigned long long) s.hash, ab.drawn,
	     (unsigned long long) ab.hash, s.hash == ab.hash ? "match" : "differ");

	if (tp_draw("ORD-Fr", TP_TENC6, tp_q4r, 4, 0, &sr) < 0)
		return;
	MEAS("ORD-Fr [35,34,33,32]: %u px hash=%016llx vs ORD-F %u px "
	     "hash=%016llx wholesurface=%s", sr.drawn,
	     (unsigned long long) sr.hash, s.drawn,
	     (unsigned long long) s.hash, sr.hash == s.hash ? "match" : "differ");

	tp_summary();
	MEAS("health=ok submissions=%u", submissions);
}

/* ------------------------------------------------------------------ */
/* Provoking vertex and flat-shaded attributes                         */
/* ------------------------------------------------------------------ */

/*
 * The provoking-vertex cases are the measured topologies with the colour link
 * instruction swapped for a flat one; nothing else in the stream moves.
 * DRAW_PARAMS keeps its index mode, its type field and bits 30..31, and only
 * bit 27 changes: PV_PARAMS(type, 1) reproduces the assignment's 0xe9..0xee
 * words and PV_PARAMS(type, 0) its 0xe1..0xe6 words.
 */
#define PV_PARAMS(type, last)						    \
	(0xe0000000u | ((uint32_t) (type) << 24) | ((last) ? 0x08000000u : 0u))

#define CPVRED		0x3f800000, 0x00000000, 0x00000000, 0x3f800000
#define CPVGREEN	0x00000000, 0x3f800000, 0x00000000, 0x3f800000
#define CPVBLUE		0x00000000, 0x00000000, 0x3f800000, 0x3f800000
#define CPVCYAN		0x00000000, 0x3f800000, 0x3f800000, 0x3f800000
#define CPVMAGENTA	0x3f800000, 0x00000000, 0x3f800000, 0x3f800000
#define CPVYELLOW	0x3f800000, 0x3f800000, 0x00000000, 0x3f800000
#define CPVWHITE	0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000

/*
 * Colour records for this experiment. 40..45 carry the geometry of 24..26 and
 * 27..29, 46..49 the geometry of 32..35, with the colours the assignment names
 * for those triangles and that quad. Keeping them on their own records leaves
 * the recorded topology session's colours and hashes untouched.
 *
 * Record 0 is the anchor every type-6 triangle is assembled around, so it takes
 * part in those draws without being submitted. It is recoloured white here so
 * that it cannot be mistaken for one of the submitted vertices; its position
 * stays (0, 0.5).
 */
static void write_pv_records(void)
{
	/* Two spatially separate triangles. */
	ipos(40, -0.80f, -0.55f, 0.0f, 1.0f);
	ipos(41, -0.20f, -0.55f, 0.0f, 1.0f);
	ipos(42, -0.50f, 0.10f, 0.0f, 1.0f);
	ipos(43, 0.20f, -0.55f, 0.0f, 1.0f);
	ipos(44, 0.80f, -0.55f, 0.0f, 1.0f);
	ipos(45, 0.50f, 0.10f, 0.0f, 1.0f);

	icol(40, CPVRED);
	icol(41, CPVGREEN);
	icol(42, CPVBLUE);
	icol(43, CPVCYAN);
	icol(44, CPVMAGENTA);
	icol(45, CPVYELLOW);

	/* Quadrilateral A (bottom-left) B (bottom-right) C (top-right) D (top-left). */
	ipos(46, -0.80f, -0.60f, 0.0f, 1.0f);
	ipos(47, 0.80f, -0.60f, 0.0f, 1.0f);
	ipos(48, 0.80f, 0.60f, 0.0f, 1.0f);
	ipos(49, -0.80f, 0.60f, 0.0f, 1.0f);

	icol(46, CPVRED);
	icol(47, CPVGREEN);
	icol(48, CPVBLUE);
	icol(49, CPVYELLOW);
}

/*
 * The word a flat fragment carrying this record's colour reads back as. The
 * target is RGBA8888 and the fragment program passes the varying through, so
 * the record's own float components reappear in the pixel.
 */
static uint32_t pv_word(unsigned rec)
{
	const uint8_t *col = (const uint8_t *) gr3d->attributes->ptr + ICOL_OFF;
	const float *c = (const float *) (col + (unsigned long) rec * IREC_SIZE);
	unsigned r = (unsigned) (c[0] * 255.0f + 0.5f);
	unsigned g = (unsigned) (c[1] * 255.0f + 0.5f);
	unsigned b = (unsigned) (c[2] * 255.0f + 0.5f);
	unsigned a = (unsigned) (c[3] * 255.0f + 0.5f);

	return (a << 24) | (b << 16) | (g << 8) | r;
}

/*
 * The type-6 anchor takes part in every fan triangle without being submitted,
 * so it needs a colour no submitted record uses. Record 0 is red by default
 * and is also the apex of the known-good gate triangle, so the screen is
 * applied by the fan tests only, never by pv_setup().
 */
static void pv_anchor_white(void)
{
	current_case = "anchor";
	icol(0, CPVWHITE);
	MEAS("record 0, the type-6 anchor at 0,0.5, recoloured white "
	     "fragment=%08x", pv_word(0));
}

static void dump_pv_records(void)
{
	static const unsigned recs[] = { 0, 16, 17, 18, 19, 40, 41, 42, 43, 44,
					 45, 46, 47, 48, 49 };
	const uint8_t *pos = (const uint8_t *) gr3d->attributes->ptr + IPOS_OFF;
	const uint8_t *col = (const uint8_t *) gr3d->attributes->ptr + ICOL_OFF;
	unsigned i;

	for (i = 0; i < ARRAY_SIZE(recs); i++) {
		const uint32_t *p = (const uint32_t *)
			(pos + (unsigned long) recs[i] * IREC_SIZE);
		const uint32_t *c = (const uint32_t *)
			(col + (unsigned long) recs[i] * IREC_SIZE);

		MEAS("record %u: pos=%08x %08x %08x %08x "
		     "col=%08x %08x %08x %08x fragment=%08x", recs[i], p[0],
		     p[1], p[2], p[3], c[0], c[1], c[2], c[3],
		     pv_word(recs[i]));
	}
}

static int pv_setup(void)
{
	interp = INTERP_SMOOTH;

	if (!tp_setup())
		return 0;

	write_pv_records();
	dump_pv_records();

	/* The twelve controls, and with them the clip-to-pixel mapping. */
	return tp_refs();
}

/*
 * The histogram of the last draw. A flat primitive is one vertex's colour over
 * its whole area, so a single-bin histogram is the uniform result the
 * assignment asks for, and the bin's value names the selected record.
 */
static struct scan_result pv_last;

static void pv_histogram(const char *label)
{
	char buf[320];
	unsigned i, used = 0;

	scan(&pv_last);

	buf[0] = '\0';
	for (i = 0; i < pv_last.distinct && i < 8; i++)
		used += snprintf(buf + used, sizeof(buf) - used, "%s%08x*%u",
				 i ? " " : "", pv_last.value[i],
				 pv_last.count[i]);

	MEAS("%s: %u px, %u distinct colours%s: %s%s", label, pv_last.drawn,
	     pv_last.distinct,
	     pv_last.distinct >= MAX_DISTINCT ? " (capped)" : "", buf,
	     pv_last.distinct > 8 ? " ..." : "");
}

/* The submitted record whose colour this word is, or -1. */
static int pv_find(uint32_t v, const uint16_t *cand, unsigned n)
{
	unsigned i;

	for (i = 0; i < n; i++)
		if (pv_word(cand[i]) == v)
			return (int) cand[i];

	return -1;
}

static int pv_draw(const char *label, unsigned type, int last,
		   const uint16_t *idx, unsigned n, struct vsig *out)
{
	const struct interp_cfg *ic = &interp_cfgs[interp];
	uint32_t params = PV_PARAMS(type, last);
	char seq[80];
	unsigned i, used = 0;

	current_case = label;

	seq[0] = '\0';
	for (i = 0; i < n; i++)
		used += snprintf(seq + used, sizeof(seq) - used, "%s%u",
				 i ? "," : "", idx[i]);

	iwrite_u16(TP_SLOT, idx, n, label);

	MEAS("type=%u (%s) bit27=%d params=%08x interp=%s "
	     "linker 0x300=%08x 0x301=%08x idx=[%s]", type, tp_name(type),
	     last, params, ic->name, ic->w0, ic->w1, seq);

	if (vsig_draw(label, params, COUNT_WORD(n), TP_SLOT, 0, 0, idx, n,
		      out) < 0)
		return -1;

	pv_histogram(label);

	return 0;
}

/*
 * Samples the mapped pixel and reports the record whose colour it carries.
 * When the mapped point misses a thin primitive by a pixel the nearest drawn
 * pixel is reported instead, so a line sample is a value rather than a hole.
 * Returns the record, -1 for an interpolated or background sample and -2 when
 * the point is off the viewport.
 */
static int pv_point(const char *what, float cx, float cy,
		    const uint16_t *cand, unsigned n)
{
	unsigned sx, sy, ox, oy, r;
	uint32_t v;
	int rec, moved = 0;

	if (!tp_screen(cx, cy, &sx, &sy)) {
		MEAS("sample %s clip %+.3f,%+.3f: outside the mapped viewport",
		     what, cx, cy);
		return -2;
	}

	ox = sx;
	oy = sy;
	v = pixel_at(sx, sy);

	for (r = 1; r <= 2 && v == background; r++) {
		int dx, dy;

		for (dy = -(int) r; dy <= (int) r && v == background; dy++) {
			for (dx = -(int) r; dx <= (int) r; dx++) {
				int px = (int) ox + dx, py = (int) oy + dy;
				uint32_t w;

				if (px < 0 || py < 0 ||
				    px >= TARGET_WIDTH || py >= TARGET_HEIGHT)
					continue;

				w = pixel_at((unsigned) px, (unsigned) py);
				if (w == background)
					continue;

				sx = (unsigned) px;
				sy = (unsigned) py;
				v = w;
				moved = 1;
				break;
			}
		}
	}

	rec = pv_find(v, cand, n);

	MEAS("sample %s clip %+.3f,%+.3f px %u,%u%s = %08x %s", what, cx, cy,
	     sx, sy, moved ? " (nearest drawn pixel)" : "", v,
	     rec >= 0 ? "record" : (v == background ? "background" :
				    "interpolated"));
	if (rec >= 0)
		MEAS("sample %s: %08x is the colour of record %d", what, v, rec);

	return rec;
}

/* The sequences the provoking-vertex cases submit. */
static const uint16_t pv_ab[2] = { 16, 17 };
static const uint16_t pv_l4[4] = { 16, 17, 18, 19 };
static const uint16_t pv_l4r[4] = { 19, 18, 17, 16 };
static const uint16_t pv_tl[3] = { 40, 41, 42 };
static const uint16_t pv_tr[3] = { 43, 44, 45 };
static const uint16_t pv_t6[6] = { 40, 41, 42, 43, 44, 45 };
static const uint16_t pv_tl_rev[3] = { 40, 42, 41 };
static const uint16_t pv_tr_rev[3] = { 43, 45, 44 };
static const uint16_t pv_q4[4] = { 46, 47, 48, 49 };
static const uint16_t pv_q4r[4] = { 49, 48, 47, 46 };
/* The same quad with the fan anchor first, for the sample candidate list. */
static const uint16_t pv_q4a[5] = { 0, 46, 47, 48, 49 };
/* The line records with the type-2 anchor, for the closing-segment sample. */
static const uint16_t pv_l4a[5] = { 0, 16, 17, 18, 19 };
static const uint16_t pv_l_rep[4] = { 16, 17, 17, 19 };
static const uint16_t pv_t_rep[6] = { 40, 40, 42, 43, 44, 45 };
static const uint16_t pv_q_deg[4] = { 46, 47, 47, 49 };

/*
 * §3 gates. Each family's flat configuration must produce a uniform primitive
 * before any bit-27 comparison in that family is interpreted.
 */
static int pv_flat_triangle(const char *label, const uint16_t *idx,
			    float cx, float cy)
{
	struct vsig s;
	int from, ok;

	if (pv_draw(label, TP_TRIS, 1, idx, 3, &s) < 0)
		return 0;

	from = pv_find(pv_last.dominant, idx, 3);
	pv_point("interior", cx, cy, idx, 3);

	ok = s.drawn && pv_last.distinct == 1 && from >= 0;
	check(ok, "%s: %u px, %u distinct colours, dominant %08x = record %d",
	      label, s.drawn, pv_last.distinct, pv_last.dominant, from);

	return ok;
}

static int pv_flat_line(const char *label, const uint16_t *idx)
{
	struct vsig s;
	int from;

	if (pv_draw(label, TP_LINES, 1, idx, 2, &s) < 0)
		return 0;

	from = pv_find(pv_last.dominant, idx, 2);

	check(s.drawn && pv_last.distinct == 1 && from >= 0,
	      "%s: %u px, %u distinct colours, dominant %08x = record %d",
	      label, s.drawn, pv_last.distinct, pv_last.dominant, from);

	return s.drawn && pv_last.distinct == 1 && from >= 0;
}

static int pv_flat_strip(const char *label, const uint16_t *idx)
{
	struct vsig s;
	int a, b, ok;

	if (pv_draw(label, TP_TENC5, 1, idx, 4, &s) < 0)
		return 0;

	a = pv_point("ABC-area", 0.267f, -0.200f, idx, 4);
	b = pv_point("CBD-area", 0.267f, 0.200f, idx, 4);
	ok = s.drawn && a >= 0 && b >= 0;

	check(ok, "%s: %u px, %u distinct colours, samples %d and %d", label,
	      s.drawn, pv_last.distinct, a, b);

	return ok;
}

static int pv_flat_fan(const char *label, const uint16_t *idx)
{
	struct vsig s;
	int a, b, c, ok;

	if (pv_draw(label, TP_TENC6, 1, idx, 4, &s) < 0)
		return 0;

	a = pv_point("lower", 0.000f, -0.233f, pv_q4a, 5);
	b = pv_point("right", 0.533f, 0.167f, pv_q4a, 5);
	c = pv_point("upper", 0.000f, 0.567f, pv_q4a, 5);
	ok = s.drawn && a >= 0 && b >= 0 && c >= 0;

	check(ok, "%s: %u px, %u distinct colours, samples %d %d %d", label,
	      s.drawn, pv_last.distinct, a, b, c);

	return ok;
}

static void test_pv_gate(void)
{
	struct vsig s;

	if (!pv_setup())
		return;

	if (pv_draw("GATE", TP_TRIS, 1, nidx_012, 3, &s) < 0)
		return;

	check(s.drawn == 8192 && s.hash == 0x5eaef4479bdb63c3ull,
	      "known-good triangle: %u px bbox x %u..%u y %u..%u "
	      "hash=%016llx (expect 8192 px 5eaef4479bdb63c3)", s.drawn,
	      s.b.minx, s.b.maxx, s.b.miny, s.b.maxy,
	      (unsigned long long) s.hash);

	tp_summary();
	MEAS("health=ok submissions=%u", submissions);
}

/*
 * §3: the flat paths for independent triangles. The assignment names the
 * constant-across-length words for this family; on triangles they are measured
 * to change nothing, so the check is that the surface is byte-identical to the
 * smooth one, and the triangle-interpolation-disable words are then validated
 * as the flat path the comparisons actually use.
 */
static void pv_cl_inert_case(const char *tag, const uint16_t *idx,
			     float cx, float cy)
{
	struct vsig sm, cl;

	interp = INTERP_SMOOTH;
	if (pv_draw("SMOOTH", TP_TRIS, 1, idx, 3, &sm) < 0)
		return;
	pv_point("centroid", cx, cy, idx, 3);
	check(pv_last.distinct > 1, "%s smooth: %u px, %u distinct colours",
	      tag, sm.drawn, pv_last.distinct);

	interp = INTERP_FLAT_CL;
	if (pv_draw("CL", TP_TRIS, 1, idx, 3, &cl) < 0)
		return;
	pv_point("centroid", cx, cy, idx, 3);

	MEAS("%s: constant-across-length vs smooth: %u px hash=%016llx | "
	     "%u px hash=%016llx wholesurface=%s", tag, cl.drawn,
	     (unsigned long long) cl.hash, sm.drawn,
	     (unsigned long long) sm.hash,
	     cl.hash == sm.hash ? "match" : "differ");
	check(cl.hash == sm.hash && cl.drawn == sm.drawn,
	      "%s: constant-across-length leaves the triangle interpolated", tag);
}

static void pv_flat_triangle_case(const char *tag, const uint16_t *idx,
				  float cx, float cy)
{
	interp = INTERP_FLAT_DIS;
	pv_flat_triangle(tag, idx, cx, cy);
}

static void test_pv_flat_tri(void)
{
	if (!pv_setup())
		return;

	pv_cl_inert_case("L", pv_tl, -0.500f, -0.333f);
	pv_cl_inert_case("R", pv_tr, 0.500f, -0.333f);

	pv_flat_triangle_case("FLAT-L", pv_tl, -0.500f, -0.333f);
	pv_flat_triangle_case("FLAT-R", pv_tr, 0.500f, -0.333f);

	tp_summary();
	MEAS("health=ok submissions=%u", submissions);
}

/* §3: the flat path for lines, with the smooth control beside it. */
static void test_pv_flat_line(void)
{
	struct vsig s;

	if (!pv_setup())
		return;

	interp = INTERP_SMOOTH;
	if (pv_draw("SMOOTH-AB", TP_LINES, 1, pv_ab, 2, &s) < 0)
		return;
	pv_point("AB-mid", -0.500f, -0.600f, pv_ab, 2);
	check(pv_last.distinct > 1,
	      "SMOOTH-AB: %u px, %u distinct colours (interpolated control)",
	      s.drawn, pv_last.distinct);

	interp = INTERP_FLAT_CL;
	if (!pv_flat_line("FLAT-AB", pv_ab))
		return;
	pv_point("AB-t25", -0.625f, -0.600f, pv_ab, 2);
	pv_point("AB-t75", -0.375f, -0.600f, pv_ab, 2);

	tp_summary();
	MEAS("health=ok submissions=%u", submissions);
}

/*
 * §3: the strip and the fan with triangle interpolation disabled. Each
 * generated triangle must have its own stable value, taken from one of its own
 * vertices.
 */
static void test_pv_flat_stripfan(void)
{
	struct vsig s;

	if (!pv_setup())
		return;

	interp = INTERP_SMOOTH;
	if (pv_draw("SMOOTH-STRIP", TP_TENC5, 1, pv_q4, 4, &s) < 0)
		return;
	pv_point("ABC-area", 0.267f, -0.200f, pv_q4, 4);
	check(pv_last.distinct > 2,
	      "SMOOTH-STRIP: %u px, %u distinct colours (interpolated control)",
	      s.drawn, pv_last.distinct);

	pv_anchor_white();
	if (pv_draw("SMOOTH-FAN", TP_TENC6, 1, pv_q4, 4, &s) < 0)
		return;
	pv_point("lower", 0.000f, -0.233f, pv_q4a, 5);
	check(pv_last.distinct > 3,
	      "SMOOTH-FAN: %u px, %u distinct colours (interpolated "
	      "control)", s.drawn, pv_last.distinct);

	interp = INTERP_FLAT_DIS;
	pv_flat_strip("FLAT-STRIP", pv_q4);
	pv_flat_fan("FLAT-FAN", pv_q4);

	tp_summary();
	MEAS("health=ok submissions=%u", submissions);
}

/* §5: independent lines, records 16..19 in both bindings and bit settings. */
static void pv_lines_case(const char *tag, const uint16_t *idx, int last)
{
	struct vsig s;
	char label[40];

	snprintf(label, sizeof(label), "%s-bit27-%d", tag, last);
	if (pv_draw(label, TP_LINES, last, idx, 4, &s) < 0)
		return;

	pv_point("line1-t25", -0.625f, -0.600f, idx, 4);
	pv_point("line1-mid", -0.500f, -0.600f, idx, 4);
	pv_point("line1-t75", -0.375f, -0.600f, idx, 4);
	pv_point("line2-t25", -0.125f, 0.000f, idx, 4);
	pv_point("line2-mid", 0.000f, 0.000f, idx, 4);
	pv_point("line2-t75", 0.125f, 0.000f, idx, 4);

	check(pv_last.distinct == 2,
	      "%s: %u px, %u distinct colours for two uniform lines", label,
	      s.drawn, pv_last.distinct);
}

static void test_pv_lines(void)
{
	if (!pv_setup())
		return;

	interp = INTERP_FLAT_CL;
	if (!pv_flat_line("GATE-LINE", pv_ab))
		return;

	pv_lines_case("L-ABCD", pv_l4, 1);
	pv_lines_case("L-ABCD", pv_l4, 0);
	pv_lines_case("L-BADC", pv_l4r, 1);
	pv_lines_case("L-BADC", pv_l4r, 0);

	tp_summary();
	MEAS("health=ok submissions=%u", submissions);
}

/*
 * §6: the closed and the open polyline over the same four records. The
 * closing segment exists only in type 2, and its sample point is a quarter of
 * the way along it, away from the shared corner.
 */
static void pv_loop_case(const char *tag, const uint16_t *idx, int last,
			 float close_x, float close_y)
{
	struct vsig s;
	char label[40];

	snprintf(label, sizeof(label), "%s-bit27-%d", tag, last);
	if (pv_draw(label, TP_LENC2, last, idx, 4, &s) < 0)
		return;

	pv_point("AB-mid", -0.500f, -0.600f, pv_l4a, 5);
	pv_point("BC-mid", -0.250f, -0.300f, pv_l4a, 5);
	pv_point("CD-mid", 0.000f, 0.000f, pv_l4a, 5);
	pv_point("close-mid", close_x, close_y, pv_l4a, 5);

	check(pv_last.distinct == 4,
	      "%s: %u px, %u distinct colours for four segments", label,
	      s.drawn, pv_last.distinct);
}

static void pv_open_case(const char *tag, const uint16_t *idx, int last)
{
	struct vsig s;
	char label[40];

	snprintf(label, sizeof(label), "%s-bit27-%d", tag, last);
	if (pv_draw(label, TP_LENC3, last, idx, 4, &s) < 0)
		return;

	pv_point("AB-mid", -0.500f, -0.600f, idx, 4);
	pv_point("BC-mid", -0.250f, -0.300f, idx, 4);
	pv_point("CD-mid", 0.000f, 0.000f, idx, 4);

	check(pv_last.distinct == 3,
	      "%s: %u px, %u distinct colours for three segments", label,
	      s.drawn, pv_last.distinct);
}

static void test_pv_loop(void)
{
	if (!pv_setup())
		return;

	/*
	 * The measured closure is the last vertex to record 0, not to the first
	 * submitted vertex, so the anchor is screened white and the closing sample
	 * sits on that segment: 19 -> (0,0.5) forward, 16 -> (0,0.5) reversed.
	 */
	pv_anchor_white();
	interp = INTERP_FLAT_CL;
	if (!pv_flat_line("GATE-LINE", pv_ab))
		return;

	pv_loop_case("P2-ABCD", pv_l4, 1, 0.125f, 0.250f);
	pv_loop_case("P2-ABCD", pv_l4, 0, 0.125f, 0.250f);
	pv_loop_case("P2-DCBA", pv_l4r, 1, -0.375f, -0.050f);
	pv_loop_case("P2-DCBA", pv_l4r, 0, -0.375f, -0.050f);

	tp_summary();
	MEAS("health=ok submissions=%u", submissions);
}

static void test_pv_openlines(void)
{
	if (!pv_setup())
		return;

	interp = INTERP_FLAT_CL;
	if (!pv_flat_line("GATE-LINE", pv_ab))
		return;

	pv_open_case("P3-ABCD", pv_l4, 1);
	pv_open_case("P3-ABCD", pv_l4, 0);
	pv_open_case("P3-DCBA", pv_l4r, 1);
	pv_open_case("P3-DCBA", pv_l4r, 0);

	tp_summary();
	MEAS("health=ok submissions=%u", submissions);
}

/* §7: two independent triangles in one draw. */
static void test_pv_tris(void)
{
	struct vsig s;
	int a, b;

	if (!pv_setup())
		return;

	interp = INTERP_FLAT_DIS;
	if (!pv_flat_triangle("GATE-TRI", pv_tl, -0.500f, -0.333f))
		return;

	if (pv_draw("T6-bit27-1", TP_TRIS, 1, pv_t6, 6, &s) < 0)
		return;
	a = pv_point("L-centroid", -0.500f, -0.333f, pv_t6, 6);
	b = pv_point("R-centroid", 0.500f, -0.333f, pv_t6, 6);
	check(a >= 0 && b >= 0 && pv_last.distinct == 2,
	      "T6-bit27-1: %u px, %u distinct colours, L=%d R=%d", s.drawn,
	      pv_last.distinct, a, b);

	if (pv_draw("T6-bit27-0", TP_TRIS, 0, pv_t6, 6, &s) < 0)
		return;
	a = pv_point("L-centroid", -0.500f, -0.333f, pv_t6, 6);
	b = pv_point("R-centroid", 0.500f, -0.333f, pv_t6, 6);
	check(a >= 0 && b >= 0 && pv_last.distinct == 2,
	      "T6-bit27-0: %u px, %u distinct colours, L=%d R=%d", s.drawn,
	      pv_last.distinct, a, b);

	tp_summary();
	MEAS("health=ok submissions=%u", submissions);
}

/* §7: one triangle with its last two vertices swapped. */
static void pv_rev_case(const char *tag, const uint16_t *idx, int last,
			float cx, float cy)
{
	struct vsig s;
	char label[40];
	int rec;

	snprintf(label, sizeof(label), "%s-bit27-%d", tag, last);
	if (pv_draw(label, TP_TRIS, last, idx, 3, &s) < 0)
		return;

	rec = pv_point("centroid", cx, cy, idx, 3);

	check(rec >= 0, "%s: %u px, %u distinct colours, selected record %d",
	      label, s.drawn, pv_last.distinct, rec);
}

static void test_pv_trisrev(void)
{
	if (!pv_setup())
		return;

	interp = INTERP_FLAT_DIS;
	if (!pv_flat_triangle("GATE-TRI", pv_tl, -0.500f, -0.333f))
		return;

	pv_rev_case("L-ACB", pv_tl_rev, 1, -0.500f, -0.333f);
	pv_rev_case("L-ACB", pv_tl_rev, 0, -0.500f, -0.333f);
	pv_rev_case("R-ACB", pv_tr_rev, 1, 0.500f, -0.333f);
	pv_rev_case("R-ACB", pv_tr_rev, 0, 0.500f, -0.333f);

	tp_summary();
	MEAS("health=ok submissions=%u", submissions);
}

/* §8: the strip, forward and reversed. */
static void pv_strip_case(const char *tag, const uint16_t *idx, int last)
{
	struct vsig s;
	char label[40];
	int a, b;

	snprintf(label, sizeof(label), "%s-bit27-%d", tag, last);
	if (pv_draw(label, TP_TENC5, last, idx, 4, &s) < 0)
		return;

	a = pv_point("ABC-area", 0.267f, -0.200f, idx, 4);
	b = pv_point("CBD-area", 0.267f, 0.200f, idx, 4);

	check(a >= 0 && b >= 0,
	      "%s: %u px, %u distinct colours, ABC-area=%d CBD-area=%d",
	      label, s.drawn, pv_last.distinct, a, b);
}

static void test_pv_strip(void)
{
	if (!pv_setup())
		return;

	interp = INTERP_FLAT_DIS;
	if (!pv_flat_strip("GATE-STRIP", pv_q4))
		return;

	pv_strip_case("S-ABCD", pv_q4, 1);
	pv_strip_case("S-ABCD", pv_q4, 0);
	pv_strip_case("S-DCBA", pv_q4r, 1);
	pv_strip_case("S-DCBA", pv_q4r, 0);

	tp_summary();
	MEAS("health=ok submissions=%u", submissions);
}

/* §9: the fan, forward and reversed. */
static void pv_fan_case(const char *tag, const uint16_t *idx, int last)
{
	struct vsig s;
	char label[40];
	int a, b, c;

	snprintf(label, sizeof(label), "%s-bit27-%d", tag, last);
	if (pv_draw(label, TP_TENC6, last, idx, 4, &s) < 0)
		return;

	a = pv_point("lower", 0.000f, -0.233f, pv_q4a, 5);
	b = pv_point("right", 0.533f, 0.167f, pv_q4a, 5);
	c = pv_point("upper", 0.000f, 0.567f, pv_q4a, 5);

	check(a >= 0 && b >= 0 && c >= 0,
	      "%s: %u px, %u distinct colours, lower=%d right=%d upper=%d",
	      label, s.drawn, pv_last.distinct, a, b, c);
}

static void test_pv_fan(void)
{
	if (!pv_setup())
		return;

	pv_anchor_white();
	interp = INTERP_FLAT_DIS;
	if (!pv_flat_fan("GATE-FAN", pv_q4))
		return;

	pv_fan_case("F-ABCD", pv_q4, 1);
	pv_fan_case("F-ABCD", pv_q4, 0);
	pv_fan_case("F-DCBA", pv_q4r, 1);
	pv_fan_case("F-DCBA", pv_q4r, 0);

	tp_summary();
	MEAS("health=ok submissions=%u", submissions);
}

/* §10: repeated and shared vertices. */
static void pv_rep_lines(const char *tag, const uint16_t *idx, int last)
{
	struct vsig s;
	char label[40];

	snprintf(label, sizeof(label), "%s-bit27-%d", tag, last);
	if (pv_draw(label, TP_LINES, last, idx, 4, &s) < 0)
		return;

	pv_point("line1-mid", -0.500f, -0.600f, idx, 4);
	pv_point("line2-mid", 0.000f, -0.300f, idx, 4);

	check(pv_last.distinct == 2,
	      "%s: %u px, %u distinct colours for two lines", label, s.drawn,
	      pv_last.distinct);
}

static void pv_rep_open(const char *tag, const uint16_t *idx, int last)
{
	struct vsig s;
	char label[40];

	snprintf(label, sizeof(label), "%s-bit27-%d", tag, last);
	if (pv_draw(label, TP_LENC3, last, idx, 4, &s) < 0)
		return;

	pv_point("AB-mid", -0.500f, -0.600f, idx, 4);
	pv_point("BD-mid", 0.000f, -0.300f, idx, 4);

	check(pv_last.distinct == 2,
	      "%s: %u px, %u distinct colours, the repeated segment draws "
	      "nothing", label, s.drawn, pv_last.distinct);
}

static void pv_rep_tris(int last)
{
	struct vsig s;
	char label[40];
	int rec;

	snprintf(label, sizeof(label), "R-T6-bit27-%d", last);
	if (pv_draw(label, TP_TRIS, last, pv_t_rep, 6, &s) < 0)
		return;

	rec = pv_point("R-centroid", 0.500f, -0.333f, pv_t_rep, 6);

	check(rec >= 0 && pv_last.distinct == 1,
	      "%s: %u px, %u distinct colours, the surviving triangle selects "
	      "record %d", label, s.drawn, pv_last.distinct, rec);
}

static void pv_rep_strip(int last)
{
	struct vsig s;
	char label[40];

	snprintf(label, sizeof(label), "R-S-bit27-%d", last);
	if (pv_draw(label, TP_TENC5, last, pv_q_deg, 4, &s) < 0)
		return;

	check(s.drawn == 0, "%s: [46,47,47,49] drawn=%u (both generated "
	      "triangles degenerate)", label, s.drawn);
}

static void pv_rep_fan(int last)
{
	struct vsig s;
	char label[40];
	int a, b;

	snprintf(label, sizeof(label), "R-F-bit27-%d", last);
	if (pv_draw(label, TP_TENC6, last, pv_q_deg, 4, &s) < 0)
		return;

	a = pv_point("lower", 0.000f, -0.233f, pv_q4a, 5);
	b = pv_point("upper-low", 0.000f, 0.167f, pv_q4a, 5);

	check(a >= 0 && b >= 0,
	      "%s: %u px, %u distinct colours, lower=%d upper-low=%d "
	      "(the zero-area triangle draws nothing)", label, s.drawn,
	      pv_last.distinct, a, b);
}

static void test_pv_repeat(void)
{
	if (!pv_setup())
		return;

	interp = INTERP_FLAT_CL;
	if (!pv_flat_line("GATE-LINE", pv_ab))
		return;

	pv_rep_lines("R-LINES", pv_l_rep, 1);
	pv_rep_lines("R-LINES", pv_l_rep, 0);

	pv_rep_open("R-P3", pv_l_rep, 1);
	pv_rep_open("R-P3", pv_l_rep, 0);

	interp = INTERP_FLAT_DIS;
	pv_rep_tris(1);
	pv_rep_tris(0);

	pv_anchor_white();
	if (!pv_flat_strip("GATE-STRIP", pv_q4))
		return;

	pv_rep_strip(1);
	pv_rep_strip(0);
	pv_rep_fan(1);
	pv_rep_fan(0);

	tp_summary();
	MEAS("health=ok submissions=%u", submissions);
}

/* §11: bit-27 independence from the interpolation mode. */
static void pv_mode_case(const char *label, int last, float cx, float cy,
			 int smooth)
{
	struct vsig s;
	int rec;

	if (pv_draw(label, TP_TRIS, last, pv_tl, 3, &s) < 0)
		return;

	rec = pv_point("centroid", cx, cy, pv_tl, 3);

	if (smooth)
		check(pv_last.distinct > 1,
		      "%s: %u px, %u distinct colours (interpolated control)",
		      label, s.drawn, pv_last.distinct);
	else
		check(rec >= 0 && pv_last.distinct == 1,
		      "%s: %u px, %u distinct colours, selected record %d",
		      label, s.drawn, pv_last.distinct, rec);
}

static void test_pv_mode(void)
{
	if (!pv_setup())
		return;

	interp = INTERP_SMOOTH;
	pv_mode_case("SMOOTH-bit27-1", 1, -0.500f, -0.333f, 1);
	pv_mode_case("SMOOTH-bit27-0", 0, -0.500f, -0.333f, 1);

	interp = INTERP_FLAT_CL;
	pv_mode_case("CL-bit27-1", 1, -0.500f, -0.333f, 1);
	pv_mode_case("CL-bit27-0", 0, -0.500f, -0.333f, 1);

	interp = INTERP_FLAT_DIS;
	pv_mode_case("FLAT-bit27-1", 1, -0.500f, -0.333f, 0);
	pv_mode_case("FLAT-bit27-0", 0, -0.500f, -0.333f, 0);

	tp_summary();
	MEAS("health=ok submissions=%u", submissions);
}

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
	{ "idx-align", test_idx_align },
	{ "idx-byteorder", test_idx_order },
	{ "idx-offset", test_idx_offset },
	{ "nonindexed-refs", test_nonindexed_refs },
	{ "nonindexed-base", test_nonindexed_base },
	{ "nonindexed-first", test_nonindexed_first },
	{ "nonindexed-offset", test_nonindexed_offset },
	{ "nonindexed-combo", test_nonindexed_combo },
	{ "nonindexed-ptrs", test_nonindexed_ptrs },
	{ "nonindexed-count", test_nonindexed_count },
	{ "nonindexed-idxptr", test_nonindexed_idxptr },
	{ "prim-gate", test_prim_gate },
	{ "prim-refs", test_prim_refs },
	{ "prim-points", test_prim_points },
	{ "prim-lines", test_prim_lines },
	{ "prim-linestrip", test_prim_linestrip },
	{ "prim-lineloop", test_prim_lineloop },
	{ "prim-tris", test_prim_tris },
	{ "prim-tristrip", test_prim_tristrip },
	{ "prim-trifan", test_prim_trifan },
	{ "prim-order", test_prim_order },
	{ "pv-gate", test_pv_gate },
	{ "pv-flat-tri", test_pv_flat_tri },
	{ "pv-flat-line", test_pv_flat_line },
	{ "pv-flat-stripfan", test_pv_flat_stripfan },
	{ "pv-lines", test_pv_lines },
	{ "pv-loop", test_pv_loop },
	{ "pv-openlines", test_pv_openlines },
	{ "pv-tris", test_pv_tris },
	{ "pv-trisrev", test_pv_trisrev },
	{ "pv-strip", test_pv_strip },
	{ "pv-fan", test_pv_fan },
	{ "pv-repeat", test_pv_repeat },
	{ "pv-mode", test_pv_mode },
	{ "index-base", test_index_base },
	{ "index", test_index },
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
