/*
 * probe_perm.c - s68: the complete vertex -> fragment varying path for cube
 * coordinates, on the NVIDIA blob GLES 2.0 runtime (Tegra 2, Toshiba AC100).
 *
 * Two modes:
 *
 *   direct   one program; the fragment shader samples
 *            textureCube(u_cube, u_dir) from a uniform.  Reference samples for
 *            every direction in directions.tsv.
 *
 *   matrix   six vertex shader variants x six fragment shader variants.  The
 *            vertex shader writes vdir = a_dir.<Pv> from a live attribute; the
 *            fragment shader samples textureCube(u_cube, vdir.<Pf>).  All 36
 *            pairs are linked and every pair is sampled for every base
 *            direction.
 *
 * The texture is the s66 pattern cube: R = face id (25,50,75,100,125,150 for
 * +X,-X,+Y,-Y,+Z,-Z), G = column ramp, B = row ramp, A = 255, 64x64 per face,
 * NEAREST filter, CLAMP_TO_EDGE, level 0 only.  The constants and decoders are
 * copied from s66 unchanged so its face/S/T decode applies as-is.  Data row 0
 * is the first row handed to glTexImage2D, i.e. t = 0.
 *
 * Usage:
 *   probe_perm <direct|matrix> <shader-dir> <directions.tsv> <csv> <log-dir>
 *
 * Compile and link logs go to <log-dir>; the sample table to <csv>.  A summary
 * of every program (locations, status, GL errors) is written next to the CSV as
 * programs.csv.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>

#define FACE_N       64
#define NFACE        6
#define SURF_N       64
#define NPERM        6
#define NPAIR        (NPERM * NPERM)
#define NDIR_MAX     128
#define REPS         2
#define MAX_ATTRIB   8

static const char *perm_name[NPERM] = {
    "xyz", "xzy", "yxz", "yzx", "zxy", "zyx"
};

static const char *face_name[NFACE] = {
    "+X", "-X", "+Y", "-Y", "+Z", "-Z"
};

/* Pattern-mode R value identifying the face (s66). */
static const unsigned char face_r[NFACE] = { 25, 50, 75, 100, 125, 150 };

typedef struct {
    char  id[40];
    char  base[8];
    char  perm[4];
    float x, y, z;
} Dir;

typedef struct {
    const char *vp;
    const char *fp;
    GLuint prog;
    GLint  a_pos, a_dir, u_cube, u_dir;
    int    vs_ok, fs_ok, link_ok, ok;
} Prog;

static Dir  dirs[NDIR_MAX];
static int  ndir;

static GLuint tex, posbuf, dirbuf;
static int    nerr;
static unsigned char facebuf[NFACE * FACE_N * FACE_N * 4];

/* ------------------------------------------------------------------ utils */

static void check(const char *what)
{
    GLenum e = glGetError();
    if (e != GL_NO_ERROR) {
        nerr++;
        printf("[gl] %s -> 0x%04x\n", what, (unsigned)e);
    }
}

static char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    long  n;
    char *buf;
    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    buf = (char *)malloc((size_t)n + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        fclose(f);
        return NULL;
    }
    buf[n] = '\0';
    fclose(f);
    return buf;
}

/* Compile one stage and write its info log to <logdir>/<role>_<perm>.log. */
static GLuint compile_src(GLenum type, const char *src, const char *role,
                          const char *perm, const char *logdir, int *ok)
{
    GLuint s = glCreateShader(type);
    GLint  status = 0;
    GLsizei n = 0;
    char   log[4096];
    char   path[512];
    FILE  *f;

    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &status);
    log[0] = '\0';
    glGetShaderInfoLog(s, sizeof log, &n, log);

    snprintf(path, sizeof path, "%s/%s_%s.log", logdir, role, perm);
    f = fopen(path, "w");
    if (f) {
        fprintf(f, "%s %s %s compile = %s\n", role, perm,
                type == GL_VERTEX_SHADER ? "vertex" : "fragment",
                status ? "OK" : "FAILED");
        fprintf(f, "%.*s\n", (int)n, log);
        fclose(f);
    }
    printf("%-8s %-4s compile = %s", role, perm, status ? "OK" : "FAILED");
    if (!status)
        printf("  log: %.*s", (int)n, log);
    printf("\n");
    *ok = status ? 1 : 0;
    return s;
}

