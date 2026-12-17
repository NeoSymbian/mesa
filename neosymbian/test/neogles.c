/* SPDX-License-Identifier: Apache-2.0 */
/* NEOGLES.EXE's cases (docs hardware/gpu-mesa.md, GL2): a GLES 3 functional subset on freedreno, the parts the
 * browser's WebRender uses (state, buffers, its texture formats, framebuffers and blits, instancing, uniform buffers,
 * vertex texture fetch, transform feedback, sync), then the compile and link cost of WebRender's own shaders
 * (wr_shaders.h). Our own focused cases, not dEQP: each prints "NEOGLES <case>: ok" or "NEOGLES <case>: FAIL <why>",
 * the last line "NEOGLES: N cases, N ok, N failed". Returns the number of failed cases.
 *
 * Arguments (neogl_main.cpp passes the command line): "nocache" turns Mesa's shader cache off (the compile cost
 * alone), "clean" empties the cache first (a cold run), "wronly" runs only the WebRender shaders. */
#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include "wr_shaders.h"

void neogl_log(const char *line);
const char *neosymbian_cache_home(void);

static char why[160];

static void say(const char *fmt, ...)
{
   char line[200]; /* the debug monitor faults on lines over 256 bytes */
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(line, sizeof(line), fmt, ap);
   va_end(ap);
   neogl_log(line);
}

/* a case fails with the reason in why */
#define REQUIRE(cond, ...)                                                                                             \
   do {                                                                                                                \
      if (!(cond)) {                                                                                                   \
         snprintf(why, sizeof(why), __VA_ARGS__);                                                                      \
         return 0;                                                                                                     \
      }                                                                                                                \
   } while (0)

static double now_ms(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static int has_ext(const char *name)
{
   GLint n = 0;
   glGetIntegerv(GL_NUM_EXTENSIONS, &n);
   for (GLint i = 0; i < n; i++)
      if (!strcmp((const char *)glGetStringi(GL_EXTENSIONS, i), name))
         return 1;
   return 0;
}

/* ---- helpers ---- */

static GLuint compile(GLenum type, const char *src)
{
   GLuint s = glCreateShader(type);
   glShaderSource(s, 1, &src, NULL);
   glCompileShader(s);
   GLint ok = 0;
   glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
   if (!ok) {
      char log[120] = "";
      glGetShaderInfoLog(s, sizeof(log), NULL, log);
      snprintf(why, sizeof(why), "%s shader: %s", type == GL_VERTEX_SHADER ? "vertex" : "fragment", log);
      glDeleteShader(s);
      return 0;
   }
   return s;
}

/* a program from two sources, attribute 0 = "pos"; 0 with the reason in why */
static GLuint program(const char *vs, const char *fs)
{
   GLuint v = compile(GL_VERTEX_SHADER, vs), f = v ? compile(GL_FRAGMENT_SHADER, fs) : 0;
   if (!v || !f) {
      glDeleteShader(v);
      return 0;
   }
   GLuint p = glCreateProgram();
   glAttachShader(p, v);
   glAttachShader(p, f);
   glBindAttribLocation(p, 0, "pos");
   glLinkProgram(p);
   glDeleteShader(v);
   glDeleteShader(f);
   GLint ok = 0;
   glGetProgramiv(p, GL_LINK_STATUS, &ok);
   if (!ok) {
      char log[120] = "";
      glGetProgramInfoLog(p, sizeof(log), NULL, log);
      snprintf(why, sizeof(why), "link: %s", log);
      glDeleteProgram(p);
      return 0;
   }
   return p;
}

#define VS_QUAD "#version 300 es\nin vec2 pos;\nvoid main() { gl_Position = vec4(pos, 0.0, 1.0); }\n"

static GLuint quad_vbo;

/* a quad over the whole viewport through attribute 0 */
static void draw_quad(void)
{
   static const GLfloat kQuad[] = {-1, -1, 1, -1, -1, 1, 1, 1};
   if (!quad_vbo) {
      glGenBuffers(1, &quad_vbo);
      glBindBuffer(GL_ARRAY_BUFFER, quad_vbo);
      glBufferData(GL_ARRAY_BUFFER, sizeof(kQuad), kQuad, GL_STATIC_DRAW);
   }
   glBindBuffer(GL_ARRAY_BUFFER, quad_vbo);
   glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
   glEnableVertexAttribArray(0);
   glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
   glDisableVertexAttribArray(0);
}

struct target {
   GLuint fb, tex;
   int w, h;
};

/* an RGBA8 texture as the colour attachment of a framebuffer, bound, viewport set */
static int target_new(struct target *t, int w, int h)
{
   t->w = w, t->h = h;
   glGenTextures(1, &t->tex);
   glBindTexture(GL_TEXTURE_2D, t->tex);
   glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
   glGenFramebuffers(1, &t->fb);
   glBindFramebuffer(GL_FRAMEBUFFER, t->fb);
   glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->tex, 0);
   glViewport(0, 0, w, h);
   return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

static void target_free(struct target *t)
{
   glBindFramebuffer(GL_FRAMEBUFFER, 0);
   glDeleteFramebuffers(1, &t->fb);
   glDeleteTextures(1, &t->tex);
}

/* the RGBA8 pixel at (x, y) of the bound read framebuffer, as 0xAABBGGRR */
static unsigned pixel(int x, int y)
{
   unsigned p = 0x5a5a5a5a;
   glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &p);
   return p;
}

static int near(unsigned got, unsigned want, int tol)
{
   for (int i = 0; i < 32; i += 8) {
      int a = (got >> i) & 0xff, b = (want >> i) & 0xff;
      if (a - b > tol || b - a > tol)
         return 0;
   }
   return 1;
}

#define RGBA(r, g, b, a) ((unsigned)(r) | (unsigned)(g) << 8 | (unsigned)(b) << 16 | (unsigned)(a) << 24)

#define RED 0xff0000ffu
#define GREEN 0xff00ff00u
#define BLUE 0xffff0000u
#define WHITE 0xffffffffu
#define BLACK 0xff000000u

static void clear(float r, float g, float b, float a)
{
   glClearColor(r, g, b, a);
   glClear(GL_COLOR_BUFFER_BIT);
}

/* ---- cases ---- */

static int case_info(void)
{
   const char *version = (const char *)glGetString(GL_VERSION);
   const char *glsl = (const char *)glGetString(GL_SHADING_LANGUAGE_VERSION);
   const char *renderer = (const char *)glGetString(GL_RENDERER);
   GLint n = 0;
   glGetIntegerv(GL_NUM_EXTENSIONS, &n);
   say("NEOGLES info: %s | %s | %s | %d extensions", renderer, version, glsl, n);
   say("NEOGLES info: BGRA8888 %d, color_buffer_float %d, color_buffer_half_float %d, parallel_shader_compile %d",
       has_ext("GL_EXT_texture_format_BGRA8888"), has_ext("GL_EXT_color_buffer_float"),
       has_ext("GL_EXT_color_buffer_half_float"), has_ext("GL_KHR_parallel_shader_compile"));
   REQUIRE(version && !strncmp(version, "OpenGL ES 3.", 12), "GL_VERSION %s", version ? version : "(null)");
   REQUIRE(glsl && strstr(glsl, "3."), "GLSL %s", glsl ? glsl : "(null)");
   REQUIRE(renderer && strstr(renderer, "615"), "GL_RENDERER %s", renderer ? renderer : "(null)");
   return 1;
}

/* NEOGL's triangle (GL1): (-1,-1) (1,-1) (-1,1) over a 64x64 RGBA8 renderbuffer covers the pixels whose centres
 * have x + y < 63 and maybe the 64 on the diagonal, which the fill rule decides; every other pixel stays blue */
