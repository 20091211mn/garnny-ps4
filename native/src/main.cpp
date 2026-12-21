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

// ---- Audio (SceAudioOut background thread) ----
static std::atomic<int> gAudioMode{0}; // 0=silent, 1=menu, 2=ambient
static std::vector<int16_t> gMenuPcm, gAmbPcm;

static void loadPcm(const char* path, std::vector<int16_t>& out) {
    FILE* fp = fopen(path, "rb");
    if (!fp) { glog("no pcm: %s", path); return; }
    fseek(fp, 0, SEEK_END); long sz = ftell(fp); fseek(fp, 0, SEEK_SET);
    if (sz <= 0) { fclose(fp); return; }
    out.resize(sz / 2);
    fread(out.data(), 2, out.size(), fp);
    fclose(fp);
    glog("loaded pcm %s samples=%zu", path, out.size());
}

static int gAudioPort = -1;
static void* audioThread(void*) {
    glog("audioThread started port=%d", gAudioPort);
    if (gAudioPort < 0) return nullptr;
    int port = gAudioPort;
    int16_t buf[256 * 2];
    size_t posMenu = 0, posAmb = 0;
    for (;;) {
        int mode = gAudioMode.load();
        const std::vector<int16_t>* src = (mode == 1) ? &gMenuPcm : (mode == 2 ? &gAmbPcm : nullptr);
        if (!src || src->empty()) {
            memset(buf, 0, sizeof(buf));
        } else {
            size_t& pos = (mode == 1) ? posMenu : posAmb;
            for (int i = 0; i < 256 * 2; i++) {
                if (pos >= src->size()) pos = 0;
                buf[i] = (*src)[pos++];
            }
        }
        sceAudioOutOutput(port, buf);
    }
    return nullptr;
}

// ---- Graphics ----
struct GpuMesh { GLuint vbo; int count; };
struct SceneInst { int32_t meshIdx; int32_t texIdx; float model[16]; };

static EGLDisplay gD=EGL_NO_DISPLAY; static EGLSurface gS=EGL_NO_SURFACE; static EGLContext gC=EGL_NO_CONTEXT;
static GLuint gPg=0, gDefaultTex=0, gSplashTex=0, gMenuTex=0, gQuadVBO=0;
static GLint uVP=-1, uM=-1, uSam=-1, aPos=-1, aTex=-1;
static int gPad=-1; static OrbisPadData gPd;
static std::vector<GLuint> gTex;
static std::vector<GpuMesh> gMeshes;
static std::vector<SceneInst> gInst;
static float gSpawnX=0.f, gSpawnY=2.f, gSpawnZ=5.f;

static GLuint loadRawTex(const char* path, int w, int h) {
    FILE* fp = fopen(path, "rb");
    if (!fp) { glog("no tex: %s", path); return 0; }
    size_t nb = (size_t)w * h * 4;
    std::vector<uint8_t> buf(nb);
    if (fread(buf.data(), 1, nb, fp) != nb) { fclose(fp); return 0; }
    fclose(fp);
    GLuint id=0; glGenTextures(1,&id); glBindTexture(GL_TEXTURE_2D,id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,w,h,0,GL_RGBA,GL_UNSIGNED_BYTE,buf.data());
    glog("loaded UI tex %s", path);
    return id;
}

static bool loadSceneBin(const char* path) {
    FILE* fp = fopen(path, "rb");
    if (!fp) { glog("cannot open %s", path); return false; }
    char magic[4]; uint32_t nTex=0, nMesh=0, nInst=0;
    if (fread(magic,1,4,fp)!=4 || memcmp(magic,"GHSE",4)!=0) { fclose(fp); return false; }
    fread(&nTex,4,1,fp); fread(&nMesh,4,1,fp); fread(&nInst,4,1,fp);
    fread(&gSpawnX,4,1,fp); fread(&gSpawnY,4,1,fp); fread(&gSpawnZ,4,1,fp);
    glog("scene: tex=%u mesh=%u inst=%u spawn=(%.2f,%.2f,%.2f)", nTex, nMesh, nInst, gSpawnX, gSpawnY, gSpawnZ);

    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    gTex.resize(nTex, 0);
    std::vector<uint8_t> tbuf;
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
    gMeshes.resize(nMesh, {0,0});
    std::vector<float> vbuf;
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
    if (!scePigletSetConfigurationVSH(&c)) { glog("PigletSetConfig FAILED!"); return false; }
    glog("PigletSetConfig OK");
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

    uint8_t defRgba[16] = {120,110,100,255, 120,110,100,255, 120,110,100,255, 120,110,100,255};
    glGenTextures(1,&gDefaultTex); glBindTexture(GL_TEXTURE_2D,gDefaultTex);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,2,2,0,GL_RGBA,GL_UNSIGNED_BYTE,defRgba);

    gSplashTex = loadRawTex("/app0/assets/splash.rgba", 1024, 512);
    gMenuTex   = loadRawTex("/app0/assets/menu.rgba",   1024, 512);
    loadSceneBin("/app0/assets/granny_scene.bin");
    return true;
}

