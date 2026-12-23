#include <windows.h>
#include <stdio.h>
#include <string.h>

typedef void *EGLDisplay, *EGLConfig, *EGLSurface, *EGLContext;
typedef int EGLint;
typedef unsigned EGLBoolean;
#define EGL_NONE 0x3038
#define EGL_SUCCESS 0x3000
#define EGL_RED_SIZE 0x3024
#define EGL_GREEN_SIZE 0x3023
#define EGL_BLUE_SIZE 0x3022
#define EGL_ALPHA_SIZE 0x3021
#define EGL_SURFACE_TYPE 0x3033
#define EGL_PBUFFER_BIT 0x0001
#define EGL_RENDERABLE_TYPE 0x3040
#define EGL_OPENGL_ES2_BIT 0x0004
#define EGL_OPENGL_ES3_BIT 0x0040
#define EGL_WIDTH 0x3057
#define EGL_HEIGHT 0x3056
#define EGL_CONTEXT_MAJOR_VERSION 0x3098
#define EGL_CONTEXT_MINOR_VERSION 0x30FB
#define EGL_PLATFORM_ANGLE_ANGLE 0x3202
#define EGL_PLATFORM_ANGLE_TYPE_ANGLE 0x3203
#define EGL_PLATFORM_ANGLE_TYPE_VULKAN_ANGLE 0x3450
#define EGL_FEATURE_OVERRIDES_DISABLED_ANGLE 0x3467
#define EGL_VENDOR 0x3053
#define EGL_VERSION 0x3054
#define EGL_EXTENSIONS 0x3055

#define GL_COLOR_BUFFER_BIT 0x4000
#define GL_VENDOR 0x1F00
#define GL_RENDERER 0x1F01
#define GL_VERSION 0x1F02
#define GL_SHADING_LANGUAGE_VERSION 0x8B8C
#define GL_RGBA 0x1908
#define GL_UNSIGNED_BYTE 0x1401
#define GL_TRIANGLES 0x0004
#define GL_FLOAT 0x1406
#define GL_ARRAY_BUFFER 0x8892
#define GL_STATIC_DRAW 0x88E4
#define GL_VERTEX_SHADER 0x8B31
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_MAX_VERTEX_OUTPUT_COMPONENTS 0x9122
#define GL_MAX_VARYING_VECTORS 0x8DFC

static HMODULE egl, gles;
#define E(r, n, a) typedef r (WINAPI *PF_##n) a; static PF_##n n;
E(EGLDisplay, eglGetPlatformDisplayEXT, (EGLint, void *, const EGLint *))
E(EGLBoolean, eglInitialize, (EGLDisplay, EGLint *, EGLint *))
E(EGLBoolean, eglChooseConfig, (EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *))
E(EGLSurface, eglCreatePbufferSurface, (EGLDisplay, EGLConfig, const EGLint *))
E(EGLContext, eglCreateContext, (EGLDisplay, EGLConfig, EGLContext, const EGLint *))
E(EGLBoolean, eglMakeCurrent, (EGLDisplay, EGLSurface, EGLSurface, EGLContext))
E(EGLint, eglGetError, (void))
E(const char *, eglQueryString, (EGLDisplay, EGLint))
E(void *, eglGetProcAddress, (const char *))
E(const unsigned char *, glGetString, (unsigned))
E(unsigned, glGetError, (void))
E(void, glClearColor, (float, float, float, float))
E(void, glClear, (unsigned))
E(void, glReadPixels, (int, int, int, int, unsigned, unsigned, void *))
E(void, glFinish, (void))
E(void, glGetIntegerv, (unsigned, int *))
E(unsigned, glCreateShader, (unsigned))
E(void, glShaderSource, (unsigned, int, const char *const *, const int *))
E(void, glCompileShader, (unsigned))
E(void, glGetShaderiv, (unsigned, unsigned, int *))
E(void, glGetShaderInfoLog, (unsigned, int, int *, char *))
E(unsigned, glCreateProgram, (void))
E(void, glAttachShader, (unsigned, unsigned))
E(void, glLinkProgram, (unsigned))
E(void, glGetProgramiv, (unsigned, unsigned, int *))
E(void, glGetProgramInfoLog, (unsigned, int, int *, char *))
E(void, glUseProgram, (unsigned))
E(void, glGenBuffers, (int, unsigned *))
E(void, glBindBuffer, (unsigned, unsigned))
E(void, glBufferData, (unsigned, ptrdiff_t, const void *, unsigned))
E(void, glVertexAttribPointer, (unsigned, int, unsigned, unsigned char, int, const void *))
E(void, glEnableVertexAttribArray, (unsigned))
E(void, glDrawArrays, (unsigned, int, int))
E(void, glViewport, (int, int, int, int))