static int case_triangle(void)
{
   enum { N = 64 };
   static const char kFs[] = "#version 300 es\nprecision mediump float;\nout vec4 color;\n"
                             "void main() { color = vec4(1.0, 0.0, 0.0, 1.0); }\n";
   GLuint prog = program(VS_QUAD, kFs);
   if (!prog)
      return 0;
   GLuint rb, fb, vb;
   glGenRenderbuffers(1, &rb);
   glBindRenderbuffer(GL_RENDERBUFFER, rb);
   glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, N, N);
   glGenFramebuffers(1, &fb);
   glBindFramebuffer(GL_FRAMEBUFFER, fb);
   glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
   GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
   static const GLfloat kTri[] = {-1, -1, 1, -1, -1, 1};
   glGenBuffers(1, &vb);
   glBindBuffer(GL_ARRAY_BUFFER, vb);
   glBufferData(GL_ARRAY_BUFFER, sizeof(kTri), kTri, GL_STATIC_DRAW);
   glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
   glEnableVertexAttribArray(0);
   glViewport(0, 0, N, N);
   clear(0, 0, 1, 1);
   glUseProgram(prog);
   glDrawArrays(GL_TRIANGLES, 0, 3);
   glDisableVertexAttribArray(0);
   static unsigned px[N * N];
   memset(px, 0x5a, sizeof(px));
   glReadPixels(0, 0, N, N, GL_RGBA, GL_UNSIGNED_BYTE, px);
   int red = 0, wrong = 0, first = -1;
   for (int y = 0; y < N; y++)
      for (int x = 0; x < N; x++) {
         unsigned p = px[y * N + x];
         if ((x + y < N - 1 && p != RED) || (x + y > N - 1 && p != BLUE) || (p != RED && p != BLUE)) {
            if (first < 0)
               first = y * N + x;
            wrong++;
         }
         red += p == RED;
      }
   glUseProgram(0);
   glDeleteProgram(prog);
   glDeleteBuffers(1, &vb);
   glBindFramebuffer(GL_FRAMEBUFFER, 0);
   glDeleteFramebuffers(1, &fb);
   glDeleteRenderbuffers(1, &rb);
   REQUIRE(status == GL_FRAMEBUFFER_COMPLETE, "framebuffer 0x%x", status);
   REQUIRE(wrong == 0 && red >= 2016 && red <= 2016 + N, "%d red, %d wrong, first (%d,%d) = %08x", red, wrong,
           first < 0 ? 0 : first % N, first < 0 ? 0 : first / N, first < 0 ? 0 : px[first]);
   return 1;
}

static int case_limits(void)
{
   static const struct { GLenum e; GLint min; const char *name; } kLimits[] = {
      {GL_MAX_TEXTURE_SIZE, 4096, "MAX_TEXTURE_SIZE"},
      {GL_MAX_RENDERBUFFER_SIZE, 4096, "MAX_RENDERBUFFER_SIZE"},
      {GL_MAX_VERTEX_ATTRIBS, 16, "MAX_VERTEX_ATTRIBS"},
      {GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS, 16, "MAX_VERTEX_TEXTURE_IMAGE_UNITS"},
      {GL_MAX_TEXTURE_IMAGE_UNITS, 16, "MAX_TEXTURE_IMAGE_UNITS"},
      {GL_MAX_UNIFORM_BUFFER_BINDINGS, 24, "MAX_UNIFORM_BUFFER_BINDINGS"},
      {GL_MAX_UNIFORM_BLOCK_SIZE, 16384, "MAX_UNIFORM_BLOCK_SIZE"},
      {GL_MAX_VERTEX_UNIFORM_VECTORS, 256, "MAX_VERTEX_UNIFORM_VECTORS"},
      {GL_MAX_COLOR_ATTACHMENTS, 4, "MAX_COLOR_ATTACHMENTS"},
      {GL_MAX_DRAW_BUFFERS, 4, "MAX_DRAW_BUFFERS"},
      {GL_MAX_SAMPLES, 4, "MAX_SAMPLES"},
      {GL_MAX_ARRAY_TEXTURE_LAYERS, 256, "MAX_ARRAY_TEXTURE_LAYERS"},
      {GL_MAX_TRANSFORM_FEEDBACK_SEPARATE_ATTRIBS, 4, "MAX_TRANSFORM_FEEDBACK_SEPARATE_ATTRIBS"},
   };
   for (unsigned i = 0; i < sizeof(kLimits) / sizeof(kLimits[0]); i++) {
      GLint v = -1;
      glGetIntegerv(kLimits[i].e, &v);
      REQUIRE(v >= kLimits[i].min, "%s = %d, want >= %d", kLimits[i].name, v, kLimits[i].min);
   }
   GLint align = 0;
   glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &align);
   REQUIRE(align > 0 && align <= 256 && !(align & (align - 1)), "UNIFORM_BUFFER_OFFSET_ALIGNMENT %d", align);
   return 1;
}

static int case_state(void)
{
   GLint v = 0;
   REQUIRE(!glIsEnabled(GL_BLEND) && !glIsEnabled(GL_DEPTH_TEST) && !glIsEnabled(GL_SCISSOR_TEST) &&
              glIsEnabled(GL_DITHER),
           "enable defaults");
   glGetIntegerv(GL_DEPTH_FUNC, &v);
   REQUIRE(v == GL_LESS, "DEPTH_FUNC 0x%x", v);
   glGetIntegerv(GL_FRONT_FACE, &v);
   REQUIRE(v == GL_CCW, "FRONT_FACE 0x%x", v);
   glGetIntegerv(GL_UNPACK_ALIGNMENT, &v);
   REQUIRE(v == 4, "UNPACK_ALIGNMENT %d", v);
   glEnable(GL_BLEND);
   glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE);
   REQUIRE(glIsEnabled(GL_BLEND), "BLEND not enabled");
   glGetIntegerv(GL_BLEND_DST_RGB, &v);
   REQUIRE(v == GL_ONE_MINUS_SRC_ALPHA, "BLEND_DST_RGB 0x%x", v);
   glDisable(GL_BLEND);
   glBlendFunc(GL_ONE, GL_ZERO);
   glEnable(0x1234);
   REQUIRE(glGetError() == GL_INVALID_ENUM, "glEnable(0x1234) not INVALID_ENUM");
   glBindBuffer(GL_ARRAY_BUFFER, 0xdead);
   GLenum e = glGetError(); /* ES 3: names need not come from glGen*, so this binds */
   REQUIRE(e == GL_NO_ERROR, "glBindBuffer(new name) 0x%x", e);
   glBindBuffer(GL_ARRAY_BUFFER, 0);
   GLuint dead = 0xdead;
   glDeleteBuffers(1, &dead);
   return 1;
}

static int case_buffers(void)
{
   unsigned char data[1024], back[1024];
   for (int i = 0; i < 1024; i++)
      data[i] = (unsigned char)(i * 7);
   GLuint b[2];
   glGenBuffers(2, b);
   glBindBuffer(GL_COPY_READ_BUFFER, b[0]);
   glBufferData(GL_COPY_READ_BUFFER, sizeof(data), data, GL_DYNAMIC_DRAW);
   memset(back, 0xee, 100);
   glBufferSubData(GL_COPY_READ_BUFFER, 100, 100, back);
   memset(data + 100, 0xee, 100);
   GLint size = 0;
   glGetBufferParameteriv(GL_COPY_READ_BUFFER, GL_BUFFER_SIZE, &size);
   REQUIRE(size == 1024, "BUFFER_SIZE %d", size);
   const unsigned char *m = glMapBufferRange(GL_COPY_READ_BUFFER, 0, 1024, GL_MAP_READ_BIT);
   REQUIRE(m, "map for reading");
   int same = !memcmp(m, data, 1024);
   glUnmapBuffer(GL_COPY_READ_BUFFER);
   REQUIRE(same, "data and sub-data read back wrong");
   unsigned char *w = glMapBufferRange(GL_COPY_READ_BUFFER, 512, 256, GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_RANGE_BIT);
   REQUIRE(w, "map for writing");
   memset(w, 0x42, 256);
   memset(data + 512, 0x42, 256);
   REQUIRE(glUnmapBuffer(GL_COPY_READ_BUFFER), "unmap");
   glBindBuffer(GL_COPY_WRITE_BUFFER, b[1]);
   glBufferData(GL_COPY_WRITE_BUFFER, 1024, NULL, GL_STREAM_COPY);
   glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, 1024);
   m = glMapBufferRange(GL_COPY_WRITE_BUFFER, 0, 1024, GL_MAP_READ_BIT);
   REQUIRE(m, "map the copy");
   same = !memcmp(m, data, 1024);
   glUnmapBuffer(GL_COPY_WRITE_BUFFER);
   glDeleteBuffers(2, b);
   REQUIRE(same, "mapped write or buffer copy wrong");
   return 1;
}

/* A 2x2 texture of the format, drawn texel for texel into an RGBA8 target and read back; then, when the format is
 * colour-renderable, cleared as a framebuffer attachment and read back. */
