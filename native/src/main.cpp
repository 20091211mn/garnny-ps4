#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>
#include <pthread.h>
#include <string>
#include <vector>
#include <atomic>
#include <orbis/libkernel.h>
#include <orbis/Pigletv2VSH.h>
#include <orbis/SystemService.h>
#include <orbis/Sysmodule.h>
#include <orbis/Pad.h>
#include <orbis/UserService.h>
#include <orbis/AudioOut.h>

#define OUT_W 1920
#define OUT_H 1080
#define LOG_FILE "/data/granny_log.txt"

static void glog(const char* fmt, ...) {
    FILE* fp = fopen(LOG_FILE, "a"); if (!fp) return;
    va_list a; va_start(a, fmt); vfprintf(fp, fmt, a); va_end(a);
    fputc('\n', fp); fclose(fp);
}

struct NikShader { char* ident; unsigned char hash[16]; uint64_t len; unsigned char* code; };
extern "C" NikShader scePrecompiledShaderEntries[];
static bool fetchSh(const char* n, unsigned char*& p, uint64_t& l) {
    for (NikShader* e = scePrecompiledShaderEntries; e && e->ident; ++e)
        if (!strcmp(n, e->ident)) { p = e->code; l = e->len; return true; }
    return false;
}

static void m4id(float* m) { memset(m, 0, 64); m[0]=m[5]=m[10]=m[15]=1.f; }
static void m4mul(const float* a, const float* b, float* o) {
    float r[16];
    for (int c=0;c<4;c++) for (int row=0;row<4;row++)
        r[c*4+row] = a[0*4+row]*b[c*4+0]+a[1*4+row]*b[c*4+1]+a[2*4+row]*b[c*4+2]+a[3*4+row]*b[c*4+3];
    memcpy(o, r, 64);
}
static void m4persp(float* m, float fov, float asp, float zn, float zf) {
    float f = 1.f / tanf(fov * 0.5f); memset(m, 0, 64);
    m[0]=f/asp; m[5]=f; m[10]=(zf+zn)/(zn-zf); m[11]=-1.f; m[14]=(2.f*zf*zn)/(zn-zf);
}
static void m4rotY(float* m, float a) { m4id(m); float c=cosf(a),s=sinf(a); m[0]=c; m[2]=-s; m[8]=s; m[10]=c; }
static void m4rotX(float* m, float a) { m4id(m); float c=cosf(a),s=sinf(a); m[5]=c; m[6]=s; m[9]=-s; m[10]=c; }
static void m4trans(float* m, float x, float y, float z) { m4id(m); m[12]=x; m[13]=y; m[14]=z; }

// ---- Audio Mixer (SceAudioOut) ----
static std::atomic<int> gAudioMode{1};     // 0=silent, 1=menu, 2=ambient
static std::atomic<bool> gAudioOn{true};
static std::atomic<int> gSfxTrig{0};       // 1=step, 2=ui
static std::vector<int16_t> gMenuPcm, gAmbPcm, gStepPcm, gUiPcm;
static int gAudioPort = -1;

static void loadPcm(const char* path, std::vector<int16_t>& out) {
    FILE* fp = fopen(path, "rb");
    if (!fp) { glog("no pcm: %s", path); return; }
    fseek(fp, 0, SEEK_END); long sz = ftell(fp); fseek(fp, 0, SEEK_SET);
    if (sz <= 0) { fclose(fp); return; }
    out.resize(sz / 2); fread(out.data(), 2, out.size(), fp); fclose(fp);
    glog("loaded pcm %s samples=%zu", path, out.size());
}

