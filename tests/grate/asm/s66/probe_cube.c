/*
 * probe_cube.c - standalone GLES2 cube-map face-selection / S,T orientation probe.
 *
 * Target: NVIDIA blob GLES 2.0 runtime on Tegra 2 (Toshiba AC100).
 * Uses no libgrate code and no assembler; ordinary GLES calls only.
 *
 * The fragment shader passes a uniform vec3 straight to textureCube().
 * It is not normalised and no coordinate transform is applied, so whatever
 * face and S,T the hardware picks is what this program reports.
 *
 * Modes (argv[1]):
 *   centers   six dominant-axis directions, solid per-face colours
 *   orient    patterned faces, per-face sweep of the two non-dominant components
 *   ties      exact and near dominant-axis ties, solid per-face colours
 *   scale     representative vectors at 1x, 0.25x, 4x and -1x, patterned faces
 *
 * argv[2] is the CSV output path.  The human-readable log goes to stdout.
 *
 * Face texture convention (pattern mode): face data row 0 is the first row
 * handed to glTexImage2D, i.e. GL texture row t=0.  For the default
 * GL_TEXTURE_2D/CUBE_MAP orientation that row is the bottom of the image.
 *   R = face id (constant per face)
 *   G = column ramp, i.e. position along the uploaded S axis
 *   B = row ramp, i.e. position along the uploaded T axis
 * G and B are generated independently, nearest filtering, clamp to edge.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>

#define FACE_N       64
#define NFACE        6
#define MAX_CASES    512
#define MAX_REPS     5
#define SURF_N       64

static const char *face_name[NFACE] = { "+X", "-X", "+Y", "-Y", "+Z", "-Z" };

/* Solid-mode face colours: no channel pattern shared by two faces. */
static const unsigned char solid[NFACE][4] = {
    { 255,   0,   0, 255 },   /* +X red     */
    {   0, 255,   0, 255 },   /* -X green   */
    {   0,   0, 255, 255 },   /* +Y blue    */
    { 255, 255,   0, 255 },   /* -Y yellow  */
    { 255,   0, 255, 255 },   /* +Z magenta */
    {   0, 255, 255, 255 },   /* -Z cyan    */
};

/* Pattern-mode R value identifying the face. */
static const unsigned char face_r[NFACE] = { 25, 50, 75, 100, 125, 150 };

static const char *vs_src =
    "attribute vec4 a_pos;\n"
    "void main(){ gl_Position = a_pos; }\n";

static const char *fs_src =
    "precision mediump float;\n"
    "uniform vec3 u_dir;\n"
    "uniform samplerCube u_tex;\n"
    "void main(){ gl_FragColor = textureCube(u_tex, u_dir); }\n";

typedef struct {
    char  name[48];
    float x, y, z;
} Case;

static Case  cases[MAX_CASES];
static int   ncase;

static GLuint prog, tex, vbo;
static GLint  u_dir;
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

static GLuint compile(GLenum type, const char *src, const char *name)
{
    GLuint s = glCreateShader(type);
    GLint ok = 0;
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    printf("%s compile = %s\n", name, ok ? "OK" : "FAILED");
    if (!ok) {
        char log[4096];
        GLsizei n = 0;
        glGetShaderInfoLog(s, sizeof log, &n, log);
        printf("  log: %.*s\n", (int)n, log);
        exit(2);
    }
    return s;
}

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

/* ------------------------------------------------------- face image data */

