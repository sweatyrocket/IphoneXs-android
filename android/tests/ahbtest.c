// R10 icon-glitch probe: an AHardwareBuffer (a3 gralloc) imported into Mesa as
// an EGLImage texture, at an icon-like odd size.
//  read:  CPU writes a known pattern, the GPU samples it 1:1 into a pbuffer,
//         glReadPixels compares.
//  write: glTexSubImage2D writes the pattern into the imported texture, the
//         CPU locks the buffer and compares (stride from the lock).
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <android/hardware_buffer.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct ANativeWindowBuffer ANativeWindowBuffer;
#include <dlfcn.h>
typedef ANativeWindowBuffer* (*ToAnwb)(AHardwareBuffer*);

/* AHardwareBuffer is a GraphicBuffer; find its ANativeWindowBuffer by the
 * android_native_base_t magic (test-only; the public cast is not NDK API). */
static void* anwb(AHardwareBuffer* a)
{
    for (int o = 0; o < 64; o += 8)
        if (*(const uint32_t*)((const char*)a + o) == 0x5f626672u /* _bfr */)
            return (char*)a + o;
    return NULL;
}

static uint32_t pat(int x, int y) { return 0xff000000u | (uint32_t)(y & 0xff) << 8 | (uint32_t)(x & 0xff); }

int main(int argc, char** argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    const int W = argc > 1 ? atoi(argv[1]) : 147, H = argc > 2 ? atoi(argv[2]) : 147;
    EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    eglInitialize(d, NULL, NULL);
    const EGLint ca[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                         EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLConfig cfg;
    EGLint n;
    eglChooseConfig(d, ca, &cfg, 1, &n);
    const EGLint sa[] = {EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE};
    EGLSurface s = eglCreatePbufferSurface(d, cfg, sa);
    const EGLint xa[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    EGLContext c = eglCreateContext(d, cfg, EGL_NO_CONTEXT, xa);
    eglMakeCurrent(d, s, s, c);

    AHardwareBuffer_Desc desc = {.width = (uint32_t)W, .height = (uint32_t)H, .layers = 1,
                                 .format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM,
                                 .usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
                                          AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN |
                                          AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN};
    AHardwareBuffer* ahb = NULL;
    if (AHardwareBuffer_allocate(&desc, &ahb)) {
        printf("FAIL allocate\n");
        return 1;
    }
    AHardwareBuffer_describe(ahb, &desc);
    printf("AHB %ux%u stride=%u px\n", desc.width, desc.height, desc.stride);

    // CPU pattern
    uint8_t* p;
    AHardwareBuffer_lock(ahb, AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1, NULL, (void**)&p);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            ((uint32_t*)(p + (size_t)y * desc.stride * 4))[x] = pat(x, y);
    AHardwareBuffer_unlock(ahb, NULL);

    PFNEGLCREATEIMAGEKHRPROC createImage = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC target =
        (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    const EGLint ia[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
    EGLImageKHR img = createImage(d, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID,
                                  (EGLClientBuffer)anwb(ahb), ia);
    if (img == EGL_NO_IMAGE_KHR) {
        printf("FAIL eglCreateImageKHR 0x%x\n", eglGetError());
        return 1;
    }
    GLuint tex;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    target(GL_TEXTURE_2D, img);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    // read test: sample 1:1
    const char* vs = "attribute vec2 p; varying vec2 t; void main(){ t = p * 0.5 + 0.5; gl_Position = vec4(p, 0.0, 1.0); }";
    const char* fs = "precision highp float; varying vec2 t; uniform sampler2D s; void main(){ gl_FragColor = texture2D(s, t); }";
    GLuint prog = glCreateProgram();
    GLuint v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(v, 1, &vs, NULL);
    glCompileShader(v);
    glShaderSource(f, 1, &fs, NULL);
    glCompileShader(f);
    glAttachShader(prog, v);
    glAttachShader(prog, f);
    glBindAttribLocation(prog, 0, "p");
    glLinkProgram(prog);
    glUseProgram(prog);
    const GLfloat q[] = {-1, -1, 1, -1, -1, 1, 1, 1};
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, q);
    glEnableVertexAttribArray(0);
    glViewport(0, 0, W, H);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    uint32_t* rb = malloc((size_t)W * H * 4);
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rb);
    int bad = 0, first = -1;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            if (rb[y * W + x] != pat(x, y) && bad++ == 0)
                first = y * W + x;
    printf("read (CPU->GPU sample): %d bad px", bad);
    if (bad)
        printf(", first at x=%d y=%d got %08x want %08x; (5,3) got %08x", first % W, first / W, rb[first],
               pat(first % W, first / W), rb[3 * W + 5]);
    printf("\n");

    // write test: glTexSubImage2D then CPU read
    uint32_t* src = malloc((size_t)W * H * 4);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            src[y * W + x] = pat(x + 7, y + 3);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, src);
    glFinish();
    AHardwareBuffer_lock(ahb, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, -1, NULL, (void**)&p);
    bad = 0, first = -1;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            if (((uint32_t*)(p + (size_t)y * desc.stride * 4))[x] != pat(x + 7, y + 3) && bad++ == 0)
                first = y * W + x;
    printf("write (glTexSubImage->CPU): %d bad px", bad);
    if (bad)
        printf(", first at x=%d y=%d got %08x want %08x", first % W, first / W,
               ((uint32_t*)(p + (size_t)(first / W) * desc.stride * 4))[first % W], pat(first % W + 7, first / W + 3));
    printf("\n");
    AHardwareBuffer_unlock(ahb, NULL);

    // write then GPU read back (both on the GPU)
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rb);
    bad = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            bad += rb[y * W + x] != pat(x + 7, y + 3);
    printf("write+sample (GPU only): %d bad px\n", bad);
    return 0;
}