static void drawFullscreenTex(GLuint tex) {
    float I[16]; m4id(I);
    glDisable(GL_DEPTH_TEST);
    glClearColor(0.12f, 0.02f, 0.03f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT);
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

int main(void) {
    remove(LOG_FILE);
    glog("=== Granny PS4 Full (Splash + Menu + Audio + HD House) ===");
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
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_AUDIOOUT);
    int arc = sceAudioOutInit();
    gAudioPort = sceAudioOutOpen(uid, ORBIS_AUDIO_OUT_PORT_TYPE_MAIN, 0, 256, 48000, ORBIS_AUDIO_OUT_PARAM_FORMAT_S16_STEREO);
    glog("audio init=%d port=%d", arc, gAudioPort);
    if (gAudioPort >= 0) {
        pthread_t ath;
        int ptrc = pthread_create(&ath, NULL, audioThread, NULL);
        glog("audio pthread=%d", ptrc);
    }

    // 0 = SPLASH, 1 = MENU, 2 = PLAY
    int state = gSplashTex ? 0 : 1;
    int splashFrames = 0;
    gAudioMode.store(1);

    float cx=gSpawnX, cy=gSpawnY, cz=gSpawnZ, yaw=0.f, pitch=0.f;
    float P[16]; m4persp(P, 1.1f, (float)OUT_W/(float)OUT_H, 0.1f, 600.f);
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_CULL_FACE);

    uint32_t prevBtn=0; bool fast=false;
    for (;;) {
        memset(&gPd,0,sizeof(gPd));
        uint32_t b=0, edge=0;
        if (gPad>=0 && scePadReadState(gPad,&gPd)==0) { b=gPd.buttons; edge=b&~prevBtn; prevBtn=b; }

        if (state == 0) {
            drawFullscreenTex(gSplashTex);
            splashFrames++;
            if (splashFrames > 140 || (edge & ORBIS_PAD_BUTTON_CROSS)) state = 1;
        } else if (state == 1) {
            gAudioMode.store(1);
            drawFullscreenTex(gMenuTex);
            if (edge & (ORBIS_PAD_BUTTON_CROSS | ORBIS_PAD_BUTTON_OPTIONS)) {
                state = 2;
                gAudioMode.store(2);
                glog("enter house (PLAY)");
            }
        } else {
            float lx=((int)gPd.leftStick.x-128)/127.f, ly=((int)gPd.leftStick.y-128)/127.f;
            float rx=((int)gPd.rightStick.x-128)/127.f, ry=((int)gPd.rightStick.y-128)/127.f;
            if (fabsf(lx)<0.12f) lx=0; if (fabsf(ly)<0.12f) ly=0;
            if (fabsf(rx)<0.12f) rx=0; if (fabsf(ry)<0.12f) ry=0;
            yaw += rx*0.035f; pitch += ry*0.028f;
            if (pitch > 1.4f) pitch = 1.4f;
            if (pitch < -1.4f) pitch = -1.4f;
            if (edge & ORBIS_PAD_BUTTON_OPTIONS) fast = !fast;
            if (edge & ORBIS_PAD_BUTTON_CIRCLE) { state = 1; gAudioMode.store(1); }
            float spd = fast ? 0.65f : 0.22f;
            float sy=sinf(yaw), cyaw=cosf(yaw);
            cx += (-ly * sy + lx * cyaw) * spd;
            cz += ( ly * cyaw + lx * sy) * spd;
            if (b & ORBIS_PAD_BUTTON_R1) cy += spd;
            if (b & ORBIS_PAD_BUTTON_L1) cy -= spd;
            if (edge & ORBIS_PAD_BUTTON_CROSS) { cx=gSpawnX; cy=gSpawnY; cz=gSpawnZ; yaw=0; pitch=0; }

            glEnable(GL_DEPTH_TEST);
            float T[16], RX[16], RY[16], V[16], VP[16];
            m4trans(T,-cx,-cy,-cz); m4rotX(RX,pitch); m4rotY(RY,yaw);
            m4mul(RX,RY,V); m4mul(V,T,V); m4mul(P,V,VP);
            glClearColor(0.03f, 0.03f, 0.04f, 1.f);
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
        static int frLog=0; if(frLog<3){ glog("frame %d state=%d err=0x%x", frLog, state, (unsigned)glGetError()); frLog++; }
        eglSwapBuffers(gD,gS);
    }
    return 0;
}