/* ------------------------------------------------------------- textures */

static unsigned char ramp(int i)
{
    return (unsigned char)((i * 255 + (FACE_N - 1) / 2) / (FACE_N - 1));
}

static int decode_index(unsigned char v)
{
    return ((int)v * (FACE_N - 1) + 127) / 255;
}

static float texel_centre(int i)
{
    return ((float)i + 0.5f) / (float)FACE_N;
}

static void build_pattern(void)
{
    int f, row, col;
    for (f = 0; f < NFACE; f++) {
        for (row = 0; row < FACE_N; row++) {
            for (col = 0; col < FACE_N; col++) {
                unsigned char *p = facebuf +
                    ((f * FACE_N * FACE_N) + row * FACE_N + col) * 4;
                p[0] = face_r[f];
                p[1] = ramp(col);
                p[2] = ramp(row);
                p[3] = 255;
            }
        }
    }
}

static void upload_faces(void)
{
    int f;
    build_pattern();
    glBindTexture(GL_TEXTURE_CUBE_MAP, tex);
    for (f = 0; f < NFACE; f++)
        glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, GL_RGBA,
                     FACE_N, FACE_N, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                     facebuf + f * FACE_N * FACE_N * 4);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    check("cube upload / parameters");
}

/* -------------------------------------------------------------- sampling */

static int classify(const unsigned char px[4])
{
    int best = -1, bestd = 1 << 30, f;
    for (f = 0; f < NFACE; f++) {
        int e = (int)px[0] - (int)face_r[f];
        if (e < 0)
            e = -e;
        if (e < bestd) {
            bestd = e;
            best = f;
        }
    }
    return bestd <= 6 ? best : -1;
}

static void bind_attribs(const Prog *p)
{
    int i;
    for (i = 0; i < MAX_ATTRIB; i++)
        glDisableVertexAttribArray((GLuint)i);

    glBindBuffer(GL_ARRAY_BUFFER, posbuf);
    glEnableVertexAttribArray((GLuint)p->a_pos);
    glVertexAttribPointer((GLuint)p->a_pos, 2, GL_FLOAT, GL_FALSE, 0, 0);

    if (p->a_dir >= 0) {
        glBindBuffer(GL_ARRAY_BUFFER, dirbuf);
        glEnableVertexAttribArray((GLuint)p->a_dir);
        glVertexAttribPointer((GLuint)p->a_dir, 3, GL_FLOAT, GL_FALSE, 0, 0);
    }
}

static void draw_attr(const Dir *d, unsigned char px[4])
{
    float v[12];
    int i;
    for (i = 0; i < 4; i++) {
        v[3 * i + 0] = d->x;
        v[3 * i + 1] = d->y;
        v[3 * i + 2] = d->z;
    }
    glBindBuffer(GL_ARRAY_BUFFER, dirbuf);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof v, v);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glFinish();
    glReadPixels(SURF_N / 2, SURF_N / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
}