static void* audioThread(void*) {
    if (gAudioPort < 0) return nullptr;
    int16_t buf[256 * 2];
    size_t posBg = 0, posSfx = 0;
    const std::vector<int16_t>* activeSfx = nullptr;
    int lastMode = -1;
    for (;;) {
        if (!gAudioOn.load()) {
            memset(buf, 0, sizeof(buf));
            sceAudioOutOutput(gAudioPort, buf);
            continue;
        }
        int mode = gAudioMode.load();
        if (mode != lastMode) { posBg = 0; lastMode = mode; }
        int trig = gSfxTrig.exchange(0);
        if (trig == 1 && !gStepPcm.empty()) { activeSfx = &gStepPcm; posSfx = 0; }
        else if (trig == 2 && !gUiPcm.empty()) { activeSfx = &gUiPcm; posSfx = 0; }

        const std::vector<int16_t>* bg = (mode == 1) ? &gMenuPcm : (mode == 2 ? &gAmbPcm : nullptr);
        for (int i = 0; i < 256 * 2; i++) {
            int32_t s = 0;
            if (bg && !bg->empty()) {
                if (posBg >= bg->size()) posBg = 0;
                s += ((*bg)[posBg++] * 3) / 4;
            }
            if (activeSfx && posSfx < activeSfx->size()) {
                s += (*activeSfx)[posSfx++];
                if (posSfx >= activeSfx->size()) activeSfx = nullptr;
            }
            if (s > 32767) s = 32767;
            if (s < -32768) s = -32768;
            buf[i] = (int16_t)s;
        }
        sceAudioOutOutput(gAudioPort, buf);
    }
    return nullptr;
}

// ---- Tiny 5x7 Bitmap Font for crisp native HUD & Menu ----
static const uint8_t* glyph5x7(char c) {
    static const uint8_t G[][7] = {
        {0,0,0,0,0,0,0}, // ' '
        {14,17,17,31,17,17,17}, // A
        {30,17,17,30,17,17,30}, // B
        {14,17,16,16,16,17,14}, // C
        {28,18,17,17,17,18,28}, // D
        {31,16,16,30,16,16,31}, // E
        {31,16,16,30,16,16,16}, // F
        {14,17,16,23,17,17,15}, // G
        {17,17,17,31,17,17,17}, // H
        {14,4,4,4,4,4,14},      // I
        {17,18,20,24,20,18,17}, // K
        {16,16,16,16,16,16,31}, // L
        {17,27,21,21,17,17,17}, // M
        {17,25,21,19,17,17,17}, // N
        {14,17,17,17,17,17,14}, // O
        {30,17,17,30,16,16,16}, // P
        {30,17,17,30,20,18,17}, // R
        {15,16,16,14,1,1,30},   // S
        {31,4,4,4,4,4,4},       // T
        {17,17,17,17,17,17,14}, // U
        {17,17,17,10,10,4,4},   // V
        {17,17,17,21,21,27,17}, // W
        {17,17,10,4,10,17,17},  // X
        {17,17,10,4,4,4,4},     // Y
        {16,8,4,2,4,8,16},      // '>'
        {0,4,0,0,0,4,0},        // ':'
        {0,4,4,31,4,4,0},       // '+'
        {4,12,4,4,4,4,14},      // '1'
        {14,17,1,6,8,16,31},    // '2'
        {14,17,1,6,1,17,14},    // '3'
        {2,6,10,18,31,2,2},     // '4'
        {31,16,30,1,1,17,14},   // '5'
        {14,17,19,21,25,17,14}, // '0'
        {1,2,4,8,16,0,0},       // '/'
    };
    const char* map = " ABCDEFGHIKLMNOPRSTUVWXY>:+123450/";
    if (c >= 'a' && c <= 'z') c -= 32;
    for (int i = 0; map[i]; i++) if (map[i] == c) return G[i];
    return G[0];
}

static const int UI_W = 256, UI_H = 144;
static uint8_t gUiBuf[UI_W * UI_H * 4];
static GLuint gUiTex = 0;