static int sample_format(GLenum internal, GLenum format, GLenum type, const void *texels, const unsigned want[4],
                         int renderable)
{
   static const char kFs[] = "#version 300 es\nprecision highp float;\nuniform sampler2D tex;\nout vec4 color;\n"
                             "void main() { color = texelFetch(tex, ivec2(gl_FragCoord.xy), 0); }\n";
   GLuint prog = program(VS_QUAD, kFs);
   if (!prog)
      return 0;
   GLuint tex;
   glGenTextures(1, &tex);
   glActiveTexture(GL_TEXTURE0);
   glBindTexture(GL_TEXTURE_2D, tex);
   glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
   glTexImage2D(GL_TEXTURE_2D, 0, internal, 2, 2, 0, format, type, texels);
   glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   GLenum e = glGetError();
   struct target t;
   REQUIRE(e == GL_NO_ERROR, "glTexImage2D 0x%x", e);
   REQUIRE(target_new(&t, 2, 2), "RGBA8 target incomplete");
   glBindTexture(GL_TEXTURE_2D, tex); /* target_new bound the target's texture to unit 0 */
   glUseProgram(prog);
   glUniform1i(glGetUniformLocation(prog, "tex"), 0);
   draw_quad();
   int bad = -1;
   unsigned got = 0;
   for (int i = 0; i < 4 && bad < 0; i++)
      if (!near(got = pixel(i & 1, i >> 1), want[i], 2))
         bad = i;
   glUseProgram(0);
   glDeleteProgram(prog);
   target_free(&t);
   REQUIRE(bad < 0, "texel %d sampled %08x, want %08x", bad, got, want[bad]);
   if (renderable) {
      GLuint fb;
      glGenFramebuffers(1, &fb);
      glBindFramebuffer(GL_FRAMEBUFFER, fb);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
      GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
      float px[4] = {-1, -1, -1, -1};
      if (status == GL_FRAMEBUFFER_COMPLETE) {
         glViewport(0, 0, 2, 2);
         clear(0.25f, 0.5f, 0.75f, 1.0f);
         if (type == GL_HALF_FLOAT)
            glReadPixels(1, 1, 1, 1, GL_RGBA, GL_FLOAT, px);
      }
      unsigned rb = type == GL_HALF_FLOAT ? 0 : pixel(1, 1);
      glBindFramebuffer(GL_FRAMEBUFFER, 0);
      glDeleteFramebuffers(1, &fb);
      glDeleteTextures(1, &tex);
      REQUIRE(status == GL_FRAMEBUFFER_COMPLETE, "as a framebuffer: status 0x%x", status);
      if (type == GL_HALF_FLOAT)
         REQUIRE(px[0] == 0.25f && px[1] == 0.5f && px[2] == 0.75f && px[3] == 1.0f, "cleared to %g %g %g %g",
                 px[0], px[1], px[2], px[3]);
      else
         REQUIRE(near(rb, RGBA(64, internal == GL_R8 ? 0 : 128, internal == GL_RGBA8 ? 191 : 0, 255), 1),
                 "cleared to %08x", rb);
   } else {
      glDeleteTextures(1, &tex);
   }
   return 1;
}

static const unsigned kWant4[4] = {RED, GREEN, BLUE, 0x80ffffffu};

static int case_tex_rgba8(void)
{
   static const unsigned char k[] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 128};
   return sample_format(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, k, kWant4, 1);
}

static int case_tex_bgra8(void)
{
   REQUIRE(has_ext("GL_EXT_texture_format_BGRA8888"), "no GL_EXT_texture_format_BGRA8888");
   static const unsigned char k[] = {0, 0, 255, 255, 0, 255, 0, 255, 255, 0, 0, 255, 255, 255, 255, 128};
   return sample_format(GL_BGRA_EXT, GL_BGRA_EXT, GL_UNSIGNED_BYTE, k, kWant4, 0);
}

static int case_tex_r8(void)
{
   static const unsigned char k[] = {0, 64, 128, 255};
   static const unsigned want[4] = {BLACK, RGBA(64, 0, 0, 255), RGBA(128, 0, 0, 255), RED};
   return sample_format(GL_R8, GL_RED, GL_UNSIGNED_BYTE, k, want, 1);
}

static int case_tex_rg8(void)
{
   static const unsigned char k[] = {255, 0, 0, 255, 128, 64, 255, 255};
   static const unsigned want[4] = {RED, GREEN, RGBA(128, 64, 0, 255), RGBA(255, 255, 0, 255)};
   return sample_format(GL_RG8, GL_RG, GL_UNSIGNED_BYTE, k, want, 1);
}

static int case_tex_rgba16f(void)
{
   /* halves: 0 = 0x0000, 0.25 = 0x3400, 0.5 = 0x3800, 1 = 0x3c00 */
   static const unsigned short k[] = {0x3c00, 0, 0, 0x3c00, 0, 0x3800, 0, 0x3c00, 0, 0, 0x3400, 0x3c00,
                                      0x3c00, 0x3c00, 0x3c00, 0x3800};
   static const unsigned want[4] = {RED, RGBA(0, 128, 0, 255), RGBA(0, 0, 64, 255),
                                    0x80ffffffu};
   int renderable = has_ext("GL_EXT_color_buffer_half_float") || has_ext("GL_EXT_color_buffer_float");
   return sample_format(GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, k, want, renderable);
}

/* WebRender's uploads: rows of a bigger image through a pixel unpack buffer (UNPACK_ROW_LENGTH), its readback
 * through a pixel pack buffer */
static int case_pbo(void)
{
   enum { W = 64, H = 32, STRIDE = 80 };
   static unsigned src[STRIDE * H];
   for (int y = 0; y < H; y++)
      for (int x = 0; x < STRIDE; x++)
         src[y * STRIDE + x] = RGBA(x * 3, y * 7, (x ^ y) & 0xff, 255);
   GLuint pb[2];
   glGenBuffers(2, pb);
   glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pb[0]);
   glBufferData(GL_PIXEL_UNPACK_BUFFER, sizeof(src), src, GL_STREAM_DRAW);
   struct target t;
   REQUIRE(target_new(&t, W, H), "target incomplete");
   glPixelStorei(GL_UNPACK_ROW_LENGTH, STRIDE);
   glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, (void *)(4 * 8)); /* from column 8 */
   glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
   glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
   glBindBuffer(GL_PIXEL_PACK_BUFFER, pb[1]);
   glBufferData(GL_PIXEL_PACK_BUFFER, W * H * 4, NULL, GL_STREAM_READ);
   glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
   const unsigned *m = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, W * H * 4, GL_MAP_READ_BIT);
   int bad = -1;
   if (m)
      for (int i = 0; i < W * H && bad < 0; i++)
         if (m[i] != src[(i / W) * STRIDE + 8 + i % W])
            bad = i;
   unsigned got = m && bad >= 0 ? m[bad] : 0;
   if (m)
      glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
   glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
   glDeleteBuffers(2, pb);
   target_free(&t);
   REQUIRE(m, "map the pack buffer");
   REQUIRE(bad < 0, "pixel (%d,%d) %08x, want %08x", bad % W, bad / W, got, src[(bad / W) * STRIDE + 8 + bad % W]);
   return 1;
}

static int case_mipmap(void)
{
   static const char kFs[] = "#version 300 es\nprecision highp float;\nuniform sampler2D tex;\nout vec4 color;\n"
                             "void main() { color = textureLod(tex, vec2(0.5), 2.0); }\n";
   unsigned texels[16];
   for (int i = 0; i < 16; i++)
      texels[i] = ((i ^ (i >> 2)) & 1) ? WHITE : BLACK; /* a checkerboard: its 1x1 level is mid grey */
   GLuint tex, prog = program(VS_QUAD, kFs);
   if (!prog)
      return 0;
   glGenTextures(1, &tex);
   glBindTexture(GL_TEXTURE_2D, tex);
   glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
   glGenerateMipmap(GL_TEXTURE_2D);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
   struct target t;
   REQUIRE(target_new(&t, 4, 4), "target incomplete");
   glBindTexture(GL_TEXTURE_2D, tex);
   glUseProgram(prog);
   draw_quad();
   unsigned p = pixel(2, 2);
   glUseProgram(0);
   glDeleteProgram(prog);
   glDeleteTextures(1, &tex);
   target_free(&t);
   REQUIRE(near(p, RGBA(128, 128, 128, 255), 3), "level 2 = %08x, want mid grey", p);
   return 1;
}

