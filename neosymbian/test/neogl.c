/* SPDX-License-Identifier: Apache-2.0 */
/* NEOGL.EXE's test (docs hardware/gpu-mesa.md, GL1): a surfaceless EGL + GLES context on freedreno draws a red
 * triangle on a blue clear into a 64x64 RGBA8 framebuffer object, reads it back and checks every pixel. The renderer
 * must be an Adreno 615. GL5: then times glReadPixels of a fresh 1024x1024 clear, 8 rounds, each a new colour (so a
 * stale cached line would show), and wants 200 MB/s. Returns the number of failed checks; neogl_log (neogl_main.cpp)
 * prints each line. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>

void neogl_log(const char *line);

static int failures;

static void say(const char *fmt, ...)
{
   char line[200]; /* the debug monitor faults on lines over 256 bytes */
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(line, sizeof(line), fmt, ap);
   va_end(ap);
   neogl_log(line);
}

static void check(int ok, const char *what)
{
   say("neogl: %s ... %s", what, ok ? "ok" : "FAILED");
   failures += !ok;
}

static const char kVs[] = "#version 300 es\n"
                          "in vec2 pos;\n"
                          "void main() { gl_Position = vec4(pos, 0.0, 1.0); }\n";
static const char kFs[] = "#version 300 es\n"
                          "precision mediump float;\n"
                          "out vec4 color;\n"
                          "void main() { color = vec4(1.0, 0.0, 0.0, 1.0); }\n";

static GLuint shader(GLenum type, const char *src)
{
   GLuint s = glCreateShader(type);
   glShaderSource(s, 1, &src, NULL);
   glCompileShader(s);
   GLint ok = 0;
   glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
   if (!ok) {
      char log[160] = "";
      glGetShaderInfoLog(s, sizeof(log), NULL, log);
      say("neogl: shader: %s", log);
   }
   return s;
}

enum { N = 64 };
#define RED 0xff0000ffu  /* RGBA bytes 255,0,0,255 read as a little-endian word */
#define BLUE 0xffff0000u /* 0,0,255,255 */

/* The triangle (-1,-1) (1,-1) (-1,1) covers the pixels whose centres have x + y < 63 (2016 of them) and maybe the 64
 * on the diagonal x + y = 63, which the fill rule decides; every other pixel keeps the clear colour. */
static void check_pixels(const unsigned *px)
{
   int red = 0, wrong = 0, first = -1;
   for (int y = 0; y < N; y++) {
      for (int x = 0; x < N; x++) {
         unsigned p = px[y * N + x];
         int want_red = x + y < N - 1, want_blue = x + y > N - 1;
         int bad = p != RED && p != BLUE;
         if ((want_red && p != RED) || (want_blue && p != BLUE) || bad) {
            if (first < 0)
               first = y * N + x;
            wrong++;
         }
         red += p == RED;
      }
   }
   if (first >= 0)
      say("neogl: first wrong pixel (%d,%d) = %08x", first % N, first / N, px[first]);
   say("neogl: %d red, %d wrong of %d", red, wrong, N * N);
   check(px[0] == RED, "pixel (0,0) is red");
   check(px[N * N - 1] == BLUE, "pixel (63,63) is blue");
   check(wrong == 0 && red >= 2016 && red <= 2016 + N, "every pixel as drawn");
}

/* GL5(5): glReadPixels of a 1024x1024 RGBA8 clear, 8 rounds of clear + read, each colour checked */
static void readback_speed(void)
{
   enum { S = 1024, ROUNDS = 8 };
   GLuint rb, fb;
   glGenRenderbuffers(1, &rb);
   glBindRenderbuffer(GL_RENDERBUFFER, rb);
   glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, S, S);
   glGenFramebuffers(1, &fb);
   glBindFramebuffer(GL_FRAMEBUFFER, fb);
   glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
   glViewport(0, 0, S, S);
   unsigned *px = malloc(S * S * 4);
   int right = px != NULL;
   struct timespec t0, t1;
   clock_gettime(CLOCK_MONOTONIC, &t0);
   for (int i = 0; px && i < ROUNDS; ++i) {
      unsigned g = 16 + i * 29;                          /* this round's green, red 255, blue 0, alpha 255 */
      glClearColor(1, g / 255.0f, 0, 1);
      glClear(GL_COLOR_BUFFER_BIT);
      glReadPixels(0, 0, S, S, GL_RGBA, GL_UNSIGNED_BYTE, px);
      unsigned want = 0xff0000ffu | (g << 8);
      if (px[0] != want || px[S * S / 2 + 17] != want || px[S * S - 1] != want) {
         say("neogl: read-back round %d: %08x %08x %08x, want %08x", i, px[0], px[S * S / 2 + 17], px[S * S - 1],
             want);
         right = 0;
      }
   }
   clock_gettime(CLOCK_MONOTONIC, &t1);
   double us = (t1.tv_sec - t0.tv_sec) * 1e6 + (t1.tv_nsec - t0.tv_nsec) / 1e3;
   unsigned mbs = us > 0 ? (unsigned)(ROUNDS * (double)S * S * 4 / us) : 0;
   say("neogl: read-back %dx%d x%d: %u us, %u MB/s", S, S, ROUNDS, (unsigned)us, mbs);
   check(right, "read-back colours");
   check(mbs >= 200, "read-back at 200 MB/s or more");
   free(px);
   glBindFramebuffer(GL_FRAMEBUFFER, 0);
   glDeleteFramebuffers(1, &fb);
   glDeleteRenderbuffers(1, &rb);
}