static void uiClear() { memset(gUiBuf, 0, sizeof(gUiBuf)); }
static void uiPx(int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (x < 0 || x >= UI_W || y < 0 || y >= UI_H) return;
    int idx = (y * UI_W + x) * 4;
    gUiBuf[idx]=r; gUiBuf[idx+1]=g; gUiBuf[idx+2]=b; gUiBuf[idx+3]=a;
}
static void uiRect(int x, int y, int w, int h, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    for (int j=0;j<h;j++) for (int i=0;i<w;i++) uiPx(x+i,y+j,r,g,b,a);
}
static void uiText(int x, int y, const char* s, int sc, uint8_t r, uint8_t g, uint8_t b, uint8_t a=255) {
    for (int i=0; s[i]; i++) {
        const uint8_t* gl = glyph5x7(s[i]);
        for (int row=0; row<7; row++) {
            for (int col=0; col<5; col++) {
                if (gl[row] & (1 << (4 - col)))
                    uiRect(x + i*6*sc + col*sc, y + row*sc, sc, sc, r, g, b, a);
            }
        }
    }
}
static void uiUpload() {
    glBindTexture(GL_TEXTURE_2D, gUiTex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, UI_W, UI_H, 0, GL_RGBA, GL_UNSIGNED_BYTE, gUiBuf);
}

// ---- Scene & Colliders ----
struct GpuMesh { GLuint vbo; int count; };
struct SceneInst { int32_t meshIdx; int32_t texIdx; float model[16]; };
struct AABB { float x0, y0, z0, x1, y1, z1; };

static EGLDisplay gD=EGL_NO_DISPLAY; static EGLSurface gS=EGL_NO_SURFACE; static EGLContext gC=EGL_NO_CONTEXT;
static GLuint gPg=0, gDefaultTex=0, gSplashTex=0, gQuadVBO=0;
static GLint uVP=-1, uM=-1, uSam=-1, aPos=-1, aTex=-1;
static int gPad=-1; static OrbisPadData gPd;
static std::vector<GLuint> gTex;
static std::vector<GpuMesh> gMeshes;
static std::vector<SceneInst> gInst;
static std::vector<AABB> gCols;
static float gSpawnX=0.f, gSpawnY=2.f, gSpawnZ=5.f;

static GLuint loadRawTex(const char* path, int w, int h) {
    FILE* fp = fopen(path, "rb");
    if (!fp) return 0;
    size_t nb = (size_t)w * h * 4; std::vector<uint8_t> buf(nb);
    if (fread(buf.data(), 1, nb, fp) != nb) { fclose(fp); return 0; }
    fclose(fp);
    GLuint id=0; glGenTextures(1,&id); glBindTexture(GL_TEXTURE_2D,id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,w,h,0,GL_RGBA,GL_UNSIGNED_BYTE,buf.data());
    return id;
}

static void loadColliders(const char* path) {
    FILE* fp = fopen(path, "rb"); if (!fp) { glog("no colliders"); return; }
    char mg[4]; uint32_t n=0;
    if (fread(mg,1,4,fp)!=4 || memcmp(mg,"GCOL",4)!=0) { fclose(fp); return; }
    fread(&n,4,1,fp); gCols.resize(n);
    fread(gCols.data(), sizeof(AABB), n, fp); fclose(fp);
    glog("loaded %u colliders", n);
}

static bool hitWall(float x, float y, float z, float rad) {
    for (size_t i=0; i<gCols.size(); i++) {
        const AABB& b = gCols[i];
        if (x+rad > b.x0 && x-rad < b.x1 &&
            y+0.2f > b.y0 && y-1.1f < b.y1 &&
            z+rad > b.z0 && z-rad < b.z1) {
            return true;
        }
    }
    return false;
}