static int case_fbo_completeness(void)
{
   GLuint fb, tex[2], rb[2];
   glGenFramebuffers(1, &fb);
   glGenTextures(2, tex);
   glGenRenderbuffers(2, rb);
   glBindFramebuffer(GL_FRAMEBUFFER, fb);
   GLenum none = glCheckFramebufferStatus(GL_FRAMEBUFFER);
   glBindTexture(GL_TEXTURE_2D, tex[0]); /* a texture without an image */
   glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex[0], 0);
   GLenum empty = glCheckFramebufferStatus(GL_FRAMEBUFFER);
   glBindTexture(GL_TEXTURE_2D, tex[1]);
   glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 16, 16);
   glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex[1], 0);
   GLenum color = glCheckFramebufferStatus(GL_FRAMEBUFFER);
   glBindRenderbuffer(GL_RENDERBUFFER, rb[0]);
   glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, 16, 16);
   glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, rb[0]);
   GLenum depth = glCheckFramebufferStatus(GL_FRAMEBUFFER);
   glBindRenderbuffer(GL_RENDERBUFFER, rb[1]);
   glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_RGBA8, 16, 16);
   glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_RENDERBUFFER, rb[1]);
   GLenum mixed = glCheckFramebufferStatus(GL_FRAMEBUFFER);
   glBindFramebuffer(GL_FRAMEBUFFER, 0);
   glDeleteFramebuffers(1, &fb);
   glDeleteTextures(2, tex);
   glDeleteRenderbuffers(2, rb);
   REQUIRE(none == GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT, "no attachments: 0x%x", none);
   REQUIRE(empty == GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT, "empty texture: 0x%x", empty);
   REQUIRE(color == GL_FRAMEBUFFER_COMPLETE, "RGBA8: 0x%x", color);
   REQUIRE(depth == GL_FRAMEBUFFER_COMPLETE, "RGBA8 + D24S8: 0x%x", depth);
   REQUIRE(mixed == GL_FRAMEBUFFER_INCOMPLETE_MULTISAMPLE, "1 + 4 samples: 0x%x", mixed);
   return 1;
}

/* four quadrants by scissored clears: red bottom left, green bottom right, blue top left, white top right */
static void quadrants(int w, int h)
{
   glEnable(GL_SCISSOR_TEST);
   static const float kColors[4][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 1}};
   for (int i = 0; i < 4; i++) {
      glScissor((i & 1) * w / 2, (i >> 1) * h / 2, w / 2, h / 2);
      clear(kColors[i][0], kColors[i][1], kColors[i][2], 1);
   }
   glDisable(GL_SCISSOR_TEST);
}

static int case_blit(void)
{
   struct target src, dst;
   REQUIRE(target_new(&src, 64, 64) && target_new(&dst, 64, 64), "targets incomplete");
   glBindFramebuffer(GL_FRAMEBUFFER, src.fb);
   quadrants(64, 64);
   glBindFramebuffer(GL_READ_FRAMEBUFFER, src.fb);
   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dst.fb);
   glBlitFramebuffer(0, 0, 64, 64, 0, 0, 64, 64, GL_COLOR_BUFFER_BIT, GL_NEAREST);
   glBindFramebuffer(GL_READ_FRAMEBUFFER, dst.fb);
   unsigned same[4] = {pixel(8, 8), pixel(56, 8), pixel(8, 56), pixel(56, 56)};
   glBindFramebuffer(GL_READ_FRAMEBUFFER, src.fb);
   /* flipped in y, as WebRender's composite to the window does */
   glBlitFramebuffer(0, 0, 64, 64, 0, 64, 64, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
   glBindFramebuffer(GL_READ_FRAMEBUFFER, dst.fb);
   unsigned flip[2] = {pixel(8, 8), pixel(56, 56)};
   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dst.fb);
   clear(0, 0, 0, 1);
   glBindFramebuffer(GL_READ_FRAMEBUFFER, src.fb);
   /* scaled down by two, linear: the half-size image's quadrants keep their colours */
   glBlitFramebuffer(0, 0, 64, 64, 0, 0, 32, 32, GL_COLOR_BUFFER_BIT, GL_LINEAR);
   glBindFramebuffer(GL_READ_FRAMEBUFFER, dst.fb);
   unsigned half[3] = {pixel(4, 4), pixel(28, 28), pixel(48, 48)};
   target_free(&src);
   target_free(&dst);
   REQUIRE(same[0] == RED && same[1] == GREEN && same[2] == BLUE && same[3] == WHITE, "1:1 %08x %08x %08x %08x",
           same[0], same[1], same[2], same[3]);
   REQUIRE(flip[0] == BLUE && flip[1] == GREEN, "flipped %08x %08x", flip[0], flip[1]);
   REQUIRE(half[0] == RED && half[1] == WHITE && half[2] == BLACK, "halved %08x %08x %08x", half[0], half[1],
           half[2]);
   return 1;
}

static const char kFsRed[] = "#version 300 es\nprecision mediump float;\nout vec4 color;\n"
                             "void main() { color = vec4(1.0, 0.0, 0.0, 1.0); }\n";

static int case_msaa_resolve(void)
{
   enum { N = 32 };
   GLuint prog = program("#version 300 es\nin vec2 pos;\nvoid main() { gl_Position = vec4(pos.x, pos.x * 0.37 + "
                         "pos.y * 0.0, 0.0, 1.0) * vec4(1.0) + vec4(0.0, step(0.5, pos.y) * 2.0, 0.0, 0.0); }\n",
                         kFsRed);
   if (!prog)
      return 0;
   GLuint rb, fb;
   glGenRenderbuffers(1, &rb);
   glBindRenderbuffer(GL_RENDERBUFFER, rb);
   glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_RGBA8, N, N);
   glGenFramebuffers(1, &fb);
   glBindFramebuffer(GL_FRAMEBUFFER, fb);
   glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
   GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
   glViewport(0, 0, N, N);
   clear(0, 0, 1, 1);
   /* a triangle with a slanted edge: (-1,-1) (1,-1) (-1,1), its long edge hits pixels part-covered */
   static const GLfloat kTri[] = {-1, -1, 1, -1, -1, 1};
   GLuint vb;
   glGenBuffers(1, &vb);
   glBindBuffer(GL_ARRAY_BUFFER, vb);
   glBufferData(GL_ARRAY_BUFFER, sizeof(kTri), kTri, GL_STATIC_DRAW);
   glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
   glEnableVertexAttribArray(0);
   glDeleteProgram(prog);
   prog = program(VS_QUAD, kFsRed);
   glUseProgram(prog);
   glDrawArrays(GL_TRIANGLES, 0, 3);
   glDisableVertexAttribArray(0);
   struct target t;
   int ok = target_new(&t, N, N);
   glBindFramebuffer(GL_READ_FRAMEBUFFER, fb);
   glBlitFramebuffer(0, 0, N, N, 0, 0, N, N, GL_COLOR_BUFFER_BIT, GL_NEAREST);
   glBindFramebuffer(GL_READ_FRAMEBUFFER, t.fb);
   unsigned inside = pixel(2, 2), outside = pixel(N - 2, N - 2);
   int mixed = 0;
   for (int x = 0; x < N; x++) {
      unsigned p = pixel(x, N - 1 - x); /* on the diagonal edge */
      mixed += p != RED && p != BLUE;
   }
   glUseProgram(0);
   glDeleteProgram(prog);
   glDeleteBuffers(1, &vb);
   glDeleteFramebuffers(1, &fb);
   glDeleteRenderbuffers(1, &rb);
   target_free(&t);
   REQUIRE(status == GL_FRAMEBUFFER_COMPLETE && ok, "4x RGBA8 framebuffer: 0x%x", status);
   REQUIRE(inside == RED && outside == BLUE, "resolved inside %08x outside %08x", inside, outside);
   REQUIRE(mixed > 0, "no part-covered pixel on the edge (not multisampled)");
   return 1;
}