static void *sym(const char *n)
{
    void *p = GetProcAddress(egl, n);
    if (!p) p = GetProcAddress(gles, n);
    if (!p) { printf("missing %s\n", n); ExitProcess(2); }
    return p;
}
#define L(n) n = (PF_##n)sym(#n)

static unsigned shader(unsigned type, const char *src)
{
    unsigned s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    int ok = 0; glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[2048]; glGetShaderInfoLog(s, sizeof log, NULL, log); printf("shader compile failed: %s\n", log); }
    return s;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    const char *dir = "C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\100.0.1185.36";
    const char *off[16]; int noff = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-f") && i + 1 < argc && noff < 15) off[noff++] = argv[++i];
        else dir = argv[i];
    }
    off[noff] = NULL;
    SetDllDirectoryA(dir);
    char p[MAX_PATH];
    snprintf(p, sizeof p, "%s\\libEGL.dll", dir); egl = LoadLibraryA(p);
    snprintf(p, sizeof p, "%s\\libGLESv2.dll", dir); gles = LoadLibraryA(p);
    if (!egl || !gles) { printf("cannot load ANGLE from %s (%lu)\n", dir, GetLastError()); return 1; }
    L(eglGetPlatformDisplayEXT); L(eglInitialize); L(eglChooseConfig); L(eglCreatePbufferSurface);
    L(eglCreateContext); L(eglMakeCurrent); L(eglGetError); L(eglQueryString); L(eglGetProcAddress);
    L(glGetString); L(glGetError); L(glClearColor); L(glClear); L(glReadPixels); L(glFinish); L(glGetIntegerv);
    L(glCreateShader); L(glShaderSource); L(glCompileShader); L(glGetShaderiv); L(glGetShaderInfoLog);
    L(glCreateProgram); L(glAttachShader); L(glLinkProgram); L(glGetProgramiv); L(glGetProgramInfoLog);
    L(glUseProgram); L(glGenBuffers); L(glBindBuffer); L(glBufferData); L(glVertexAttribPointer);
    L(glEnableVertexAttribArray); L(glDrawArrays); L(glViewport);

    intptr_t dai[8] = { EGL_PLATFORM_ANGLE_TYPE_ANGLE, EGL_PLATFORM_ANGLE_TYPE_VULKAN_ANGLE, EGL_NONE };
    if (noff) { dai[2] = EGL_FEATURE_OVERRIDES_DISABLED_ANGLE; dai[3] = (intptr_t)off; dai[4] = EGL_NONE; }
    typedef EGLDisplay (WINAPI *PF_gpd)(unsigned, void *, const intptr_t *);
    PF_gpd gpd = (PF_gpd)GetProcAddress(egl, "eglGetPlatformDisplay");
    EGLDisplay d = gpd ? gpd(EGL_PLATFORM_ANGLE_ANGLE, NULL, dai) : NULL;
    EGLint maj, min;
    if (!d || !eglInitialize(d, &maj, &min)) { printf("eglInitialize failed 0x%x\n", eglGetError()); return 1; }
    printf("EGL %d.%d %s / %s\n", maj, min, eglQueryString(d, EGL_VENDOR), eglQueryString(d, EGL_VERSION));
    if (noff) { printf("disabled features:"); for (int i = 0; i < noff; i++) printf(" %s", off[i]); printf("\n"); }

    EGLint ca[] = { EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
                    EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE };
    EGLConfig cfg; EGLint n = 0;
    if (!eglChooseConfig(d, ca, &cfg, 1, &n) || !n) { printf("no config 0x%x\n", eglGetError()); return 1; }
    EGLint sa[] = { EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_NONE };
    EGLSurface s = eglCreatePbufferSurface(d, cfg, sa);
    if (!s) { printf("pbuffer failed 0x%x\n", eglGetError()); return 1; }
    EGLContext c = NULL;
    for (int v = 3; v >= 2 && !c; v--) {
        EGLint xa[] = { EGL_CONTEXT_MAJOR_VERSION, v, EGL_CONTEXT_MINOR_VERSION, 0, EGL_NONE };
        c = eglCreateContext(d, cfg, NULL, xa);
        printf("ES %d.0 context: %s (0x%x)\n", v, c ? "ok" : "failed", eglGetError());
    }
    if (!c || !eglMakeCurrent(d, s, s, c)) { printf("make current failed 0x%x\n", eglGetError()); return 1; }
    printf("GL_VENDOR   %s\nGL_RENDERER %s\nGL_VERSION  %s\nGLSL        %s\n", glGetString(GL_VENDOR),
           glGetString(GL_RENDERER), glGetString(GL_VERSION), glGetString(GL_SHADING_LANGUAGE_VERSION));
    int vo = 0, vv = 0;
    glGetIntegerv(GL_MAX_VERTEX_OUTPUT_COMPONENTS, &vo); glGetError();
    glGetIntegerv(GL_MAX_VARYING_VECTORS, &vv);
    printf("max vertex output components %d, varying vectors %d\n", vo, vv);

    glViewport(0, 0, 64, 64);
    glClearColor(0.0f, 0.5f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    unsigned prog = glCreateProgram();
    glAttachShader(prog, shader(GL_VERTEX_SHADER, "attribute vec2 p; void main() { gl_Position = vec4(p, 0.0, 1.0); }"));
    glAttachShader(prog, shader(GL_FRAGMENT_SHADER, "precision mediump float; void main() { gl_FragColor = vec4(1.0, 0.25, 0.0, 1.0); }"));
    glLinkProgram(prog);
    int ok = 0; glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) { char log[2048]; glGetProgramInfoLog(prog, sizeof log, NULL, log); printf("link failed: %s\n", log); }
    glUseProgram(prog);
    static const float tri[] = { -1, -1, 1, -1, -1, 1 };
    unsigned vb; glGenBuffers(1, &vb); glBindBuffer(GL_ARRAY_BUFFER, vb);
    glBufferData(GL_ARRAY_BUFFER, sizeof tri, tri, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, 0, 0, 0); glEnableVertexAttribArray(0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    unsigned char px[64 * 64 * 4];
    glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glFinish();
    unsigned e = glGetError();
    const unsigned char *a = px + (4 * 64 + 4) * 4, *b = px + (60 * 64 + 60) * 4;
    printf("glError 0x%x\npixel (4,4)   %3d %3d %3d %3d  (want 255 64 0 255: triangle)\n"
           "pixel (60,60) %3d %3d %3d %3d  (want 0 128 255 255: clear colour)\n", e, a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3]);
    int good = a[0] > 240 && a[1] > 50 && a[1] < 80 && a[2] < 10 && b[1] > 110 && b[1] < 140 && b[2] > 240;
    printf("%s\n", good ? "RESULT: GL on Vulkan draws correctly" : "RESULT: wrong pixels");
    return good ? 0 : 3;
}
