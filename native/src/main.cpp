#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <string>
#include <orbis/libkernel.h>
#include <orbis/Pigletv2VSH.h>
#include <orbis/SystemService.h>
#include <orbis/Sysmodule.h>
#include <orbis/Pad.h>
#include <orbis/UserService.h>

#define OUT_W 1920
#define OUT_H 1080
#define LOG_FILE "/data/granny_log.txt"

static void glog(const char* fmt, ...) {
    FILE* fp = fopen(LOG_FILE, "a");
    if (!fp) return;
    va_list a; va_start(a, fmt); vfprintf(fp, fmt, a); va_end(a);
    fputc('\n', fp); fclose(fp);
}

struct NikShader { char* ident; unsigned char hash[16]; uint64_t len; unsigned char* code; };
extern "C" NikShader scePrecompiledShaderEntries[];

static EGLDisplay gD = EGL_NO_DISPLAY;
static EGLSurface gS = EGL_NO_SURFACE;
static EGLContext gC = EGL_NO_CONTEXT;
static int gPad = -1;
static OrbisPadData gPd;

static void dumpShaders() {
    FILE* fp = fopen("/data/granny_shaders.txt", "w");
    int n = 0;
    for (NikShader* e = scePrecompiledShaderEntries; e && e->ident; ++e) {
        n++;
        if (fp) fprintf(fp, "%s %llu\n", e->ident, (unsigned long long)e->len);
    }
    if (fp) fclose(fp);
    glog("precompiled shaders: %d", n);
}

static bool initPiglet() {
    int mret = 0;
    const char* rw = sceKernelGetFsSandboxRandomWord();
    glog("sandbox word: %s", rw ? rw : "(null)");
    std::string pre = std::string("/") + (rw ? rw : "") + "/common/lib/";

    int pg = (int)sceKernelLoadStartModule((pre + "libScePigletv2VSH.sprx").c_str(), 0, NULL, 0, NULL, &mret);
    glog("piglet load: %d (0x%x)", pg, (unsigned)pg);
    if (pg < 0) return false;

    int pc = (int)sceKernelLoadStartModule((pre + "libScePrecompiledShaders.sprx").c_str(), 0, NULL, 0, NULL, &mret);
    glog("shaders load: %d (0x%x)", pc, (unsigned)pc);
    if (pc < 0) return false;

    OrbisPglConfig c;
    memset(&c, 0, sizeof(c));
    c.size = sizeof(c);
    c.flags = ORBIS_PGL_FLAGS_USE_COMPOSITE_EXT | ORBIS_PGL_FLAGS_USE_FLEXIBLE_MEMORY | 0x60;
    c.processOrder = 1;
    c.systemSharedMemorySize = 250 * 1024 * 1024;
    c.videoSharedMemorySize = 512 * 1024 * 1024;
    c.maxMappedFlexibleMemory = 170 * 1024 * 1024;
    c.drawCommandBufferSize = 1 * 1024 * 1024;
    c.lcueResourceBufferSize = 1 * 1024 * 1024;
    c.dbgPosCmd_0x40 = OUT_W;
    c.dbgPosCmd_0x44 = OUT_H;
    c.unk_0x5C = 2;

    if (!scePigletSetConfigurationVSH(&c)) {
        glog("piglet config fail");
        return false;
    }
    glog("piglet config ok");

    OrbisPglWindow w = { 0, (khronos_uint32_t)OUT_W, (khronos_uint32_t)OUT_H };
    EGLint at[] = {
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_DEPTH_SIZE, 24, EGL_STENCIL_SIZE, 0,
        EGL_SAMPLE_BUFFERS, 0, EGL_SAMPLES, 0,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_NONE
    };
    const EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    const EGLint wa[] = { EGL_RENDER_BUFFER, EGL_BACK_BUFFER, EGL_NONE };

    gD = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint maj = 0, min = 0, nc = 0;
    if (gD == EGL_NO_DISPLAY || !eglInitialize(gD, &maj, &min)) {
        glog("egl init fail 0x%x", (unsigned)eglGetError());
        return false;
    }
    glog("egl init %d.%d", maj, min);
    eglBindAPI(EGL_OPENGL_ES_API);
    eglSwapInterval(gD, 1);

    EGLConfig cfg;
    const int ds[3] = { 24, 16, 0 };
    for (int i = 0; i < 3 && gS == EGL_NO_SURFACE; i++) {
        at[9] = ds[i];
        if (!eglChooseConfig(gD, at, &cfg, 1, &nc) || nc < 1) {
            glog("choose cfg fail depth %d", ds[i]);
            continue;
        }
        gS = eglCreateWindowSurface(gD, cfg, &w, wa);
        glog("surface depth %d => %p err 0x%x", ds[i], gS, (unsigned)eglGetError());
    }
    if (gS == EGL_NO_SURFACE) return false;

    gC = eglCreateContext(gD, cfg, EGL_NO_CONTEXT, ca);
    glog("context => %p err 0x%x", gC, (unsigned)eglGetError());
    if (gC == EGL_NO_CONTEXT) return false;

    eglMakeCurrent(gD, gS, gS, gC);
    glViewport(0, 0, OUT_W, OUT_H);
    glog("GL ready: %s", (const char*)glGetString(GL_VERSION));
    return true;
}

int main(void) {
    remove(LOG_FILE);
    glog("=== Granny PS4 Boot Start ===");
    int ok = initPiglet() ? 1 : 0;
    glog("initPiglet => %d", ok);
    if (ok) dumpShaders();

    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_USER_SERVICE);
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_PAD);
    sceUserServiceInitialize(NULL);
    scePadInit();
    OrbisUserServiceUserId uid = ORBIS_USER_SERVICE_USER_ID_SYSTEM;
    sceUserServiceGetInitialUser(&uid);
    gPad = scePadOpen(uid, ORBIS_PAD_PORT_TYPE_STANDARD, 0, NULL);
    glog("pad handle: %d", gPad);

    sceSystemServiceHideSplashScreen();
    if (!ok) {
        glog("holding alive after Piglet fail");
        for (;;) sceKernelUsleep(100000);
    }

    float r = 0.12f, g = 0.02f, b = 0.02f;
    for (;;) {
        if (gPad >= 0 && scePadReadState(gPad, &gPd) == 0) {
            float lx = ((int)gPd.leftStick.x - 128) / 127.0f;
            float ly = ((int)gPd.leftStick.y - 128) / 127.0f;
            r = 0.06f + 0.30f * (lx * 0.5f + 0.5f);
            b = 0.04f + 0.25f * (ly * 0.5f + 0.5f);
        }
        glClearColor(r, g, b, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        eglSwapBuffers(gD, gS);
    }
    return 0;
}