/* indexed quads with a depth buffer and the scissor: the near quad wins where both draw */
static int case_draw_elements_depth(void)
{
   static const char kVs[] = "#version 300 es\nin vec3 pos;\nvoid main() { gl_Position = vec4(pos, 1.0); }\n";
   static const char kFs[] = "#version 300 es\nprecision mediump float;\nuniform vec4 c;\nout vec4 color;\n"
                             "void main() { color = c; }\n";
   GLuint prog = program(kVs, kFs);
   if (!prog)
      return 0;
   /* far: the whole target at z 0.5; near: the left half at z -0.5 */
   static const GLfloat kV[] = {-1, -1, 0.5f, 1, -1, 0.5f, -1, 1, 0.5f, 1, 1, 0.5f,
                                -1, -1, -0.5f, 0, -1, -0.5f, -1, 1, -0.5f, 0, 1, -0.5f};
   static const GLushort kI[] = {0, 1, 2, 2, 1, 3, 4, 5, 6, 6, 5, 7};
   GLuint b[2], rb;
   glGenBuffers(2, b);
   glBindBuffer(GL_ARRAY_BUFFER, b[0]);
   glBufferData(GL_ARRAY_BUFFER, sizeof(kV), kV, GL_STATIC_DRAW);
   glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, b[1]);
   glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(kI), kI, GL_STATIC_DRAW);
   struct target t;
   REQUIRE(target_new(&t, 32, 32), "target incomplete");
   glGenRenderbuffers(1, &rb);
   glBindRenderbuffer(GL_RENDERBUFFER, rb);
   glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, 32, 32);
   glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rb);
   GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
   glClearDepthf(1);
   glClearColor(0, 0, 0, 1);
   glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
   glEnable(GL_DEPTH_TEST);
   glUseProgram(prog);
   GLint c = glGetUniformLocation(prog, "c");
   glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, NULL);
   glEnableVertexAttribArray(0);
   glUniform4f(c, 1, 0, 0, 1);
   glDrawRangeElements(GL_TRIANGLES, 4, 7, 6, GL_UNSIGNED_SHORT, (void *)(6 * sizeof(GLushort))); /* near, red */
   glUniform4f(c, 0, 1, 0, 1);
   glEnable(GL_SCISSOR_TEST);
   glScissor(0, 0, 32, 16); /* bottom half only */
   glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, NULL); /* far, green, behind the red */
   glDisable(GL_SCISSOR_TEST);
   glDisable(GL_DEPTH_TEST);
   glDisableVertexAttribArray(0);
   unsigned bl = pixel(4, 4), br = pixel(28, 4), tl = pixel(4, 28), tr = pixel(28, 28);
   glUseProgram(0);
   glDeleteProgram(prog);
   glDeleteBuffers(2, b);
   glDeleteRenderbuffers(1, &rb);
   target_free(&t);
   REQUIRE(status == GL_FRAMEBUFFER_COMPLETE, "RGBA8 + D16: 0x%x", status);
   REQUIRE(bl == RED && br == GREEN && tl == RED && tr == BLACK, "%08x %08x %08x %08x", bl, br, tl, tr);
   return 1;
}

static int case_instanced(void)
{
   static const char kVs[] = "#version 300 es\nin vec2 pos;\nin vec2 offset;\nin vec4 rgba;\nout vec4 v;\n"
                             "void main() { v = rgba + vec4(0.0, 0.0, float(gl_InstanceID) * 0.0, 0.0);\n"
                             "  gl_Position = vec4(pos * 0.5 + offset, 0.0, 1.0); }\n";
   static const char kFs[] = "#version 300 es\nprecision mediump float;\nin vec4 v;\nout vec4 color;\n"
                             "void main() { color = v; }\n";
   GLuint prog = program(kVs, kFs);
   if (!prog)
      return 0;
   GLint off = glGetAttribLocation(prog, "offset"), col = glGetAttribLocation(prog, "rgba");
   static const GLfloat kInst[] = {-0.5f, -0.5f, 1, 0, 0, 1, 0.5f, -0.5f, 0, 1, 0, 1,
                                   -0.5f, 0.5f,  0, 0, 1, 1, 0.5f, 0.5f,  1, 1, 1, 1};
   GLuint b;
   glGenBuffers(1, &b);
   struct target t;
   REQUIRE(target_new(&t, 32, 32), "target incomplete");
   clear(0, 0, 0, 1);
   glUseProgram(prog);
   draw_quad(); /* binds the quad buffer to attribute 0, then: */
   clear(0, 0, 0, 1);
   glBindBuffer(GL_ARRAY_BUFFER, quad_vbo);
   glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
   glEnableVertexAttribArray(0);
   glBindBuffer(GL_ARRAY_BUFFER, b);
   glBufferData(GL_ARRAY_BUFFER, sizeof(kInst), kInst, GL_STATIC_DRAW);
   glVertexAttribPointer(off, 2, GL_FLOAT, GL_FALSE, 6 * sizeof(GLfloat), NULL);
   glVertexAttribPointer(col, 4, GL_FLOAT, GL_FALSE, 6 * sizeof(GLfloat), (void *)(2 * sizeof(GLfloat)));
   glVertexAttribDivisor(off, 1);
   glVertexAttribDivisor(col, 1);
   glEnableVertexAttribArray(off);
   glEnableVertexAttribArray(col);
   glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, 4);
   glVertexAttribDivisor(off, 0);
   glVertexAttribDivisor(col, 0);
   glDisableVertexAttribArray(0);
   glDisableVertexAttribArray(off);
   glDisableVertexAttribArray(col);
   unsigned q[4] = {pixel(8, 8), pixel(24, 8), pixel(8, 24), pixel(24, 24)};
   glUseProgram(0);
   glDeleteProgram(prog);
   glDeleteBuffers(1, &b);
   target_free(&t);
   REQUIRE(off >= 0 && col >= 0, "attribute locations %d %d", off, col);
   REQUIRE(q[0] == RED && q[1] == GREEN && q[2] == BLUE && q[3] == WHITE, "%08x %08x %08x %08x", q[0], q[1], q[2],
           q[3]);
   return 1;
}

static int case_ubo(void)
{
   static const char kFs[] = "#version 300 es\nprecision mediump float;\n"
                             "layout(std140) uniform A { vec4 scale; vec4 add; };\n"
                             "layout(std140) uniform B { vec4 base; };\nout vec4 color;\n"
                             "void main() { color = base * scale + add; }\n";
   GLuint prog = program(VS_QUAD, kFs);
   if (!prog)
      return 0;
   GLint align = 256;
   glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &align);
   GLfloat data[256 / 4 * 2 + 4] = {0};
   GLfloat *a = data, *bb = data + align / 4; /* block B at the next aligned offset */
   a[0] = 0, a[1] = 1, a[2] = 0.5f, a[3] = 1; /* scale */
   a[4] = 0, a[5] = 0, a[6] = 0.5f, a[7] = 0; /* add */
   bb[0] = 1, bb[1] = 1, bb[2] = 1, bb[3] = 1;
   GLuint ub;
   glGenBuffers(1, &ub);
   glBindBuffer(GL_UNIFORM_BUFFER, ub);
   glBufferData(GL_UNIFORM_BUFFER, align + 16, data, GL_STATIC_DRAW);
   glUniformBlockBinding(prog, glGetUniformBlockIndex(prog, "A"), 3);
   glUniformBlockBinding(prog, glGetUniformBlockIndex(prog, "B"), 7);
   glBindBufferRange(GL_UNIFORM_BUFFER, 3, ub, 0, 32);
   glBindBufferRange(GL_UNIFORM_BUFFER, 7, ub, align, 16);
   GLint size = 0;
   glGetActiveUniformBlockiv(prog, glGetUniformBlockIndex(prog, "A"), GL_UNIFORM_BLOCK_DATA_SIZE, &size);
   struct target t;
   REQUIRE(target_new(&t, 8, 8), "target incomplete");
   glUseProgram(prog);
   draw_quad();
   unsigned p = pixel(4, 4);
   glUseProgram(0);
   glDeleteProgram(prog);
   glDeleteBuffers(1, &ub);
   target_free(&t);
   REQUIRE(size == 32, "block A size %d", size);
   REQUIRE(p == RGBA(0, 255, 255, 255), "%08x, want cyan", p);
   return 1;
}