static bool loadSceneBin(const char* path) {
    FILE* fp = fopen(path, "rb"); if (!fp) return false;
    char magic[4]; uint32_t nTex=0, nMesh=0, nInst=0;
    if (fread(magic,1,4,fp)!=4 || memcmp(magic,"GHSE",4)!=0) { fclose(fp); return false; }
    fread(&nTex,4,1,fp); fread(&nMesh,4,1,fp); fread(&nInst,4,1,fp);
    fread(&gSpawnX,4,1,fp); fread(&gSpawnY,4,1,fp); fread(&gSpawnZ,4,1,fp);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    gTex.resize(nTex, 0); std::vector<uint8_t> tbuf;
    for (uint32_t i=0; i<nTex; i++) {
        uint32_t tw=0, th=0; fread(&tw,4,1,fp); fread(&th,4,1,fp);
        size_t nb = (size_t)tw * th * 4; tbuf.resize(nb);
        if (fread(tbuf.data(),1,nb,fp) != nb) break;
        GLuint id=0; glGenTextures(1,&id); glBindTexture(GL_TEXTURE_2D,id);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_REPEAT);
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,(GLsizei)tw,(GLsizei)th,0,GL_RGBA,GL_UNSIGNED_BYTE,tbuf.data());
        gTex[i]=id;
    }
    gMeshes.resize(nMesh, {0,0}); std::vector<float> vbuf;
    for (uint32_t i=0; i<nMesh; i++) {
        uint32_t vc=0; fread(&vc,4,1,fp);
        size_t nf = (size_t)vc * 5; vbuf.resize(nf);
        if (fread(vbuf.data(),sizeof(float),nf,fp) != nf) break;
        GLuint vb=0; glGenBuffers(1,&vb);
        glBindBuffer(GL_ARRAY_BUFFER, vb);
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(nf*sizeof(float)), vbuf.data(), GL_STATIC_DRAW);
        gMeshes[i] = {vb, (int)vc};
    }
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    gInst.resize(nInst);
    for (uint32_t i=0; i<nInst; i++) {
        fread(&gInst[i].meshIdx,4,1,fp);
        fread(&gInst[i].texIdx,4,1,fp);
        fread(gInst[i].model,sizeof(float),16,fp);
    }
    fclose(fp);
    glog("scene ready: tex=%u mesh=%u inst=%u", nTex, nMesh, nInst);
    return nInst > 0;
}

