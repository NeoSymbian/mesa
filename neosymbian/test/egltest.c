/* GL0 link test: Mesa's EGL (surfaceless) + GLES2 + freedreno, all static. Without the GPU it fails at run time. */
#include <stdio.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>

int main(void)
{
	EGLDisplay dpy = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
	EGLint major = 0, minor = 0;
	if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, &major, &minor)) {
		printf("egltest: no display (eglGetError 0x%x)\n", eglGetError());
		return 1;
	}
	printf("egltest: EGL %d.%d, %s\n", major, minor, eglQueryString(dpy, EGL_VENDOR));
	eglBindAPI(EGL_OPENGL_ES_API);
	printf("egltest: glGetString %p\n", (void *)glGetString(GL_RENDERER));
	eglTerminate(dpy);
	return 0;
}