/* WebRender's GPU cache and prim headers: RGBA32F and RGBA32I textures read with texelFetch in the vertex shader */
static int case_vertex_texture_fetch(void)
{
   static const char kVs[] = "#version 300 es\nin vec2 pos;\nuniform highp sampler2D f;\nuniform highp isampler2D i;\n"
                             "flat out vec4 v;\nvoid main() {\n"
                             "  vec4 a = texelFetch(f, ivec2(1, 0), 0); ivec4 b = texelFetch(i, ivec2(0, 1), 0);\n"
                             "  v = vec4(a.x, a.y * 0.5, float(b.z) / 1000.0, float(b.w + 70000) / 1000.0);\n"
                             "  gl_Position = vec4(pos, 0.0, 1.0); }\n";
   static const char kFs[] = "#version 300 es\nprecision highp float;\nflat in vec4 v;\nout vec4 color;\n"
                             "void main() { color = v; }\n";
   GLuint prog = program(kVs, kFs);
   if (!prog)
      return 0;
   static const GLfloat kF[16] = {9, 9, 9, 9, 0.25f, 2.0f, 0, 0, 9, 9, 9, 9, 9, 9, 9, 9};
   static const GLint kI[16] = {7, 7, 7, 7, 7, 7, 7, 7, 1, 2, 500, -69000, 7, 7, 7, 7};
   GLuint tex[2];
   glGenTextures(2, tex);
   glActiveTexture(GL_TEXTURE1);
   glBindTexture(GL_TEXTURE_2D, tex[0]);
   glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, 2, 2, 0, GL_RGBA, GL_FLOAT, kF);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   glActiveTexture(GL_TEXTURE2);
   glBindTexture(GL_TEXTURE_2D, tex[1]);
   glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32I, 2, 2, 0, GL_RGBA_INTEGER, GL_INT, kI);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   glActiveTexture(GL_TEXTURE0);
   struct target t;
   REQUIRE(target_new(&t, 4, 4), "target incomplete");
   glUseProgram(prog);
   glUniform1i(glGetUniformLocation(prog, "f"), 1);
   glUniform1i(glGetUniformLocation(prog, "i"), 2);
   draw_quad();
   unsigned p = pixel(1, 1);
   glUseProgram(0);
   glDeleteProgram(prog);
   glDeleteTextures(2, tex);
   target_free(&t);
   REQUIRE(near(p, RGBA(64, 255, 128, 255), 1), "%08x, want %08x", p, RGBA(64, 255, 128, 255));
   return 1;
}

static int case_transform_feedback(void)
{
   static const char kVs[] = "#version 300 es\nin vec4 pos;\nout vec4 doubled;\n"
                             "void main() { doubled = pos * 2.0 + vec4(float(gl_VertexID));\n"
                             "  gl_Position = pos; gl_PointSize = 1.0; }\n";
   static const char kFs[] = "#version 300 es\nprecision mediump float;\nout vec4 color;\n"
                             "void main() { color = vec4(1.0); }\n";
   GLuint v = compile(GL_VERTEX_SHADER, kVs), f = v ? compile(GL_FRAGMENT_SHADER, kFs) : 0;
   if (!v || !f)
      return 0;
   GLuint prog = glCreateProgram();
   glAttachShader(prog, v);
   glAttachShader(prog, f);
   glBindAttribLocation(prog, 0, "pos");
   const char *varyings[] = {"doubled"};
   glTransformFeedbackVaryings(prog, 1, varyings, GL_INTERLEAVED_ATTRIBS);
   glLinkProgram(prog);
   glDeleteShader(v);
   glDeleteShader(f);
   GLint linked = 0;
   glGetProgramiv(prog, GL_LINK_STATUS, &linked);
   REQUIRE(linked, "link with a feedback varying");
   static const GLfloat kIn[16] = {1, 2, 3, 4, 5, 6, 7, 8, -1, -2, -3, -4, 0.5f, 0, 0, 1};
   GLuint b[2], tf, q;
   glGenBuffers(2, b);
   glBindBuffer(GL_ARRAY_BUFFER, b[0]);
   glBufferData(GL_ARRAY_BUFFER, sizeof(kIn), kIn, GL_STATIC_DRAW);
   glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, NULL);
   glEnableVertexAttribArray(0);
   glGenTransformFeedbacks(1, &tf);
   glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, tf);
   glBindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER, b[1]);
   glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, sizeof(kIn), NULL, GL_STREAM_READ);
   glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, b[1]);
   glGenQueries(1, &q);
   struct target t; /* the surfaceless default framebuffer is incomplete: a draw there is INVALID_FRAMEBUFFER_OPERATION */
   REQUIRE(target_new(&t, 1, 1), "target incomplete");
   glUseProgram(prog);
   glEnable(GL_RASTERIZER_DISCARD);
   glBeginQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, q);
   glBeginTransformFeedback(GL_POINTS);
   glDrawArrays(GL_POINTS, 0, 4);
   glEndTransformFeedback();
   glEndQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN);
   glDisable(GL_RASTERIZER_DISCARD);
   glDisableVertexAttribArray(0);
   GLenum draw_error = glGetError();
   GLuint written = 0;
   glGetQueryObjectuiv(q, GL_QUERY_RESULT, &written);
   const GLfloat *m = glMapBufferRange(GL_TRANSFORM_FEEDBACK_BUFFER, 0, sizeof(kIn), GL_MAP_READ_BIT);
   int bad = -1;
   for (int i = 0; m && i < 16 && bad < 0; i++)
      if (m[i] != kIn[i] * 2 + i / 4)
         bad = i;
   float got = m && bad >= 0 ? m[bad] : 0;
   if (m)
      glUnmapBuffer(GL_TRANSFORM_FEEDBACK_BUFFER);
   glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, 0);
   glUseProgram(0);
   glDeleteProgram(prog);
   glDeleteQueries(1, &q);
   glDeleteTransformFeedbacks(1, &tf);
   glDeleteBuffers(2, b);
   target_free(&t);
   REQUIRE(draw_error == GL_NO_ERROR, "the feedback draw: GL error 0x%x", draw_error);
   REQUIRE(written == 4, "PRIMITIVES_WRITTEN %u", written);
   REQUIRE(m, "map the feedback buffer");
   REQUIRE(bad < 0, "value %d = %g, want %g", bad, got, kIn[bad] * 2 + bad / 4);
   return 1;
}

static int case_sync_query(void)
{
   GLuint prog = program(VS_QUAD, kFsRed), q[2];
   if (!prog)
      return 0;
   struct target t;
   REQUIRE(target_new(&t, 16, 16), "target incomplete");
   glGenQueries(2, q);
   glUseProgram(prog);
   glBeginQuery(GL_ANY_SAMPLES_PASSED, q[0]);
   draw_quad();
   glEndQuery(GL_ANY_SAMPLES_PASSED);
   glEnable(GL_SCISSOR_TEST);
   glScissor(0, 0, 0, 0);
   glBeginQuery(GL_ANY_SAMPLES_PASSED_CONSERVATIVE, q[1]);
   draw_quad();
   glEndQuery(GL_ANY_SAMPLES_PASSED_CONSERVATIVE);
   glDisable(GL_SCISSOR_TEST);
   GLsync s = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
   GLenum w = glClientWaitSync(s, GL_SYNC_FLUSH_COMMANDS_BIT, 2000000000ull);
   GLint status = 0;
   glGetSynciv(s, GL_SYNC_STATUS, 1, NULL, &status);
   glDeleteSync(s);
   GLuint any[2] = {7, 7};
   glGetQueryObjectuiv(q[0], GL_QUERY_RESULT, &any[0]);
   glGetQueryObjectuiv(q[1], GL_QUERY_RESULT, &any[1]);
   glUseProgram(0);
   glDeleteProgram(prog);
   glDeleteQueries(2, q);
   target_free(&t);
   REQUIRE(w == GL_ALREADY_SIGNALED || w == GL_CONDITION_SATISFIED, "glClientWaitSync 0x%x", w);
   REQUIRE(status == GL_SIGNALED, "SYNC_STATUS 0x%x", status);
   REQUIRE(any[0] == 1 && any[1] == 0, "ANY_SAMPLES_PASSED %u, scissored away %u", any[0], any[1]);
   return 1;
}

static int case_shader_errors(void)
{
   GLuint s = glCreateShader(GL_FRAGMENT_SHADER);
   const char *bad = "#version 300 es\nprecision mediump float;\nout vec4 color;\nvoid main() { color = nope; }\n";
   glShaderSource(s, 1, &bad, NULL);
   glCompileShader(s);
   GLint ok = 1, len = 0;
   glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
   glGetShaderiv(s, GL_INFO_LOG_LENGTH, &len);
   glDeleteShader(s);
   REQUIRE(!ok && len > 1, "an undeclared name compiled (status %d, log %d)", ok, len);
   /* the fragment shader reads a varying the vertex shader never writes */
   GLuint p = program(VS_QUAD, "#version 300 es\nprecision mediump float;\nin vec4 missing;\nout vec4 color;\n"
                               "void main() { color = missing; }\n");
   glDeleteProgram(p);
   REQUIRE(!p, "a program with an unmatched varying linked");
   why[0] = 0; /* the expected link error is not this case's result */
   return 1;
}

