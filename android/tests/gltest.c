// R10 GPU smoke test: Mesa (asahi) EGL on the phone's A12 GPU, offscreen.
// Prints the GL renderer/version, clears a pbuffer, draws a triangle, reads
// pixels back and checks them.  Built with the NDK against Mesa's
// libEGL_mesa.so / libGLESv2_mesa.so; run as root from /data/local/tmp with
// LD_LIBRARY_PATH pointing at them.
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static GLuint shader(GLenum type, const char* src)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512];
        glGetShaderInfoLog(s, sizeof(log), NULL, log);
        printf("shader compile failed: %s\n", log);
    }
    return s;
}

int main(void)
{
    EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint maj = 0, min = 0;
    if (!eglInitialize(d, &maj, &min)) {
        printf("FAIL eglInitialize 0x%x\n", eglGetError());
        return 1;
    }
    printf("EGL %d.%d vendor=%s\n", maj, min, eglQueryString(d, EGL_VENDOR));
    const EGLint ca[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                         EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
                         EGL_NONE};
    EGLConfig cfg;
    EGLint n = 0;
    if (!eglChooseConfig(d, ca, &cfg, 1, &n) || n < 1) {
        printf("FAIL eglChooseConfig 0x%x n=%d\n", eglGetError(), n);
        return 1;
    }
    const int W = 1125, H = 2436;
    const EGLint sa[] = {EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE};
    EGLSurface s = eglCreatePbufferSurface(d, cfg, sa);
    const EGLint xa[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    EGLContext c = eglCreateContext(d, cfg, EGL_NO_CONTEXT, xa);
    if (c == EGL_NO_CONTEXT) {
        const EGLint xa2[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
        c = eglCreateContext(d, cfg, EGL_NO_CONTEXT, xa2);
    }
    if (s == EGL_NO_SURFACE || c == EGL_NO_CONTEXT || !eglMakeCurrent(d, s, s, c)) {
        printf("FAIL surface/context 0x%x\n", eglGetError());
        return 1;
    }
    printf("GL_RENDERER=%s\nGL_VERSION=%s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));

    GLuint p = glCreateProgram();
    glAttachShader(p, shader(GL_VERTEX_SHADER,
                             "attribute vec2 pos; void main(){ gl_Position = vec4(pos, 0.0, 1.0); }"));
    glAttachShader(p, shader(GL_FRAGMENT_SHADER,
                             "precision mediump float; void main(){ gl_FragColor = vec4(0.0, 1.0, 0.0, 1.0); }"));
    glBindAttribLocation(p, 0, "pos");
    glLinkProgram(p);
    glUseProgram(p);
    const GLfloat tri[] = {-1, -1, 3, -1, -1, 3};  // covers the whole viewport
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, tri);
    glEnableVertexAttribArray(0);
    glViewport(0, 0, W, H);

    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    unsigned char px[4] = {0};
    glReadPixels(W / 2, H / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    printf("after clear: %u %u %u %u (want 255 0 0 255)\n", px[0], px[1], px[2], px[3]);
    int ok = px[0] == 255 && px[1] == 0;

    glDrawArrays(GL_TRIANGLES, 0, 3);
    glReadPixels(W / 2, H / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    printf("after draw:  %u %u %u %u (want 0 255 0 255)\n", px[0], px[1], px[2], px[3]);
    ok = ok && px[0] == 0 && px[1] == 255;

    // Throughput: 200 full-screen draws (blended), one glFinish.
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    double t0 = now();
    for (int i = 0; i < 200; i++)
        glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    double ms = now() - t0;
    printf("200 full-screen %dx%d draws: %.1f ms (%.2f ms each)\n", W, H, ms, ms / 200);
    printf(ok && glGetError() == GL_NO_ERROR ? "PASS\n" : "FAIL\n");
    return ok ? 0 : 1;
}
