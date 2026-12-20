#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>
#include <string>
#include <orbis/libkernel.h>
#include <orbis/Pigletv2VSH.h>
#include <orbis/SystemService.h>
#include <orbis/Sysmodule.h>
#include <orbis/Pad.h>
#include <orbis/UserService.h>
#include "granny_data.h"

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

static EGLDisplay gD=EGL_NO_DISPLAY; static EGLSurface gS=EGL_NO_SURFACE; static EGLContext gC=EGL_NO_CONTEXT;
static GLuint gPg=0, gTex=0, gVBO[16]={0};
static GLint uVP=-1, uM=-1, uSam=-1, aPos=-1, aTex=-1;
static int gPad=-1; static OrbisPadData gPd;

static bool initPiglet() {
    int mret=0; const char* rw=sceKernelGetFsSandboxRandomWord();
    std::string pre=std::string("/")+(rw?rw:"")+"/common/lib/";
    if ((int)sceKernelLoadStartModule((pre+"libScePigletv2VSH.sprx").c_str(),0,NULL,0,NULL,&mret)<0) return false;
    if ((int)sceKernelLoadStartModule((pre+"libScePrecompiledShaders.sprx").c_str(),0,NULL,0,NULL,&mret)<0) return false;
    OrbisPglConfig c; memset(&c,0,sizeof(c)); c.size=sizeof(c);
    c.flags=ORBIS_PGL_FLAGS_USE_COMPOSITE_EXT|ORBIS_PGL_FLAGS_USE_FLEXIBLE_MEMORY|0x60; c.processOrder=1;
    c.systemSharedMemorySize=250*1024*1024; c.videoSharedMemorySize=512*1024*1024; c.maxMappedFlexibleMemory=170*1024*1024;
    c.drawCommandBufferSize=1*1024*1024; c.lcueResourceBufferSize=1*1024*1024;
    c.dbgPosCmd_0x40=OUT_W; c.dbgPosCmd_0x44=OUT_H; c.unk_0x5C=2;
    if (!scePigletSetConfigurationVSH(&c)) return false;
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
    glog("3D shader link=%d uVP=%d uM=%d uSam=%d aPos=%d aTex=%d",(int)ok,uVP,uM,uSam,aPos,aTex);
    if (!ok || uVP<0 || aPos<0 || aTex<0) return false;

    glGenTextures(1,&gTex); glBindTexture(GL_TEXTURE_2D,gTex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_REPEAT);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,GR_TEX_W,GR_TEX_H,0,GL_RGBA,GL_UNSIGNED_BYTE,GR_TEX_RGBA);
    glog("texture uploaded err=0x%x", (unsigned)glGetError());

    int n = GR_MESH_COUNT < 16 ? GR_MESH_COUNT : 16;
    glGenBuffers(n, gVBO);
    for (int i=0; i<n; i++) {
        glBindBuffer(GL_ARRAY_BUFFER, gVBO[i]);
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)GR_MESHES[i].count * 5 * sizeof(float), GR_MESHES[i].data, GL_STATIC_DRAW);
        glog("VBO[%d] %s verts=%d err=0x%x", i, GR_MESHES[i].name, GR_MESHES[i].count, (unsigned)glGetError());
    }
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    return true;
}