/* WebRender's premultiplied-alpha blend, and two colour attachments written at once */
static int case_blend_mrt(void)
{
   static const char kFs[] = "#version 300 es\nprecision mediump float;\nlayout(location = 0) out vec4 a;\n"
                             "layout(location = 1) out vec4 b;\n"
                             "void main() { a = vec4(0.5, 0.0, 0.0, 0.5); b = vec4(0.0, 1.0, 0.0, 1.0); }\n";
   GLuint prog = program(VS_QUAD, kFs), tex;
   if (!prog)
      return 0;
   struct target t;
   REQUIRE(target_new(&t, 8, 8), "target incomplete");
   glGenTextures(1, &tex);
   glBindTexture(GL_TEXTURE_2D, tex);
   glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 8, 8);
   glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, tex, 0);
   static const GLenum kBufs[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
   glDrawBuffers(2, kBufs);
   static const GLfloat kBlue[] = {0, 0, 1, 1}, kBlack[] = {0, 0, 0, 1};
   glClearBufferfv(GL_COLOR, 0, kBlue);
   glClearBufferfv(GL_COLOR, 1, kBlack);
   glEnable(GL_BLEND);
   glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
   glUseProgram(prog);
   draw_quad();
   glDisable(GL_BLEND);
   glBlendFunc(GL_ONE, GL_ZERO);
   glReadBuffer(GL_COLOR_ATTACHMENT0);
   unsigned p0 = pixel(4, 4);
   glReadBuffer(GL_COLOR_ATTACHMENT1);
   unsigned p1 = pixel(4, 4);
   glReadBuffer(GL_COLOR_ATTACHMENT0);
   static const GLenum kOne[] = {GL_COLOR_ATTACHMENT0};
   glDrawBuffers(1, kOne);
   glUseProgram(0);
   glDeleteProgram(prog);
   glDeleteTextures(1, &tex);
   target_free(&t);
   REQUIRE(near(p0, RGBA(128, 0, 128, 255), 1), "blended %08x, want %08x", p0, RGBA(128, 0, 128, 255));
   REQUIRE(p1 == GREEN, "second attachment %08x", p1);
   return 1;
}

/* ---- the shader cache ---- */

/* Mesa's own (util/disk_cache.h, util/compress.h), declared here: their headers pull in Mesa's build tree */
struct disk_cache;
struct disk_cache *disk_cache_create(const char *gpu_name, const char *driver_id, uint64_t driver_flags);
void disk_cache_destroy(struct disk_cache *cache);
void disk_cache_wait_for_idle(struct disk_cache *cache);
void disk_cache_compute_key(struct disk_cache *cache, const void *data, size_t size, unsigned char key[20]);
void disk_cache_put(struct disk_cache *cache, const unsigned char key[20], const void *data, size_t size, void *meta);
void *disk_cache_get(struct disk_cache *cache, const unsigned char key[20], size_t *size);
size_t util_compress_max_compressed_len(size_t in_data_size);
size_t util_compress_deflate(const unsigned char *in, size_t in_size, unsigned char *out, size_t out_size);
int util_compress_inflate(const unsigned char *in, size_t in_size, unsigned char *out, size_t out_size);

static char cache_dir[96];

/* what the cache needs, step by step: zlib (libzcore), stdio read/write on one "r+b" stream as mesa_cache_db.c
 * does, then a put and get through Mesa's disk cache */
static int case_shader_cache(void)
{
   static unsigned char data[4096], packed[4200], back[4096];
   for (unsigned i = 0; i < sizeof(data); i++)
      data[i] = (unsigned char)(i % 251 ^ i / 97);
   size_t max = util_compress_max_compressed_len(sizeof(data));
   size_t n = util_compress_deflate(data, sizeof(data), packed, max < sizeof(packed) ? max : sizeof(packed));
   REQUIRE(n > 0, "deflate failed (libzcore)");
   REQUIRE(util_compress_inflate(packed, n, back, sizeof(back)) && !memcmp(back, data, sizeof(data)),
           "inflate of %u bytes failed (libzcore)", (unsigned)n);

   char path[160];
   snprintf(path, sizeof(path), "%s/probe", cache_dir);
   FILE *f = fopen(path, "w+b");
   REQUIRE(f, "fopen %s", path);
   static const char kHead[20] = "MESA_DB";
   char head[20] = "";
   int ok = fwrite(kHead, 1, 20, f) == 20;
   rewind(f);
   fflush(f);
   ok = ok && fread(head, 1, 20, f) == 20 && !memcmp(head, kHead, 20);
   ok = ok && !fseek(f, 0, SEEK_END);
   long end = ftell(f);
   ok = ok && end == 20 && fwrite(data, 1, 100, f) == 100;
   fflush(f);
   ok = ok && !fseek(f, 20, SEEK_SET) && fread(back, 1, 100, f) == 100 && !memcmp(back, data, 100);
   fclose(f);
   unlink(path);
   REQUIRE(ok, "stdio on one r+b stream: read, seek, write, read back failed (end %ld)", end);

   char id[32];
   snprintf(id, sizeof(id), "probe-%ld", (long)time(NULL));
   struct disk_cache *c = disk_cache_create("neogles", id, 0);
   REQUIRE(c, "disk_cache_create failed");
   unsigned char key[20];
   disk_cache_compute_key(c, id, strlen(id), key);
   disk_cache_put(c, key, data, sizeof(data), NULL);
   disk_cache_wait_for_idle(c);
   size_t size = 0;
   void *got = disk_cache_get(c, key, &size);
   ok = got && size == sizeof(data) && !memcmp(got, data, size);
   free(got);
   disk_cache_destroy(c);
   REQUIRE(ok, "disk cache put + get: %s (%u bytes)", got ? "wrong data" : "nothing back", (unsigned)size);
   return 1;
}

/* ---- WebRender's shaders ---- */

struct buf {
   char *p;
   size_t n, cap;
};

static void put(struct buf *b, const char *s, size_t n)
{
   if (b->n + n + 1 > b->cap) {
      b->cap = (b->n + n + 1) * 2;
      b->p = realloc(b->p, b->cap);
   }
   memcpy(b->p + b->n, s, n);
   b->n += n;
   b->p[b->n] = 0;
}

static const char *wr_file(const char *name, size_t n)
{
   for (unsigned i = 0; i < sizeof(wr_files) / sizeof(wr_files[0]); i++)
      if (strlen(wr_files[i].name) == n && !strncmp(wr_files[i].name, name, n))
         return wr_files[i].src;
   return NULL;
}

/* webrender_build's ShaderSourceParser: "#include a,b" lines expanded, each file once */
static int wr_parse(struct buf *b, const char *src, const char **seen, int *nseen)
{
   while (*src) {
      const char *end = strchr(src, '\n');
      size_t len = end ? (size_t)(end - src) : strlen(src);
      if (len > 9 && !strncmp(src, "#include ", 9)) {
         for (const char *p = src + 9; p < src + len;) {
            const char *comma = memchr(p, ',', src + len - p);
            size_t n = (comma ? comma : src + len) - p;
            const char *inc = wr_file(p, n);
            if (!inc)
               return 0;
            int dup = 0;
            for (int i = 0; i < *nseen; i++)
               dup |= seen[i] == inc;
            if (!dup) {
               seen[(*nseen)++] = inc;
               if (!wr_parse(b, inc, seen, nseen))
                  return 0;
            }
            p += n + 1;
         }
      } else {
         put(b, src, len);
         put(b, "\n", 1);
      }
      src += len + (end != NULL);
   }
   return 1;
}

/* build_shader_strings for ShaderVersion::Gles */
static char *wr_source(const struct wr_program *prog, int vertex)
{
   struct buf b = {0};
   char line[160];
   snprintf(line, sizeof(line), "#version 300 es\n// shader: %s %s\n#define WR_%s_SHADER\n"
                                "#define WR_MAX_VERTEX_TEXTURE_WIDTH 1024U\n",
            prog->name, prog->features, vertex ? "VERTEX" : "FRAGMENT");
   put(&b, line, strlen(line));
   for (const char *f = prog->features; *f;) {
      const char *comma = strchr(f, ',');
      size_t n = comma ? (size_t)(comma - f) : strlen(f);
      snprintf(line, sizeof(line), "#define WR_FEATURE_%.*s\n", (int)n, f);
      put(&b, line, strlen(line));
      f += n + (comma != NULL);
   }
   const char *seen[64];
   int nseen = 0;
   if (!wr_parse(&b, wr_file(prog->name, strlen(prog->name)), seen, &nseen)) {
      free(b.p);
      return NULL;
   }
   return b.p;
}