static bool initPiglet() {
    int mret=0; const char* rw=sceKernelGetFsSandboxRandomWord();
    std::string pre=std::string("/")+(rw?rw:"")+"/common/lib/";
    if ((int)sceKernelLoadStartModule((pre+"libScePigletv2VSH.sprx").c_str(),0,NULL,0,NULL,&mret)<0) return false;
    if ((int)sceKernelLoadStartModule((pre+"libScePrecompiledShaders.sprx").c_str(),0,NULL,0,NULL,&mret)<0) return false;
    OrbisPglConfig c; memset(&c,0,sizeof(c)); c.size=sizeof(c);
    c.flags=ORBIS_PGL_FLAGS_USE_COMPOSITE_EXT|ORBIS_PGL_FLAGS_USE_FLEXIBLE_MEMORY|0x60; c.processOrder=1;
    c.systemSharedMemorySize=250*1024*1024; c.videoSharedMemorySize=512*1024*1024; c.maxMappedFlexibleMemory=170*1024*1024;
    c.drawCommandBufferSize=4*1024*1024; c.lcueResourceBufferSize=4*1024*1024;
    c.dbgPosCmd_0x40=OUT_W; c.dbgPosCmd_0x44=OUT_H; c.unk_0x5C=2;
    if (!scePigletSetConfigurationVSH(&c)) { glog("PigletSetConfig FAILED"); return false; }
    OrbisPglWindow w={0,OUT_W,OUT_H};
    EGLint at[]={EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_ALPHA_SIZE,8,EGL_DEPTH_SIZE,24,EGL_STENCIL_SIZE,0,EGL_SAMPLE_BUFFERS,0,EGL_SAMPLES,0,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES2_BIT,EGL_SURFACE_TYPE,EGL_WINDOW_BIT,EGL_NONE};
    const EGLint ca[]={EGL_CONTEXT_CLIENT_VERSION,2,EGL_NONE}; const EGLint wa[]={EGL_RENDER_BUFFER,EGL_BACK_BUFFER,EGL_NONE};
    gD=eglGetDisplay(EGL_DEFAULT_DISPLAY); EGLint maj=0,min=0,nc=0; EGLConfig cfg;
    if (gD==EGL_NO_DISPLAY||!eglInitialize(gD,&maj,&min)) return false;
    eglBindAPI(EGL_OPENGL_ES_API); eglSwapInterval(gD,0);
    const int ds[3]={24,16,0};
    for (int i=0;i<3&&gS==EGL_NO_SURFACE;i++){ at[9]=ds[i]; if(eglChooseConfig(gD,at,&cfg,1,&nc)&&nc>0) gS=eglCreateWindowSurface(gD,cfg,&w,wa); }
    if (gS==EGL_NO_SURFACE) return false;
    gC=eglCreateContext(gD,cfg,EGL_NO_CONTEXT,ca); if (gC==EGL_NO_CONTEXT) return false;
    eglMakeCurrent(gD,gS,gS,gC); glViewport(0,0,OUT_W,OUT_H);

    unsigned char *vp=nullptr, *fp=nullptr; uint64_t vl=0, fl=0;
    if (!fetchSh("trilithium/vpBasic.vert",vp,vl) || !fetchSh("trilithium/fpTexture.frag",fp,fl)) return false;
    GLuint vs=glCreateShader(GL_VERTEX_SHADER), fs=glCreateShader(GL_FRAGMENT_SHADER);
    gPg=glCreateProgram();
    glShaderBinary(1,&vs,0,vp,vl); glShaderBinary(1,&fs,0,fp,fl);
    glAttachShader(gPg,vs); glAttachShader(gPg,fs); glLinkProgram(gPg);
    GLint ok=0; glGetProgramiv(gPg,GL_LINK_STATUS,&ok);
    GLint nu=0; glGetProgramiv(gPg,GL_ACTIVE_UNIFORMS,&nu);
    for (int i=0;i<nu;i++){ char nm[64]; GLsizei l=0; GLint sz=0; GLenum ty=0; glGetActiveUniform(gPg,i,64,&l,&sz,&ty,nm); if(ty==0x8B5E) uSam=glGetUniformLocation(gPg,nm); }
    uVP=glGetUniformLocation(gPg,"uVPMatrix"); uM=glGetUniformLocation(gPg,"uMMatrix");
    aPos=glGetAttribLocation(gPg,"aPosition"); aTex=glGetAttribLocation(gPg,"aTextureCoord");
    if (!ok || uVP<0 || aPos<0 || aTex<0) return false;

    static const float quad[] = {
        -1.f,-1.f,0.f, 0.f,1.f,  1.f,-1.f,0.f, 1.f,1.f,  1.f, 1.f,0.f, 1.f,0.f,
        -1.f,-1.f,0.f, 0.f,1.f,  1.f, 1.f,0.f, 1.f,0.f, -1.f, 1.f,0.f, 0.f,0.f,
    };
    glGenBuffers(1, &gQuadVBO);
    glBindBuffer(GL_ARRAY_BUFFER, gQuadVBO);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    uint8_t defRgba[16] = {100,95,90,255, 100,95,90,255, 100,95,90,255, 100,95,90,255};
    glGenTextures(1,&gDefaultTex); glBindTexture(GL_TEXTURE_2D,gDefaultTex);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,2,2,0,GL_RGBA,GL_UNSIGNED_BYTE,defRgba);

    glGenTextures(1, &gUiTex); glBindTexture(GL_TEXTURE_2D, gUiTex);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);

    gSplashTex = loadRawTex("/app0/assets/splash.rgba", 1024, 512);
    loadSceneBin("/app0/assets/granny_scene.bin");
    loadColliders("/app0/assets/colliders.bin");
    return true;
}