static void draw_uniform(GLint u_dir, const Dir *d, unsigned char px[4])
{
    glClear(GL_COLOR_BUFFER_BIT);
    glUniform3f(u_dir, d->x, d->y, d->z);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glFinish();
    glReadPixels(SURF_N / 2, SURF_N / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
}

/* ------------------------------------------------------------ directions */

static int load_dirs(const char *path)
{
    FILE *f = fopen(path, "r");
    char  line[256];
    if (!f) {
        fprintf(stderr, "cannot open '%s'\n", path);
        return -1;
    }
    if (!fgets(line, sizeof line, f)) {
        fclose(f);
        return -1;
    }
    while (fgets(line, sizeof line, f)) {
        Dir *d;
        if (ndir >= NDIR_MAX) {
            fprintf(stderr, "direction table overflow\n");
            fclose(f);
            return -1;
        }
        d = &dirs[ndir];
        if (sscanf(line, "%39s %7s %3s %f %f %f", d->id, d->base, d->perm,
                   &d->x, &d->y, &d->z) != 6) {
            fprintf(stderr, "bad direction line: %s", line);
            fclose(f);
            return -1;
        }
        ndir++;
    }
    fclose(f);
    return ndir;
}

/* -------------------------------------------------------------- programs */

static void make_prog(Prog *p, const char *shdir, const char *logdir,
                      const char *vname, const char *fname,
                      const char *vsperm, const char *fsperm)
{
    char  path[512];
    char *vsrc, *fsrc;
    GLuint vs, fs;
    GLsizei n = 0;
    char   log[4096];
    FILE  *f;

    snprintf(path, sizeof path, "%s/%s", shdir, vname);
    vsrc = read_file(path);
    snprintf(path, sizeof path, "%s/%s", shdir, fname);
    fsrc = read_file(path);
    if (!vsrc || !fsrc) {
        printf("FATAL: cannot read %s / %s\n", vname, fname);
        exit(3);
    }

    vs = compile_src(GL_VERTEX_SHADER, vsrc, "vs", vsperm, logdir, &p->vs_ok);
    fs = compile_src(GL_FRAGMENT_SHADER, fsrc, "fs", fsperm, logdir, &p->fs_ok);

    p->prog = glCreateProgram();
    glAttachShader(p->prog, vs);
    glAttachShader(p->prog, fs);
    glLinkProgram(p->prog);
    glGetProgramiv(p->prog, GL_LINK_STATUS, &p->link_ok);
    log[0] = '\0';
    glGetProgramInfoLog(p->prog, sizeof log, &n, log);
    snprintf(path, sizeof path, "%s/link_%s_%s.log", logdir, vsperm, fsperm);
    f = fopen(path, "w");
    if (f) {
        fprintf(f, "link %s+%s = %s\n%.*s\n", vsperm, fsperm,
                p->link_ok ? "OK" : "FAILED", (int)n, log);
        fclose(f);
    }
    printf("link %s+%s = %s\n", vsperm, fsperm, p->link_ok ? "OK" : "FAILED");
    if (!p->link_ok)
        printf("  log: %.*s", (int)n, log);

    free(vsrc);
    free(fsrc);

    p->a_pos = glGetAttribLocation(p->prog, "a_pos");
    p->a_dir = glGetAttribLocation(p->prog, "a_dir");
    p->u_dir = glGetUniformLocation(p->prog, "u_dir");
    p->u_cube = glGetUniformLocation(p->prog, "u_cube");
    p->ok = p->vs_ok && p->fs_ok && p->link_ok && p->a_pos >= 0 &&
            p->u_cube >= 0 && (p->a_dir >= 0 || p->u_dir >= 0);

    if (p->link_ok) {
        glUseProgram(p->prog);
        glUniform1i(p->u_cube, 0);
        check("uniform setup");
    }
}

/* ------------------------------------------------------------------ main */

int main(int argc, char **argv)
{
    EGLDisplay dpy;
    EGLConfig cfg;
    EGLint ncfg = 0, maj = 0, min = 0, maxcube = 0;
    EGLSurface surf;
    EGLContext ctx;
    const GLubyte *str;
    static const EGLint cfg_attr[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_NONE
    };
    static const EGLint pb_attr[] = {
        EGL_WIDTH, SURF_N, EGL_HEIGHT, SURF_N, EGL_NONE
    };
    static const EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    static const GLfloat quad[] = {
        -1.0f, -1.0f,   1.0f, -1.0f,   -1.0f, 1.0f,   1.0f, 1.0f,
    };
    const char *mode, *shdir, *dirpath, *csvpath, *logdir;
    Prog direct, pairs[NPAIR];
    Prog *all[1 + NPAIR];
    int  nprog = 0, i, j, k, r, npair = 0;
    FILE *csv, *pcsv;
    char  path[512];
    unsigned char px[4];
    int  ncase = 0, nstable = 0, nunstable = 0;

    setvbuf(stdout, NULL, _IONBF, 0);

    if (argc < 6) {
        fprintf(stderr,
                "usage: %s <direct|matrix> <shader-dir> <directions.tsv> "
                "<csv> <log-dir>\n", argv[0]);
        return 64;
    }
    mode = argv[1];
    shdir = argv[2];
    dirpath = argv[3];
    csvpath = argv[4];
    logdir = argv[5];

    if (strcmp(mode, "direct") != 0 && strcmp(mode, "matrix") != 0) {
        fprintf(stderr, "unknown mode '%s'\n", mode);
        return 64;
    }
    if (load_dirs(dirpath) <= 0)
        return 64;

    printf("# probe_perm mode=%s dirs=%d reps=%d\n", mode, ndir, REPS);
    printf("# DISPLAY=%s\n", getenv("DISPLAY") ? getenv("DISPLAY") : "(unset)");

    dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, &maj, &min)) {
        printf("FATAL: eglInitialize failed 0x%04x\n", (unsigned)eglGetError());
        return 1;
    }
    printf("EGL_VERSION = %s\n", eglQueryString(dpy, EGL_VERSION));
    printf("EGL_VENDOR  = %s\n", eglQueryString(dpy, EGL_VENDOR));

    if (!eglChooseConfig(dpy, cfg_attr, &cfg, 1, &ncfg) || ncfg < 1) {
        printf("FATAL: eglChooseConfig 0x%04x\n", (unsigned)eglGetError());
        return 1;
    }
    surf = eglCreatePbufferSurface(dpy, cfg, pb_attr);
    ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
    if (surf == EGL_NO_SURFACE || ctx == EGL_NO_CONTEXT ||
        !eglMakeCurrent(dpy, surf, surf, ctx)) {
        printf("FATAL: EGL context 0x%04x\n", (unsigned)eglGetError());
        return 1;
    }

    str = glGetString(GL_VENDOR);
    printf("GL_VENDOR   = %s\n", str ? (const char *)str : "(null)");
    if (!str || strstr((const char *)str, "NVIDIA") == NULL) {
        printf("FATAL: GL_VENDOR is not the NVIDIA blob, aborting\n");
        return 1;
    }
    str = glGetString(GL_RENDERER);
    printf("GL_RENDERER = %s\n", str ? (const char *)str : "(null)");
    str = glGetString(GL_VERSION);
    printf("GL_VERSION  = %s\n", str ? (const char *)str : "(null)");
    str = glGetString(GL_SHADING_LANGUAGE_VERSION);
    printf("GLSL_VERSION= %s\n", str ? (const char *)str : "(null)");
    glGetIntegerv(GL_MAX_CUBE_MAP_TEXTURE_SIZE, &maxcube);
    printf("GL_MAX_CUBE_MAP_TEXTURE_SIZE = %d\n", maxcube);
    if (maxcube < FACE_N) {
        printf("FATAL: cube map too small for %d-pixel faces\n", FACE_N);
        return 1;
    }

    glViewport(0, 0, SURF_N, SURF_N);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glGenBuffers(1, &posbuf);
    glBindBuffer(GL_ARRAY_BUFFER, posbuf);
    glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
    glGenBuffers(1, &dirbuf);
    glBindBuffer(GL_ARRAY_BUFFER, dirbuf);
    glBufferData(GL_ARRAY_BUFFER, 4 * 3 * sizeof(GLfloat), NULL, GL_DYNAMIC_DRAW);

    glGenTextures(1, &tex);
    glActiveTexture(GL_TEXTURE0);
    upload_faces();

    /* Reference program: also the completeness check for both modes. */
    direct.vp = "direct";
    direct.fp = "direct";
    make_prog(&direct, shdir, logdir, "direct.vert", "direct.frag",
              "direct", "direct");
    all[nprog++] = &direct;

    if (strcmp(mode, "matrix") == 0) {
        for (i = 0; i < NPERM; i++) {
            for (j = 0; j < NPERM; j++) {
                Prog *p = &pairs[npair++];
                char vn[32], fn[32];
                snprintf(vn, sizeof vn, "vs_%s.vert", perm_name[i]);
                snprintf(fn, sizeof fn, "fs_%s.frag", perm_name[j]);
                p->vp = perm_name[i];
                p->fp = perm_name[j];
                make_prog(p, shdir, logdir, vn, fn, perm_name[i], perm_name[j]);
                all[nprog++] = p;
            }
        }
    }

    {
        char pdir[512];
        char *slash;
        snprintf(pdir, sizeof pdir, "%s", csvpath);
        slash = strrchr(pdir, '/');
        if (slash)
            *slash = '\0';
        else
            strcpy(pdir, ".");
        snprintf(path, sizeof path, "%s/programs_%s.csv", pdir, mode);
        pcsv = fopen(path, "w");
    }
    if (!pcsv) {
        printf("FATAL: cannot write programs csv\n");
        return 4;
    }
    fprintf(pcsv, "mode,vs_perm,fs_perm,prog,vs_compile,fs_compile,link,"
                  "a_pos,a_dir,u_cube,a_dir_active,ok,gl_errors\n");
    for (k = 0; k < nprog; k++) {
        Prog *p = all[k];
        fprintf(pcsv, "%s,%s,%s,%u,%s,%s,%s,%d,%d,%d,%d,%d,%d\n",
                mode, p->vp, p->fp, (unsigned)p->prog,
                p->vs_ok ? "OK" : "FAIL", p->fs_ok ? "OK" : "FAIL",
                p->link_ok ? "OK" : "FAIL",
                (int)p->a_pos, (int)p->a_dir, (int)p->u_cube,
                p->a_dir >= 0 ? 1 : 0, p->ok, nerr);
        if (!p->ok)
            printf("FATAL: program %s+%s incomplete (a_pos=%d a_dir=%d "
                   "u_cube=%d)\n", p->vp, p->fp, (int)p->a_pos, (int)p->a_dir,
                   (int)p->u_cube);
    }
    fclose(pcsv);

    /* Every program must be complete before any measurement is trusted. */
    for (k = 0; k < nprog; k++) {
        if (!all[k]->ok) {
            printf("FATAL: incomplete program in %s mode\n", mode);
            return 5;
        }
    }

    /* Completeness probe: (0,0,1) must reach the +Z face through the direct
     * program before any case is measured. */
    glUseProgram(direct.prog);
    bind_attribs(&direct);
    {
        Dir z;
        int f;
        strcpy(z.id, "completeness");
        strcpy(z.base, "ZD");
        strcpy(z.perm, "xyz");
        z.x = 0.0f;
        z.y = 0.0f;
        z.z = 1.0f;
        draw_uniform(direct.u_dir, &z, px);
        f = classify(px);
        printf("completeness dir=(0,0,1) px=%u %u %u %u face=%s\n",
               px[0], px[1], px[2], px[3],
               f >= 0 ? face_name[f] : "?");
        if (f != 4) {
            printf("FATAL: cube texture not complete or +Z unreachable\n");
            return 6;
        }
    }
    check("completeness probe");

    csv = fopen(csvpath, "w");
    if (!csv) {
        printf("FATAL: cannot open '%s'\n", csvpath);
        return 4;
    }
    fprintf(csv, "mode,vs_perm,fs_perm,dir_id,base,perm,rep,dx,dy,dz,"
                 "r,g,b,a,face,s_tex,t_tex\n");

    if (strcmp(mode, "direct") == 0) {
        glUseProgram(direct.prog);
        bind_attribs(&direct);
        for (i = 0; i < ndir; i++) {
            int first = -1, stable = 1;
            float s0 = -1.0f, t0 = -1.0f;
            for (r = 0; r < REPS; r++) {
                int f;
                float s = -1.0f, t = -1.0f;
                draw_uniform(direct.u_dir, &dirs[i], px);
                f = classify(px);
                if (f >= 0) {
                    s = texel_centre(decode_index(px[1]));
                    t = texel_centre(decode_index(px[2]));
                }
                if (r == 0) {
                    first = f; s0 = s; t0 = t;
                } else if (f != first || s != s0 || t != t0) {
                    stable = 0;
                }
                fprintf(csv, "direct,direct,direct,%s,%s,%s,%d,%.6f,%.6f,%.6f,"
                             "%u,%u,%u,%u,%s,%.6f,%.6f\n",
                        dirs[i].id, dirs[i].base, dirs[i].perm, r,
                        (double)dirs[i].x, (double)dirs[i].y,
                        (double)dirs[i].z, px[0], px[1], px[2], px[3],
                        first >= 0 ? face_name[first] : "?", (double)s0,
                        (double)t0);
            }
            ncase++;
            if (stable)
                nstable++;
            else
                nunstable++;
            if (!stable)
                printf("  UNSTABLE across reps: %s\n", dirs[i].id);
            printf("%-16s base=%s perm=%s dir=(% .3f,% .3f,% .3f) "
                   "px=%3u %3u %3u %3u face=%s s=%.4f t=%.4f\n",
                   dirs[i].id, dirs[i].base, dirs[i].perm,
                   (double)dirs[i].x, (double)dirs[i].y, (double)dirs[i].z,
                   px[0], px[1], px[2], px[3],
                   first >= 0 ? face_name[first] : "?", (double)s0, (double)t0);
        }
    } else {
        /* Matrix mode: one base direction per face direction, all 36 pairs. */
        for (k = 0; k < npair; k++) {
            Prog *p = &pairs[k];
            glUseProgram(p->prog);
            bind_attribs(p);
            for (i = 0; i < ndir; i++) {
                int first = -1, stable = 1;
                float s0 = -1.0f, t0 = -1.0f;
                if (strcmp(dirs[i].perm, "xyz") != 0)
                    continue;   /* base directions only */
                for (r = 0; r < REPS; r++) {
                    int f;
                    float s = -1.0f, t = -1.0f;
                    draw_attr(&dirs[i], px);
                    f = classify(px);
                    if (f >= 0) {
                        s = texel_centre(decode_index(px[1]));
                        t = texel_centre(decode_index(px[2]));
                    }
                    if (r == 0) {
                        first = f; s0 = s; t0 = t;
                    } else if (f != first || s != s0 || t != t0) {
                        stable = 0;
                    }
                    fprintf(csv, "matrix,%s,%s,%s,%s,%s,%d,%.6f,%.6f,%.6f,"
                                 "%u,%u,%u,%u,%s,%.6f,%.6f\n",
                            p->vp, p->fp, dirs[i].id, dirs[i].base,
                            dirs[i].perm, r, (double)dirs[i].x,
                            (double)dirs[i].y, (double)dirs[i].z,
                            px[0], px[1], px[2], px[3],
                            first >= 0 ? face_name[first] : "?", (double)s0,
                            (double)t0);
                }
                ncase++;
                if (stable)
                    nstable++;
                else {
                    nunstable++;
                    printf("  UNSTABLE %s+%s %s\n", p->vp, p->fp, dirs[i].id);
                }
                printf("%s+%s %-8s %-4s dir=(% .3f,% .3f,% .3f) "
                       "px=%3u %3u %3u %3u face=%s s=%.4f t=%.4f\n",
                       p->vp, p->fp, dirs[i].id, dirs[i].perm,
                       (double)dirs[i].x, (double)dirs[i].y, (double)dirs[i].z,
                       px[0], px[1], px[2], px[3],
                       first >= 0 ? face_name[first] : "?",
                       (double)s0, (double)t0);
            }
        }
    }

    check("sampling loop");
    fclose(csv);
    printf("cases=%d stable=%d unstable=%d gl_errors=%d\n",
           ncase, nstable, nunstable, nerr);

    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(dpy, ctx);
    eglDestroySurface(dpy, surf);
    eglTerminate(dpy);

    printf("result = %s\n", (nerr == 0 && nunstable == 0) ? "PASS" : "FAIL");
    return (nerr == 0 && nunstable == 0) ? 0 : 1;
}