static double wr_ms[sizeof(wr_programs) / sizeof(wr_programs[0])];
static int wr_index;

/* one program: compiled and linked, and with GL_KHR_parallel_shader_compile until freedreno's compile threads have
 * its first variants (what a first draw would wait for) */
static int case_wr(void)
{
   const struct wr_program *wp = &wr_programs[wr_index];
   char *vs = wr_source(wp, 1), *fs = wr_source(wp, 0);
   REQUIRE(vs && fs, "an #include not in wr_shaders.h");
   static int parallel = -1;
   if (parallel < 0)
      parallel = has_ext("GL_KHR_parallel_shader_compile");
   double t0 = now_ms();
   GLuint v = compile(GL_VERTEX_SHADER, vs), f = v ? compile(GL_FRAGMENT_SHADER, fs) : 0;
   free(vs);
   free(fs);
   if (!v || !f) {
      glDeleteShader(v);
      return 0;
   }
   GLuint p = glCreateProgram();
   glAttachShader(p, v);
   glAttachShader(p, f);
   glLinkProgram(p);
   GLint ok = 0, done = 0;
   glGetProgramiv(p, GL_LINK_STATUS, &ok);
   for (int i = 0; ok && parallel && !done && i < 30000; i++) {
      glGetProgramiv(p, GL_COMPLETION_STATUS_KHR, &done);
      if (!done)
         usleep(1000);
   }
   wr_ms[wr_index] = now_ms() - t0;
   char log[100] = "";
   if (!ok)
      glGetProgramInfoLog(p, sizeof(log), NULL, log);
   glDeleteShader(v);
   glDeleteShader(f);
   glDeleteProgram(p);
   REQUIRE(ok, "link: %s", log);
   snprintf(why, sizeof(why), "%.0f ms", wr_ms[wr_index]);
   return 1;
}

/* ---- the run ---- */

/* empties a folder of the shader cache, depth first (P.I.P.S. has no nftw) */
static void remove_tree(const char *path)
{
   DIR *d = opendir(path);
   if (d) {
      struct dirent *e;
      char child[512];
      while ((e = readdir(d)) != NULL) {
         if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
         snprintf(child, sizeof(child), "%s/%s", path, e->d_name);
         struct stat st;
         if (!stat(child, &st) && S_ISDIR(st.st_mode))
            remove_tree(child);
         else
            unlink(child);
      }
      closedir(d);
   }
   rmdir(path);
}

/* what the shader cache left on C: (two levels), so a run shows whether it wrote anything */
static int cache_files;
static long cache_bytes;

static void list_tree(const char *path, int depth)
{
   DIR *d = opendir(path);
   if (!d) {
      say("NEOGLES cache: %s missing", path);
      return;
   }
   struct dirent *e;
   char child[512];
   while ((e = readdir(d)) != NULL) {
      if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
         continue;
      snprintf(child, sizeof(child), "%s/%s", path, e->d_name);
      struct stat st;
      if (stat(child, &st))
         continue;
      if (S_ISDIR(st.st_mode) && depth > 0)
         list_tree(child, depth - 1);
      else
         cache_files++, cache_bytes += st.st_size;
   }
   closedir(d);
}

static int failed, passed;

static void run(const char *name, int (*fn)(void))
{
   while (glGetError() != GL_NO_ERROR)
      ;
   why[0] = 0;
   int ok = fn();
   GLenum e = glGetError();
   if (e != GL_NO_ERROR) {
      size_t n = strlen(why);
      snprintf(why + n, sizeof(why) - n, "%sGL error 0x%x", n ? ", " : "", e);
      ok = 0;
   }
   say("NEOGLES %s: %s%s%s", name, ok ? "ok" : "FAIL", why[0] ? " " : "", why);
   ok ? passed++ : failed++;
}

int neogles_run(const char *args)
{
   char dir[192];
   const char *home = getenv("MESA_SHADER_CACHE_DIR");
   snprintf(cache_dir, sizeof(cache_dir), "%s", home ? home : neosymbian_cache_home());
   snprintf(dir, sizeof(dir), "%s/mesa_shader_cache_db", cache_dir);
   if (strstr(args, "nocache"))
      setenv("MESA_SHADER_CACHE_DISABLE", "true", 1);
   if (strstr(args, "clean")) {
      remove_tree(dir);
      say("NEOGLES: cache %s emptied", dir);
   }
   int cache = !strstr(args, "nocache");
   failed = passed = 0;
   EGLDisplay dpy = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
   EGLint major = 0, minor = 0;
   if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, &major, &minor)) {
      say("NEOGLES egl: FAIL no EGL display (eglGetError 0x%x)", eglGetError());
      return 1;
   }
   eglBindAPI(EGL_OPENGL_ES_API);
   static const EGLint kCtx[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 2, EGL_NONE};
   EGLContext ctx = eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, kCtx);
   if (ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) {
      say("NEOGLES egl: FAIL no GLES 3.2 context (eglGetError 0x%x)", eglGetError());
      eglTerminate(dpy);
      return 1;
   }
   if (!strstr(args, "wronly")) {
      static const struct { const char *name; int (*fn)(void); } kCases[] = {
         {"info", case_info},
         {"triangle", case_triangle},
         {"limits", case_limits},
         {"state", case_state},
         {"buffers", case_buffers},
         {"tex_rgba8", case_tex_rgba8},
         {"tex_bgra8", case_tex_bgra8},
         {"tex_r8", case_tex_r8},
         {"tex_rg8", case_tex_rg8},
         {"tex_rgba16f", case_tex_rgba16f},
         {"pbo", case_pbo},
         {"mipmap", case_mipmap},
         {"fbo_completeness", case_fbo_completeness},
         {"blit", case_blit},
         {"msaa_resolve", case_msaa_resolve},
         {"draw_elements_depth", case_draw_elements_depth},
         {"instanced", case_instanced},
         {"ubo", case_ubo},
         {"vertex_texture_fetch", case_vertex_texture_fetch},
         {"transform_feedback", case_transform_feedback},
         {"sync_query", case_sync_query},
         {"shader_errors", case_shader_errors},
         {"blend_mrt", case_blend_mrt},
      };
      for (unsigned i = 0; i < sizeof(kCases) / sizeof(kCases[0]); i++)
         run(kCases[i].name, kCases[i].fn);
   }
   if (cache)
      run("shader_cache", case_shader_cache);
   int nwr = sizeof(wr_programs) / sizeof(wr_programs[0]), nok = 0;
   double min = 1e9, max = 0, sum = 0;
   for (wr_index = 0; wr_index < nwr; wr_index++) {
      char name[80];
      const struct wr_program *wp = &wr_programs[wr_index];
      snprintf(name, sizeof(name), "wr_%s%s%s%s", wp->name, wp->features[0] ? "(" : "", wp->features,
               wp->features[0] ? ")" : "");
      int before = failed;
      run(name, case_wr);
      if (failed == before) {
         double ms = wr_ms[wr_index];
         nok++, sum += ms, min = ms < min ? ms : min, max = ms > max ? ms : max;
      }
   }
   if (nok)
      say("NEOGLES wr: %d programs, compile+link min %.1f avg %.1f max %.1f ms, total %.0f ms (shader cache %s)", nok,
          min, sum / nok, max, sum, cache ? "on" : "off");
   glDeleteBuffers(1, &quad_vbo);
   quad_vbo = 0;
   say("NEOGLES end: release the context"); /* each teardown step, so a hang or a thread's panic shows where */
   eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
   say("NEOGLES end: destroy the context");
   eglDestroyContext(dpy, ctx);
   say("NEOGLES end: terminate EGL");
   eglTerminate(dpy); /* the shader cache's writes are flushed here */
   say("NEOGLES end: done");
   if (cache) {
      cache_files = 0, cache_bytes = 0;
      list_tree(dir, 1);
      say("NEOGLES cache: %s holds %d files, %ld bytes", dir, cache_files, cache_bytes);
   }
   say("NEOGLES: %d cases, %d ok, %d failed", passed + failed, passed, failed);
   return failed;
}