static void build_solid(void)
{
    int f, i;
    for (f = 0; f < NFACE; f++)
        for (i = 0; i < FACE_N * FACE_N; i++)
            memcpy(facebuf + ((f * FACE_N * FACE_N) + i) * 4, solid[f], 4);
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

static void upload_faces(int pattern)
{
    int f;
    if (pattern)
        build_pattern();
    else
        build_solid();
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

static void draw_dir(float x, float y, float z, unsigned char px[4])
{
    glClear(GL_COLOR_BUFFER_BIT);
    glUniform3f(u_dir, x, y, z);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glFinish();
    glReadPixels(SURF_N / 2, SURF_N / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
}

static int classify(const unsigned char px[4], int pattern)
{
    int best = -1, bestd = 1 << 30, f;
    if (pattern) {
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
    for (f = 0; f < NFACE; f++) {
        int d = 0, k;
        for (k = 0; k < 3; k++) {
            int e = (int)px[k] - (int)solid[f][k];
            d += e * e;
        }
        if (d < bestd) {
            bestd = d;
            best = f;
        }
    }
    return bestd <= 16 ? best : -1;
}

/* ----------------------------------------------------------- case lists */

static void add(const char *fmt, float x, float y, float z)
{
    if (ncase >= MAX_CASES) {
        fprintf(stderr, "case table overflow\n");
        exit(4);
    }
    snprintf(cases[ncase].name, sizeof cases[ncase].name, "%s", fmt);
    cases[ncase].x = x;
    cases[ncase].y = y;
    cases[ncase].z = z;
    ncase++;
}

static const char *face_tag(int f)
{
    return f >= 0 && f < NFACE ? face_name[f] : "?";
}

static void gen_centers(void)
{
    int f;
    for (f = 0; f < NFACE; f++) {
        float v[3] = { 0.0f, 0.0f, 0.0f };
        v[f / 2] = (f % 2) ? -1.0f : 1.0f;
        add(face_tag(f), v[0], v[1], v[2]);
    }
}

static void gen_orient(void)
{
    static const float vals[5] = { -0.75f, -0.4f, 0.0f, 0.4f, 0.75f };
    int f, iu, iv;
    for (f = 0; f < NFACE; f++) {
        int d = f / 2;
        float sign = (f % 2) ? -1.0f : 1.0f;
        int a = (d + 1) % 3;
        int b = (d + 2) % 3;
        for (iu = 0; iu < 5; iu++) {
            for (iv = 0; iv < 5; iv++) {
                float v[3] = { 0.0f, 0.0f, 0.0f };
                char nm[48];
                v[d] = sign;
                v[a] = vals[iu];
                v[b] = vals[iv];
                snprintf(nm, sizeof nm, "%s a=%.2f b=%.2f",
                         face_tag(f), (double)vals[iu], (double)vals[iv]);
                add(nm, v[0], v[1], v[2]);
            }
        }
    }
}

static void gen_ties(void)
{
    int k, sa, sb, which;
    char nm[48];
    /* Two-axis exact ties: two components +-1, the third 0.2.  All
     * arrangements of the small component and all sign combinations. */
    for (k = 0; k < 3; k++) {
        int a = (k + 1) % 3;
        int b = (k + 2) % 3;
        for (sa = -1; sa <= 1; sa += 2) {
            for (sb = -1; sb <= 1; sb += 2) {
                float v[3];
                v[k] = 0.2f;
                v[a] = (float)sa;
                v[b] = (float)sb;
                snprintf(nm, sizeof nm, "tie2 small=%d sgn=%+d%+d", k, sa, sb);
                add(nm, v[0], v[1], v[2]);
            }
        }
    }
    /* Three-way exact ties: all eight sign combinations of (1,1,1). */
    for (sa = 0; sa < 8; sa++) {
        float v[3];
        v[0] = (sa & 1) ? -1.0f : 1.0f;
        v[1] = (sa & 2) ? -1.0f : 1.0f;
        v[2] = (sa & 4) ? -1.0f : 1.0f;
        snprintf(nm, sizeof nm, "tie3 %+g%+g%+g", (double)v[0], (double)v[1],
                 (double)v[2]);
        add(nm, v[0], v[1], v[2]);
    }
    /* Near ties: the 0.2 component fixed, the tied pair differs by 0.001. */
    for (k = 0; k < 3; k++) {
        int a = (k + 1) % 3;
        int b = (k + 2) % 3;
        for (which = 0; which < 2; which++) {
            for (sa = -1; sa <= 1; sa += 2) {
                for (sb = -1; sb <= 1; sb += 2) {
                    float v[3];
                    v[k] = 0.2f;
                    v[a] = (float)sa * (which ? 1.0f : 1.001f);
                    v[b] = (float)sb * (which ? 1.001f : 1.0f);
                    snprintf(nm, sizeof nm, "near small=%d hi=%d sgn=%+d%+d",
                             k, which ? b : a, sa, sb);
                    add(nm, v[0], v[1], v[2]);
                }
            }
        }
    }
    /* Three-way near tie: one component 0.001 larger. */
    for (k = 0; k < 3; k++) {
        float v[3] = { 1.0f, 1.0f, 1.0f };
        v[k] = 1.001f;
        snprintf(nm, sizeof nm, "near3 hi=%d", k);
        add(nm, v[0], v[1], v[2]);
    }
    /* Degenerate direction. */
    add("zero", 0.0f, 0.0f, 0.0f);
}

static void gen_scale(void)
{
    static const float vecs[NFACE][3] = {
        {  1.0f,  0.40f, -0.75f },
        { -1.0f,  0.40f,  0.75f },
        {  0.40f, 1.0f,   0.75f },
        {  0.40f, -1.0f,  0.40f },
        { -0.40f, 0.75f,  1.0f },
        {  0.40f, 0.75f, -1.0f },
    };
    static const float scale[4] = { 1.0f, 0.25f, 4.0f, -1.0f };
    int f, s;
    char nm[48];
    for (f = 0; f < NFACE; f++) {
        for (s = 0; s < 4; s++) {
            snprintf(nm, sizeof nm, "%s scale=%g", face_tag(f), (double)scale[s]);
            add(nm, vecs[f][0] * scale[s], vecs[f][1] * scale[s],
                vecs[f][2] * scale[s]);
        }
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
        -1.0f, -1.0f, 0.0f, 1.0f,
         1.0f, -1.0f, 0.0f, 1.0f,
        -1.0f,  1.0f, 0.0f, 1.0f,
         1.0f,  1.0f, 0.0f, 1.0f,
    };
    const char *mode;
    int pattern, reps, i, r, nstable = 0, nunstable = 0;
    GLuint vs, fs;
    GLint linked = 0, loc;
    FILE *csv;
    unsigned char px[4];

    setvbuf(stdout, NULL, _IONBF, 0);

    if (argc < 3) {
        fprintf(stderr, "usage: %s <centers|orient|ties|scale> <csv-out>\n",
                argv[0]);
        return 64;
    }
    mode = argv[1];
    if (strcmp(mode, "centers") == 0) {
        pattern = 0; reps = MAX_REPS; gen_centers();
    } else if (strcmp(mode, "orient") == 0) {
        pattern = 1; reps = 2; gen_orient();
    } else if (strcmp(mode, "ties") == 0) {
        pattern = 0; reps = 2; gen_ties();
    } else if (strcmp(mode, "scale") == 0) {
        pattern = 1; reps = 3; gen_scale();
    } else {
        fprintf(stderr, "unknown mode '%s'\n", mode);
        return 64;
    }

    csv = fopen(argv[2], "w");
    if (!csv) {
        fprintf(stderr, "cannot open '%s'\n", argv[2]);
        return 64;
    }

    printf("# probe_cube mode=%s pattern=%d reps=%d cases=%d\n",
           mode, pattern, reps, ncase);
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

    vs = compile(GL_VERTEX_SHADER, vs_src, "vertex");
    fs = compile(GL_FRAGMENT_SHADER, fs_src, "fragment");
    prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glGetProgramiv(prog, GL_LINK_STATUS, &linked);
    printf("samplerCube program link = %s\n", linked ? "OK" : "FAILED");
    if (!linked) {
        char log[4096];
        GLsizei n = 0;
        glGetProgramInfoLog(prog, sizeof log, &n, log);
        printf("  log: %.*s\n", (int)n, log);
        return 2;
    }
    glUseProgram(prog);
    u_dir = glGetUniformLocation(prog, "u_dir");
    glUniform1i(glGetUniformLocation(prog, "u_tex"), 0);
    check("program setup");

    glGenTextures(1, &tex);
    glActiveTexture(GL_TEXTURE0);
    upload_faces(pattern);

    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
    loc = glGetAttribLocation(prog, "a_pos");
    glEnableVertexAttribArray((GLuint)loc);
    glVertexAttribPointer((GLuint)loc, 4, GL_FLOAT, GL_FALSE, 0, 0);
    glViewport(0, 0, SURF_N, SURF_N);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    check("vertex setup");

    /* Completeness check: the +Z face must be reachable through the normal
     * sampling path before any measurement is trusted. */
    draw_dir(0.0f, 0.0f, 1.0f, px);
    {
        int f = classify(px, pattern);
        printf("completeness probe dir=(0,0,1) px=%u %u %u %u face=%s\n",
               px[0], px[1], px[2], px[3], face_tag(f));
        if (f != 4) {
            printf("FATAL: cube texture not complete or +Z unreachable\n");
            return 3;
        }
    }
    check("completeness probe");

    fprintf(csv, "mode,case,rep,dx,dy,dz,r,g,b,a,face,s_tex,t_tex\n");

    for (i = 0; i < ncase; i++) {
        int first_face = -1, stable = 1, seen = -1;
        float s0 = -1.0f, t0 = -1.0f;
        for (r = 0; r < reps; r++) {
            int f;
            float s = -1.0f, t = -1.0f;
            draw_dir(cases[i].x, cases[i].y, cases[i].z, px);
            f = classify(px, pattern);
            if (pattern && f >= 0) {
                s = texel_centre(decode_index(px[1]));
                t = texel_centre(decode_index(px[2]));
            }
            if (r == 0) {
                first_face = f;
                s0 = s;
                t0 = t;
                seen = f;
            } else if (f != seen ||
                       (pattern && (s0 != s || t0 != t))) {
                stable = 0;
            }
            fprintf(csv, "%s,%s,%d,%.6f,%.6f,%.6f,%u,%u,%u,%u,%s,%.6f,%.6f\n",
                    mode, cases[i].name, r,
                    (double)cases[i].x, (double)cases[i].y,
                    (double)cases[i].z,
                    px[0], px[1], px[2], px[3],
                    first_face >= 0 ? face_name[first_face] : "?",
                    (double)s, (double)t);
            if (r == 0) {
                if (pattern)
                    printf("%-40s dir=(% .3f,% .3f,% .3f) px=%3u %3u %3u %3u"
                           " face=%-2s s=%.4f t=%.4f\n",
                           cases[i].name, (double)cases[i].x,
                           (double)cases[i].y, (double)cases[i].z,
                           px[0], px[1], px[2], px[3],
                           face_tag(f), (double)s, (double)t);
                else
                    printf("%-40s dir=(% .3f,% .3f,% .3f) px=%3u %3u %3u %3u"
                           " face=%s\n",
                           cases[i].name, (double)cases[i].x,
                           (double)cases[i].y, (double)cases[i].z,
                           px[0], px[1], px[2], px[3], face_tag(f));
            }
        }
        if (stable)
            nstable++;
        else {
            nunstable++;
            printf("  UNSTABLE across reps: %s\n", cases[i].name);
        }
    }

    check("sampling loop");
    printf("cases=%d stable=%d unstable=%d gl_errors=%d\n",
           ncase, nstable, nunstable, nerr);
    fclose(csv);

    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(dpy, ctx);
    eglDestroySurface(dpy, surf);
    eglTerminate(dpy);

    printf("result = %s\n",
           (nerr == 0 && nunstable == 0) ? "PASS" : "FAIL");
    return (nerr == 0 && nunstable == 0) ? 0 : 1;
}