int neogl_run(const char *args)
{
   (void)args;
   failures = 0;
   say("neogl: EGL display");
   EGLDisplay dpy = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
   EGLint major = 0, minor = 0;
   say("neogl: eglInitialize");
   if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, &major, &minor)) {
      say("neogl: no EGL display (eglGetError 0x%x)", eglGetError());
      check(0, "EGL display");
      return failures;
   }
   say("neogl: EGL %d.%d %s", major, minor, eglQueryString(dpy, EGL_VENDOR));
   eglBindAPI(EGL_OPENGL_ES_API);
   static const EGLint kCtx[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 0, EGL_NONE};
   EGLContext ctx = eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, kCtx);
   if (ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) {
      say("neogl: no GLES 3 context (eglGetError 0x%x)", eglGetError());
      check(0, "GLES context");
      eglTerminate(dpy);
      return failures;
   }
   const char *renderer = (const char *)glGetString(GL_RENDERER);
   say("neogl: GL_VENDOR %s", (const char *)glGetString(GL_VENDOR));
   say("neogl: GL_RENDERER %s", renderer ? renderer : "(null)");
   say("neogl: GL_VERSION %s", (const char *)glGetString(GL_VERSION));
   check(renderer && strstr(renderer, "615"), "the renderer is an Adreno 615");

   GLuint rb, fb;
   glGenRenderbuffers(1, &rb);
   glBindRenderbuffer(GL_RENDERBUFFER, rb);
   glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, N, N);
   glGenFramebuffers(1, &fb);
   glBindFramebuffer(GL_FRAMEBUFFER, fb);
   glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
   check(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "framebuffer complete");

   GLuint prog = glCreateProgram();
   GLuint vs = shader(GL_VERTEX_SHADER, kVs), fs = shader(GL_FRAGMENT_SHADER, kFs);
   glAttachShader(prog, vs);
   glAttachShader(prog, fs);
   glBindAttribLocation(prog, 0, "pos");
   glLinkProgram(prog);
   GLint linked = 0;
   glGetProgramiv(prog, GL_LINK_STATUS, &linked);
   check(linked, "shaders compile and link");

   static const GLfloat kTri[] = {-1, -1, 1, -1, -1, 1};
   GLuint vb;
   glGenBuffers(1, &vb);
   glBindBuffer(GL_ARRAY_BUFFER, vb);
   glBufferData(GL_ARRAY_BUFFER, sizeof(kTri), kTri, GL_STATIC_DRAW);
   glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
   glEnableVertexAttribArray(0);

   glViewport(0, 0, N, N);
   glClearColor(0, 0, 1, 1);
   glClear(GL_COLOR_BUFFER_BIT);
   glUseProgram(prog);
   glDrawArrays(GL_TRIANGLES, 0, 3);
   glFinish();

   static unsigned px[N * N];
   memset(px, 0x5a, sizeof(px));
   glReadPixels(0, 0, N, N, GL_RGBA, GL_UNSIGNED_BYTE, px);
   GLenum err = glGetError();
   say("neogl: glGetError 0x%x", err);
   check(err == GL_NO_ERROR, "no GL errors");
   check_pixels(px);

   readback_speed();

   glDeleteBuffers(1, &vb);
   glDeleteProgram(prog);
   glDeleteShader(vs);
   glDeleteShader(fs);
   glDeleteFramebuffers(1, &fb);
   glDeleteRenderbuffers(1, &rb);
   eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
   eglDestroyContext(dpy, ctx);
   eglTerminate(dpy);
   return failures;
}