int main(void) {
    remove(LOG_FILE);
    glog("=== Granny PS4 3D VBO Viewer (Meshes: %d) ===", GR_MESH_COUNT);
    if (!initPiglet()) { glog("init failed"); for(;;) sceKernelUsleep(100000); }
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_USER_SERVICE);
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_PAD);
    OrbisUserServiceInitializeParams up; up.priority=ORBIS_KERNEL_PRIO_FIFO_LOWEST; sceUserServiceInitialize(&up); scePadInit();
    OrbisUserServiceUserId uid=ORBIS_USER_SERVICE_USER_ID_SYSTEM; sceUserServiceGetInitialUser(&uid);
    gPad=scePadOpen(uid,ORBIS_PAD_PORT_TYPE_STANDARD,0,NULL);
    glog("pad=%d", gPad);
    glog("loading SYS_SERVICE"); sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SYSTEM_SERVICE); glog("hide splash"); sceSystemServiceHideSplashScreen(); glog("splash hidden");

    float cx=0.f, cy=0.f, cz=4.5f, yaw=0.f, pitch=0.f, spin=0.f;
    int cur=0, frames=0; uint32_t prevBtn=0;
    float P[16]; m4persp(P, 1.05f, (float)OUT_W/(float)OUT_H, 0.1f, 200.f);
    glEnable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE);

    for (;;) {
        memset(&gPd,0,sizeof(gPd)); int pr=(gPad>=0)?scePadReadState(gPad,&gPd):-1; if (frames==0) glog("padRead=%d",pr); if (pr==0) { if (gPd.buttons && gPd.buttons!=prevBtn) glog("btn=0x%x",(unsigned)gPd.buttons);
            float lx=((int)gPd.leftStick.x-128)/127.f, ly=((int)gPd.leftStick.y-128)/127.f;
            float rx=((int)gPd.rightStick.x-128)/127.f, ry=((int)gPd.rightStick.y-128)/127.f;
            if (fabsf(lx)<0.12f) lx=0; if (fabsf(ly)<0.12f) ly=0;
            if (fabsf(rx)<0.12f) rx=0; if (fabsf(ry)<0.12f) ry=0;
            yaw += rx*0.04f; pitch += ry*0.03f;
            cx += lx*0.08f; cz += ly*0.08f;
            uint32_t b=gPd.buttons, edge=b&~prevBtn; prevBtn=b;
            if ((edge & ORBIS_PAD_BUTTON_R1) && GR_MESH_COUNT>0) { cur=(cur+1)%GR_MESH_COUNT; glog("mesh %d: %s",cur,GR_MESHES[cur].name); }
            if ((edge & ORBIS_PAD_BUTTON_L1) && GR_MESH_COUNT>0) { cur=(cur+GR_MESH_COUNT-1)%GR_MESH_COUNT; glog("mesh %d: %s",cur,GR_MESHES[cur].name); }
            if (edge & ORBIS_PAD_BUTTON_CROSS) { cx=0; cy=0; cz=4.5f; yaw=0; pitch=0; }
        }
        spin += 0.01f;
        float T[16], RX[16], RY[16], V[16], VP[16], M[16];
        m4trans(T,-cx,-cy,-cz); m4rotX(RX,pitch); m4rotY(RY,yaw);
        m4mul(RX,RY,V); m4mul(V,T,V); m4mul(P,V,VP);
        m4rotY(M,spin);

        glClearColor(0.08f, 0.03f, 0.05f, 1.f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glUseProgram(gPg);
        glUniformMatrix4fv(uVP,1,GL_FALSE,VP);
        if (uM>=0) glUniformMatrix4fv(uM,1,GL_FALSE,M);
        glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,gTex);
        if (uSam>=0) glUniform1i(uSam,0);

        if (GR_MESH_COUNT > 0) {
            glBindBuffer(GL_ARRAY_BUFFER, gVBO[cur]);
            glEnableVertexAttribArray(aPos);
            glEnableVertexAttribArray(aTex);
            glVertexAttribPointer(aPos,3,GL_FLOAT,GL_FALSE,5*sizeof(float),(const void*)0);
            glVertexAttribPointer(aTex,2,GL_FLOAT,GL_FALSE,5*sizeof(float),(const void*)(3*sizeof(float)));
            if(frames==0) glog("calling glDrawArrays %d", GR_MESHES[cur].count); glDrawArrays(GL_TRIANGLES,0,GR_MESHES[cur].count); if(frames==0) glog("glDrawArrays returned");
        }
        if (frames < 3) glog("frame %d draw err=0x%x", frames, (unsigned)glGetError());
        EGLBoolean sr = eglSwapBuffers(gD,gS);
        if (frames < 3) glog("frame %d swap=%d err=0x%x", frames, (int)sr, (unsigned)eglGetError());
        frames++;
    }
    return 0;
}