static void drawQuad(GLuint tex, bool clearBg) {
    float I[16]; m4id(I);
    glDisable(GL_DEPTH_TEST);
    if (clearBg) { glClearColor(0.02f,0.01f,0.01f,1.f); glClear(GL_COLOR_BUFFER_BIT); }
    glUseProgram(gPg);
    glUniformMatrix4fv(uVP,1,GL_FALSE,I);
    if (uM>=0) glUniformMatrix4fv(uM,1,GL_FALSE,I);
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, tex ? tex : gDefaultTex);
    if (uSam>=0) glUniform1i(uSam,0);
    glBindBuffer(GL_ARRAY_BUFFER, gQuadVBO);
    glEnableVertexAttribArray(aPos); glEnableVertexAttribArray(aTex);
    glVertexAttribPointer(aPos,3,GL_FLOAT,GL_FALSE,5*sizeof(float),(const void*)0);
    glVertexAttribPointer(aTex,2,GL_FLOAT,GL_FALSE,5*sizeof(float),(const void*)(3*sizeof(float)));
    glDrawArrays(GL_TRIANGLES,0,6);
}

static void drawHouse3D(float cx, float cy, float cz, float yaw, float pitch, const float* P) {
    glEnable(GL_DEPTH_TEST);
    float T[16], RX[16], RY[16], V[16], VP[16];
    m4trans(T,-cx,-cy,-cz); m4rotX(RX,pitch); m4rotY(RY,yaw);
    m4mul(RX,RY,V); m4mul(V,T,V); m4mul(P,V,VP);
    glClearColor(0.02f, 0.02f, 0.03f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glUseProgram(gPg);
    glUniformMatrix4fv(uVP,1,GL_FALSE,VP);
    glActiveTexture(GL_TEXTURE0);
    if (uSam>=0) glUniform1i(uSam,0);
    glEnableVertexAttribArray(aPos); glEnableVertexAttribArray(aTex);
    GLuint lastTex = 0;
    for (size_t i=0; i<gInst.size(); i++) {
        const SceneInst& in = gInst[i];
        if (in.meshIdx < 0 || (size_t)in.meshIdx >= gMeshes.size()) continue;
        const GpuMesh& m = gMeshes[in.meshIdx];
        if (!m.vbo || m.count <= 0) continue;
        GLuint tex = (in.texIdx >= 0 && (size_t)in.texIdx < gTex.size() && gTex[in.texIdx]) ? gTex[in.texIdx] : gDefaultTex;
        if (tex != lastTex) { glBindTexture(GL_TEXTURE_2D, tex); lastTex = tex; }
        if (uM>=0) glUniformMatrix4fv(uM,1,GL_FALSE,in.model);
        glBindBuffer(GL_ARRAY_BUFFER, m.vbo);
        glVertexAttribPointer(aPos,3,GL_FLOAT,GL_FALSE,5*sizeof(float),(const void*)0);
        glVertexAttribPointer(aTex,2,GL_FLOAT,GL_FALSE,5*sizeof(float),(const void*)(3*sizeof(float)));
        glDrawArrays(GL_TRIANGLES,0,m.count);
    }
}

int main(void) {
    remove(LOG_FILE);
    glog("=== Granny PS4 v2 (3D Live Menu + HUD + Audio Mixer + Colliders) ===");
    if (!initPiglet()) { glog("init failed"); for(;;) sceKernelUsleep(100000); }
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_USER_SERVICE);
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_PAD);
    OrbisUserServiceInitializeParams up; up.priority=ORBIS_KERNEL_PRIO_FIFO_LOWEST; sceUserServiceInitialize(&up); scePadInit();
    OrbisUserServiceUserId uid=ORBIS_USER_SERVICE_USER_ID_SYSTEM; sceUserServiceGetInitialUser(&uid);
    gPad=scePadOpen(uid,ORBIS_PAD_PORT_TYPE_STANDARD,0,NULL);
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SYSTEM_SERVICE);
    sceSystemServiceHideSplashScreen();

    loadPcm("/app0/assets/menu.pcm", gMenuPcm);
    loadPcm("/app0/assets/ambient.pcm", gAmbPcm);
    loadPcm("/app0/assets/step.pcm", gStepPcm);
    loadPcm("/app0/assets/ui.pcm", gUiPcm);
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_AUDIOOUT);
    sceAudioOutInit();
    gAudioPort = sceAudioOutOpen(uid, ORBIS_AUDIO_OUT_PORT_TYPE_MAIN, 0, 256, 48000, ORBIS_AUDIO_OUT_PARAM_FORMAT_S16_STEREO);
    if (gAudioPort >= 0) { pthread_t ath; pthread_create(&ath, NULL, audioThread, NULL); }

    int state = gSplashTex ? 0 : 1; // 0=SPLASH, 1=LIVE 3D MENU, 2=PLAY
    int splashFr = 0, menuSel = 0, dayBanner = 0, stepTimer = 0;
    bool flyMode = false, uiDirty = true;
    float cx=gSpawnX, cy=gSpawnY, cz=gSpawnZ, yaw=0.f, pitch=0.f, vy=0.f, menuT=0.f;
    float P[16]; m4persp(P, 1.1f, (float)OUT_W/(float)OUT_H, 0.1f, 600.f);
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_CULL_FACE);

    uint32_t prevBtn = 0;
    for (;;) {
        memset(&gPd,0,sizeof(gPd));
        uint32_t b=0, edge=0;
        if (gPad>=0 && scePadReadState(gPad,&gPd)==0) { b=gPd.buttons; edge=b&~prevBtn; prevBtn=b; }

        if (state == 0) {
            gAudioMode.store(1);
            drawQuad(gSplashTex, true);
            if (++splashFr > 110 || (edge & ORBIS_PAD_BUTTON_CROSS)) { state = 1; uiDirty = true; }
        } else if (state == 1) {
            gAudioMode.store(1);
            menuT += 0.008f;
            float mx = gSpawnX + sinf(menuT) * 14.f;
            float mz = gSpawnZ + cosf(menuT) * 14.f;
            drawHouse3D(mx, gSpawnY + 3.f, mz, menuT + 3.14f, -0.15f, P);

            if (edge & ORBIS_PAD_BUTTON_UP)   { menuSel = (menuSel + 2) % 3; gSfxTrig.store(2); uiDirty = true; }
            if (edge & ORBIS_PAD_BUTTON_DOWN) { menuSel = (menuSel + 1) % 3; gSfxTrig.store(2); uiDirty = true; }
            if (edge & ORBIS_PAD_BUTTON_CROSS) {
                gSfxTrig.store(2);
                if (menuSel == 0) {
                    state = 2; gAudioMode.store(2); dayBanner = 160;
                    cx = gSpawnX; cy = gSpawnY; cz = gSpawnZ; yaw = 0.f; pitch = 0.f; vy = 0.f;
                    uiDirty = true;
                } else if (menuSel == 1) {
                    gAudioOn.store(!gAudioOn.load()); uiDirty = true;
                } else {
                    flyMode = !flyMode; uiDirty = true;
                }
            }
            if (uiDirty) {
                uiClear();
                uiRect(0, 0, UI_W, UI_H, 0, 0, 0, 120);
                uiText(22, 18, "GRANNY", 4, 210, 25, 25, 255);
                uiText(22, 56, menuSel==0 ? "> PLAY" : "  PLAY", 2, menuSel==0 ? 255:200, menuSel==0 ? 60:200, menuSel==0 ? 60:200);
                uiText(22, 78, menuSel==1 ? (gAudioOn.load() ? "> AUDIO: ON" : "> AUDIO: OFF") : (gAudioOn.load() ? "  AUDIO: ON" : "  AUDIO: OFF"), 2, 230,230,230);
                uiText(22, 100, menuSel==2 ? (flyMode ? "> MODE: FLY" : "> MODE: WALK") : (flyMode ? "  MODE: FLY" : "  MODE: WALK"), 2, 230,230,230);
                uiText(22, 126, "X: SELECT", 1, 180,180,180);
                uiUpload(); uiDirty = false;
            }
            drawQuad(gUiTex, false);
        } else {
            gAudioMode.store(2);
            float lx=((int)gPd.leftStick.x-128)/127.f, ly=((int)gPd.leftStick.y-128)/127.f;
            float rx=((int)gPd.rightStick.x-128)/127.f, ry=((int)gPd.rightStick.y-128)/127.f;
            if (fabsf(lx)<0.12f) lx=0; if (fabsf(ly)<0.12f) ly=0;
            if (fabsf(rx)<0.12f) rx=0; if (fabsf(ry)<0.12f) ry=0;
            yaw += rx*0.036f; pitch += ry*0.028f;
            if (pitch > 1.4f) pitch = 1.4f;
            if (pitch < -1.4f) pitch = -1.4f;

            if (edge & ORBIS_PAD_BUTTON_CIRCLE) { state = 1; uiDirty = true; }
            if (edge & ORBIS_PAD_BUTTON_R2) { flyMode = !flyMode; gSfxTrig.store(2); uiDirty = true; }

            float sy=sinf(yaw), cyaw=cosf(yaw);
            float spd = flyMode ? 0.55f : ((b & ORBIS_PAD_BUTTON_L1) ? 0.11f : 0.22f);
            float dx = (-ly * sy + lx * cyaw) * spd;
            float dz = ( ly * cyaw + lx * sy) * spd;
            if (flyMode) {
                cx += dx; cz += dz;
                if (b & ORBIS_PAD_BUTTON_R1) cy += spd;
                if (b & ORBIS_PAD_BUTTON_L1) cy -= spd;
            } else {
                if (!hitWall(cx + dx, cy, cz, 0.35f)) cx += dx;
                if (!hitWall(cx, cy, cz + dz, 0.35f)) cz += dz;
                if (edge & ORBIS_PAD_BUTTON_R1) vy = 0.25f;
                vy -= 0.015f; if (vy < -0.5f) vy = -0.5f;
                if (!hitWall(cx, cy + vy, cz, 0.3f)) cy += vy;
                else vy = 0.f;
                if (cy < -15.f) { cx=gSpawnX; cy=gSpawnY; cz=gSpawnZ; vy=0.f; }
                if (fabsf(lx) > 0.2f || fabsf(ly) > 0.2f) {
                    if (++stepTimer > 22) { gSfxTrig.store(1); stepTimer = 0; }
                }
            }
            if (edge & ORBIS_PAD_BUTTON_CROSS) { cx=gSpawnX; cy=gSpawnY; cz=gSpawnZ; vy=0.f; }

            float camY = (!flyMode && (b & ORBIS_PAD_BUTTON_L1)) ? (cy - 0.55f) : cy;
            drawHouse3D(cx, camY, cz, yaw, pitch, P);

            if (dayBanner > 0) dayBanner--;
            if (uiDirty || dayBanner == 1 || dayBanner == 159) {
                uiClear();
                if (dayBanner > 0) {
                    uiText(92, 58, "DAY 1", 3, 220, 30, 30, 255);
                } else {
                    uiPx(UI_W/2, UI_H/2, 255, 255, 255, 220);
                    uiPx(UI_W/2+1, UI_H/2, 255, 255, 255, 160);
                    uiPx(UI_W/2-1, UI_H/2, 255, 255, 255, 160);
                    uiPx(UI_W/2, UI_H/2+1, 255, 255, 255, 160);
                    uiPx(UI_W/2, UI_H/2-1, 255, 255, 255, 160);
                }
                uiText(6, 5, "DAY 1", 1, 220, 220, 220, 200);
                uiText(195, 5, flyMode ? "FLY" : "WALK", 1, 200, 200, 200, 180);
                uiUpload(); uiDirty = false;
            }
            drawQuad(gUiTex, false);
        }
        eglSwapBuffers(gD,gS);
    }
    return 0;
}
