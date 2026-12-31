#include <sys/stat.h>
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
#ifndef ORBIS_PAD_BUTTON_L3
#define ORBIS_PAD_BUTTON_L3 0x0002
#endif
#ifndef ORBIS_PAD_BUTTON_R3
#define ORBIS_PAD_BUTTON_R3 0x0004
#endif

static const char* assetPath(const char* appPath) {
    static char bufs[4][256];
    static int bi = 0;
    const char* prefix = "/app0/assets/";
    if (strncmp(appPath, prefix, 13) == 0) {
        char* buf = bufs[bi]; bi = (bi + 1) & 3;
        snprintf(buf, 256, "/data/granny/%s", appPath + 13);
        FILE* tf = fopen(buf, "rb");
        if (tf) { fclose(tf); return buf; }
    }
    return appPath;
}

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
static void m4rotZ(float* m, float a) { m4id(m); float c=cosf(a),s=sinf(a); m[0]=c; m[1]=s; m[4]=-s; m[5]=c; }
static void m4trans(float* m, float x, float y, float z) { m4id(m); m[12]=x; m[13]=y; m[14]=z; }

// ---- Audio Mixer (SceAudioOut) ----
static std::atomic<int> gAudioMode{1};
static std::atomic<bool> gAudioOn{true};
static std::atomic<int> gSfxTrig{0};
static std::vector<int16_t> gMenuPcm, gAmbPcm, gStepPcm, gUiPcm;
static int gAudioPort = -1;

static void loadPcm(const char* path, std::vector<int16_t>& out) {
    FILE* fp = fopen(path, "rb"); if (!fp) return;
    fseek(fp, 0, SEEK_END); long sz = ftell(fp); fseek(fp, 0, SEEK_SET);
    if (sz <= 0) { fclose(fp); return; }
    out.resize(sz / 2); fread(out.data(), 2, out.size(), fp); fclose(fp);
    glog("pcm %s samples=%zu", path, out.size());
}

static void* audioThread(void*) {
    if (gAudioPort < 0) return nullptr;
    int16_t buf[256 * 2]; size_t posBg = 0, posSfx = 0;
    const std::vector<int16_t>* activeSfx = nullptr; int lastMode = -1;
    for (;;) {
        if (!gAudioOn.load()) { memset(buf, 0, sizeof(buf)); sceAudioOutOutput(gAudioPort, buf); continue; }
        int mode = gAudioMode.load();
        if (mode != lastMode) { posBg = 0; lastMode = mode; }
        int trig = gSfxTrig.exchange(0);
        if (trig == 1 && !gStepPcm.empty()) { activeSfx = &gStepPcm; posSfx = 0; }
        else if (trig == 2 && !gUiPcm.empty()) { activeSfx = &gUiPcm; posSfx = 0; }
        const std::vector<int16_t>* bg = (mode == 1) ? &gMenuPcm : (mode == 2 ? &gAmbPcm : nullptr);
        for (int i = 0; i < 256 * 2; i++) {
            int32_t s = 0;
            if (bg && !bg->empty()) { if (posBg >= bg->size()) posBg = 0; s += ((*bg)[posBg++] * 3) / 4; }
            if (activeSfx && posSfx < activeSfx->size()) { s += (*activeSfx)[posSfx++]; if (posSfx >= activeSfx->size()) activeSfx = nullptr; }
            if (s > 32767) s = 32767; if (s < -32768) s = -32768;
            buf[i] = (int16_t)s;
        }
        sceAudioOutOutput(gAudioPort, buf);
    }
    return nullptr;
}

// ---- Scene, Doors & Colliders ----
struct GpuMesh { GLuint vbo; int count; };
struct SceneInst { int32_t meshIdx; int32_t texIdx; float model[16]; };
struct AABB { float x0, y0, z0, x1, y1, z1; };
struct DoorState {
    uint32_t instIdx;
    float baseModel[16];
    float angle;
    float target;
    float cx0, cy0, cz0;
    float x0, y0, z0, x1, y1, z1;
    bool isDrawer;
};
struct ColTri { float ax,ay,az, bx,by,bz, cx,cy,cz; };
struct InstCol {
    float x0,y0,z0,x1,y1,z1;
    uint32_t fStart, fCount, wStart, wCount;
    uint32_t instIdx;
};

static EGLDisplay gD=EGL_NO_DISPLAY; static EGLSurface gS=EGL_NO_SURFACE; static EGLContext gC=EGL_NO_CONTEXT;
static GLuint gPg=0, gDefaultTex=0, gSplashTex=0, gMenuTex[3]={0}, gDayTex=0, gQuadVBO=0, gDotVBO=0;
static GLint uVP=-1, uM=-1, uSam=-1, aPos=-1, aTex=-1;
static int gPad=-1; static OrbisPadData gPd;
static std::vector<GLuint> gTex;
static std::vector<GpuMesh> gMeshes;
static std::vector<SceneInst> gInst;
static std::vector<AABB> gCols;
static std::vector<DoorState> gDoors;
static std::vector<uint8_t> gInstIsOpenDoor;
static std::vector<uint8_t> gInstHidden;
static std::vector<ColTri> gFloorTris;
static std::vector<ColTri> gWallTris;
static std::vector<InstCol> gInstCols;

static float gSpawnX=0.f, gSpawnY=2.f, gSpawnZ=5.f;
static float gBedCamX=0.f, gBedCamY=2.f, gBedCamZ=5.f;
static float gGrannyX=0.f, gGrannyY=0.f, gGrannyZ=0.f;
static bool gHasBedCam = false;

static GLuint loadRawTex(const char* path, int w, int h) {
    FILE* fp = fopen(path, "rb"); if (!fp) { glog("no tex %s", path); return 0; }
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
    FILE* fp = fopen(path, "rb"); if (!fp) return;
    char mg[4]; uint32_t n=0;
    if (fread(mg,1,4,fp)!=4 || memcmp(mg,"GCOL",4)!=0) { fclose(fp); return; }
    fread(&n,4,1,fp); gCols.resize(n);
    fread(gCols.data(), sizeof(AABB), n, fp); fclose(fp);
    glog("colliders=%u", n);
}

static void buildMeshColliders(const std::vector<std::vector<float>>& meshVerts) {
    gFloorTris.clear(); gWallTris.clear(); gInstCols.clear();
    gInstCols.reserve(gInst.size());
    for (size_t k = 0; k < gInst.size(); k++) {
        const SceneInst& in = gInst[k];
        if (in.meshIdx < 0 || (size_t)in.meshIdx >= meshVerts.size()) continue;
        const std::vector<float>& vb = meshVerts[in.meshIdx];
        const float* m = in.model;
        size_t vc = vb.size() / 5;
        if (vc < 3) continue;
        InstCol ic;
        ic.x0=ic.y0=ic.z0=1e9f; ic.x1=ic.y1=ic.z1=-1e9f;
        ic.fStart=(uint32_t)gFloorTris.size(); ic.fCount=0;
        ic.wStart=(uint32_t)gWallTris.size();  ic.wCount=0;
        ic.instIdx=(uint32_t)k;
        for (size_t t = 0; t + 2 < vc; t += 3) {
            float p[3][3];
            for (int v = 0; v < 3; v++) {
                float x = vb[(t+v)*5+0], y = vb[(t+v)*5+1], z = vb[(t+v)*5+2];
                float wx = m[0]*x + m[4]*y + m[8]*z  + m[12];
                float wy = m[1]*x + m[5]*y + m[9]*z  + m[13];
                float wz = m[2]*x + m[6]*y + m[10]*z + m[14];
                p[v][0]=wx; p[v][1]=wy; p[v][2]=wz;
                if (wx<ic.x0) ic.x0=wx; if (wx>ic.x1) ic.x1=wx;
                if (wy<ic.y0) ic.y0=wy; if (wy>ic.y1) ic.y1=wy;
                if (wz<ic.z0) ic.z0=wz; if (wz>ic.z1) ic.z1=wz;
            }
            float ux=p[1][0]-p[0][0], uy=p[1][1]-p[0][1], uz=p[1][2]-p[0][2];
            float vx=p[2][0]-p[0][0], vy=p[2][1]-p[0][1], vz=p[2][2]-p[0][2];
            float nx=uy*vz-uz*vy, ny=uz*vx-ux*vz, nz=ux*vy-uy*vx;
            float len = sqrtf(nx*nx + ny*ny + nz*nz);
            if (len < 1e-5f) continue;
            float any = fabsf(ny) / len;
            ColTri ct = {p[0][0],p[0][1],p[0][2], p[1][0],p[1][1],p[1][2], p[2][0],p[2][1],p[2][2]};
            if (any > 0.50f) { gFloorTris.push_back(ct); ic.fCount++; }
            else if (any < 0.45f) { gWallTris.push_back(ct); ic.wCount++; }
        }
        for (size_t di = 0; di < gDoors.size(); di++) {
            if (gDoors[di].instIdx == (uint32_t)k) {
                gDoors[di].cx0 = (ic.x0 + ic.x1) * 0.5f;
                gDoors[di].cy0 = (ic.y0 + ic.y1) * 0.5f;
                gDoors[di].cz0 = (ic.z0 + ic.z1) * 0.5f;
                gDoors[di].x0 = ic.x0; gDoors[di].y0 = ic.y0; gDoors[di].z0 = ic.z0;
                gDoors[di].x1 = ic.x1; gDoors[di].y1 = ic.y1; gDoors[di].z1 = ic.z1;
            }
        }
        if (ic.fCount > 0 || ic.wCount > 0) gInstCols.push_back(ic);
    }
    glog("col_tris floor=%u wall=%u inst=%u spawn=(%.2f,%.2f,%.2f)",
         (unsigned)gFloorTris.size(), (unsigned)gWallTris.size(), (unsigned)gInstCols.size(),
         gSpawnX, gSpawnY, gSpawnZ);
}

static bool findFloorY(float x, float feetY, float z, float& outY) {
    bool found = false;
    float bestY = -1e9f;
    float maxY = feetY + 1.25f;
    float minY = feetY - 4.0f;
    for (size_t i = 0; i < gInstCols.size(); i++) {
        const InstCol& ic = gInstCols[i];
        if (!ic.fCount) continue;
        if (x < ic.x0-0.05f || x > ic.x1+0.05f || z < ic.z0-0.05f || z > ic.z1+0.05f) continue;
        if (ic.y0 > maxY || ic.y1 < minY) continue;
        for (uint32_t j = 0; j < ic.fCount; j++) {
            const ColTri& t = gFloorTris[ic.fStart + j];
            float v0x=t.cx-t.ax, v0z=t.cz-t.az;
            float v1x=t.bx-t.ax, v1z=t.bz-t.az;
            float v2x=x-t.ax,    v2z=z-t.az;
            float d00=v0x*v0x+v0z*v0z, d01=v0x*v1x+v0z*v1z, d11=v1x*v1x+v1z*v1z;
            float d20=v2x*v0x+v2z*v0z, d21=v2x*v1x+v2z*v1z;
            float denom = d00*d11 - d01*d01;
            if (fabsf(denom) < 1e-6f) continue;
            float inv = 1.0f / denom;
            float u = (d11*d20 - d01*d21) * inv;
            float v = (d00*d21 - d01*d20) * inv;
            if (u >= -0.02f && v >= -0.02f && (u + v) <= 1.02f) {
                float ty = t.ay + u*(t.cy-t.ay) + v*(t.by-t.ay);
                if (ty <= maxY && ty >= minY && ty > bestY) { bestY = ty; found = true; }
            }
        }
    }
    if (found) outY = bestY;
    return found;
}

static float segDistSq2D(float px, float pz, float ax, float az, float bx, float bz) {
    float vx=bx-ax, vz=bz-az;
    float l2=vx*vx+vz*vz;
    if (l2 < 1e-8f) { float dx=px-ax, dz=pz-az; return dx*dx+dz*dz; }
    float t=((px-ax)*vx+(pz-az)*vz)/l2;
    if (t<0.f) t=0.f; else if (t>1.f) t=1.f;
    float cx=ax+t*vx, cz=az+t*vz;
    float dx=px-cx, dz=pz-cz;
    return dx*dx+dz*dz;
}

static bool rayHitAABB(float ox, float oy, float oz, float dx, float dy, float dz,
                       float x0, float y0, float z0, float x1, float y1, float z1,
                       float maxT, float& outT) {
    float tmin = 0.0f, tmax = maxT;
    float p[3] = {ox, oy, oz}, d[3] = {dx, dy, dz};
    float b0[3] = {x0, y0, z0}, b1[3] = {x1, y1, z1};
    for (int i = 0; i < 3; i++) {
        if (fabsf(d[i]) < 1e-6f) {
            if (p[i] < b0[i] || p[i] > b1[i]) return false;
        } else {
            float inv = 1.0f / d[i];
            float t1 = (b0[i] - p[i]) * inv;
            float t2 = (b1[i] - p[i]) * inv;
            if (t1 > t2) { float tmp = t1; t1 = t2; t2 = tmp; }
            if (t1 > tmin) tmin = t1;
            if (t2 < tmax) tmax = t2;
            if (tmin > tmax) return false;
        }
    }
    outT = tmin;
    return true;
}

static int gLastHitInst = -1;
static bool nearAnyOpenDoor(float x, float feetY, float z) {
    for (size_t di = 0; di < gDoors.size(); di++) {
        const DoorState& d = gDoors[di];
        if (!(d.target > 0.5f || fabsf(d.angle) > 0.20f)) continue;
        float ddx = d.cx0 - x, ddz = d.cz0 - z, ddy = d.cy0 - (feetY + 2.0f);
        if (fabsf(ddy) < 3.6f && (ddx*ddx + ddz*ddz) < 3.6f * 3.6f) return true;
    }
    return false;
}

static bool hitWallTris(float x, float feetY, float z, float rad) {
    gLastHitInst = -1;
    float r2 = rad * rad;
    float yLo = feetY + 1.65f, yHi = feetY + 3.95f;
    float ySlice[2] = { feetY + 2.00f, feetY + 3.25f };
    bool inOpenDoorway = nearAnyOpenDoor(x, feetY, z);
    for (size_t i = 0; i < gInstCols.size(); i++) {
        const InstCol& ic = gInstCols[i];
        if (!ic.wCount) continue;
        // Skip collision immediately for any open door/drawer!
        if (ic.instIdx < gInstIsOpenDoor.size() && gInstIsOpenDoor[ic.instIdx]) continue;
        if (ic.instIdx < gInstHidden.size() && gInstHidden[ic.instIdx]) continue;
        // When walking through an OPEN doorway, skip small/thin child door meshes & frames (keep giant outer walls solid)
        if (inOpenDoorway) {
            float sx = ic.x1 - ic.x0, sz = ic.z1 - ic.z0;
            if (sx < 7.5f && sz < 7.5f) continue;
        }
        if (x+rad < ic.x0 || x-rad > ic.x1 || z+rad < ic.z0 || z-rad > ic.z1) continue;
        if (ic.y1 < yLo || ic.y0 > yHi) continue;
        for (uint32_t j = 0; j < ic.wCount; j++) {
            const ColTri& t = gWallTris[ic.wStart + j];
            float p[3][3] = {{t.ax,t.ay,t.az},{t.bx,t.by,t.bz},{t.cx,t.cy,t.cz}};
            for (int si = 0; si < 2; si++) {
                float ys = ySlice[si];
                float ix[2], iz[2]; int nc = 0;
                for (int e = 0; e < 3 && nc < 2; e++) {
                    int e2 = (e + 1) % 3;
                    float y1 = p[e][1], y2 = p[e2][1];
                    if ((y1 <= ys && y2 >= ys) || (y2 <= ys && y1 >= ys)) {
                        float dy = y2 - y1;
                        if (fabsf(dy) < 1e-6f) continue;
                        float s = (ys - y1) / dy;
                        ix[nc] = p[e][0] + s*(p[e2][0] - p[e][0]);
                        iz[nc] = p[e][2] + s*(p[e2][2] - p[e][2]);
                        nc++;
                    }
                }
                if (nc == 2 && segDistSq2D(x, z, ix[0], iz[0], ix[1], iz[1]) < r2) {
                    gLastHitInst = (int)ic.instIdx;
                    return true;
                }
            }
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
    uint32_t nHdTex = 0, nUhdTex = 0;
    for (uint32_t i=0; i<nTex; i++) {
        uint32_t tw=0, th=0; fread(&tw,4,1,fp); fread(&th,4,1,fp);
        if (tw >= 1024 || th >= 1024) nUhdTex++;
        else if (tw >= 512 || th >= 512) nHdTex++;
        size_t nb = (size_t)tw * th * 4; tbuf.resize(nb);
        if (fread(tbuf.data(),1,nb,fp) != nb) break;
        GLuint id=0; glGenTextures(1,&id); glBindTexture(GL_TEXTURE_2D,id);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_REPEAT);
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,(GLsizei)tw,(GLsizei)th,0,GL_RGBA,GL_UNSIGNED_BYTE,tbuf.data());
        glGenerateMipmap(GL_TEXTURE_2D);
        gTex[i]=id;
    }
    { std::vector<uint8_t>().swap(tbuf); }
    glog("TEX_LOADED total=%u hd512=%u hd1024=%u", nTex, nHdTex, nUhdTex);
    gMeshes.resize(nMesh, {0,0});
    std::vector<std::vector<float>> cpuMeshes(nMesh);
    for (uint32_t i=0; i<nMesh; i++) {
        uint32_t vc=0; fread(&vc,4,1,fp);
        size_t nf = (size_t)vc * 5; cpuMeshes[i].resize(nf);
        if (fread(cpuMeshes[i].data(),sizeof(float),nf,fp) != nf) break;
        GLuint vb=0; glGenBuffers(1,&vb);
        glBindBuffer(GL_ARRAY_BUFFER, vb);
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(nf*sizeof(float)), cpuMeshes[i].data(), GL_STATIC_DRAW);
        gMeshes[i] = {vb, (int)vc};
    }
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    gInst.resize(nInst);
    for (uint32_t i=0; i<nInst; i++) {
        fread(&gInst[i].meshIdx,4,1,fp);
        fread(&gInst[i].texIdx,4,1,fp);
        fread(gInst[i].model,sizeof(float),16,fp);
    }
    // Optional GEXT footer (real level3 BedCam1 + GrannyPos + Doors/Drawers)
    gDoors.clear();
    gInstIsOpenDoor.assign(nInst, 0);
    gInstHidden.assign(nInst, 0);
    gHasBedCam = false;
    char gmagic[4] = {0};
    if (fread(gmagic, 1, 4, fp) == 4 && memcmp(gmagic, "GEXT", 4) == 0) {
        fread(&gBedCamX, 4, 1, fp); fread(&gBedCamY, 4, 1, fp); fread(&gBedCamZ, 4, 1, fp);
        fread(&gGrannyX, 4, 1, fp); fread(&gGrannyY, 4, 1, fp); fread(&gGrannyZ, 4, 1, fp);
        uint32_t nd = 0; fread(&nd, 4, 1, fp);
        gHasBedCam = true;
        for (uint32_t i = 0; i < nd; i++) {
            uint32_t raw = 0; if (fread(&raw, 4, 1, fp) != 1) break;
            bool isDr = (raw & 0x80000000u) != 0;
            uint32_t ii = raw & 0x7FFFFFFFu;
            if (ii < gInst.size()) {
                DoorState ds;
                ds.instIdx = ii; ds.angle = 0.f; ds.target = 0.f; ds.isDrawer = isDr;
                ds.cx0 = gInst[ii].model[12]; ds.cy0 = gInst[ii].model[13]; ds.cz0 = gInst[ii].model[14];
                ds.x0 = ds.cx0 - 0.5f; ds.x1 = ds.cx0 + 0.5f;
                ds.y0 = ds.cy0 - 1.0f; ds.y1 = ds.cy0 + 1.0f;
                ds.z0 = ds.cz0 - 0.5f; ds.z1 = ds.cz0 + 0.5f;
                memcpy(ds.baseModel, gInst[ii].model, sizeof(float) * 16);
                gDoors.push_back(ds);
            }
        }
        glog("GEXT bedcam=(%.2f,%.2f,%.2f) granny=(%.2f,%.2f,%.2f) doors=%u",
             gBedCamX, gBedCamY, gBedCamZ, gGrannyX, gGrannyY, gGrannyZ, (unsigned)gDoors.size());
    }
    fclose(fp);
    buildMeshColliders(cpuMeshes);
    { std::vector<std::vector<float>>().swap(cpuMeshes); }
    glog("scene tex=%u mesh=%u inst=%u", nTex, nMesh, nInst);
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
    if (!scePigletSetConfigurationVSH(&c)) { glog("init: piglet cfg fail"); return false; }
    OrbisPglWindow w={0,OUT_W,OUT_H};
    EGLint at[]={EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_ALPHA_SIZE,8,EGL_DEPTH_SIZE,24,EGL_STENCIL_SIZE,0,EGL_SAMPLE_BUFFERS,0,EGL_SAMPLES,0,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES2_BIT,EGL_SURFACE_TYPE,EGL_WINDOW_BIT,EGL_NONE};
    const EGLint ca[]={EGL_CONTEXT_CLIENT_VERSION,2,EGL_NONE}; const EGLint wa[]={EGL_RENDER_BUFFER,EGL_BACK_BUFFER,EGL_NONE};
    gD=eglGetDisplay(EGL_DEFAULT_DISPLAY); EGLint maj=0,min=0,nc=0; EGLConfig cfg;
    if (gD==EGL_NO_DISPLAY||!eglInitialize(gD,&maj,&min)) { glog("init: eglInit fail"); return false; }
    eglBindAPI(EGL_OPENGL_ES_API); eglSwapInterval(gD,0);
    const int ds[3]={24,16,0};
    for (int i=0;i<3&&gS==EGL_NO_SURFACE;i++){ at[9]=ds[i]; if(eglChooseConfig(gD,at,&cfg,1,&nc)&&nc>0) gS=eglCreateWindowSurface(gD,cfg,&w,wa); }
    if (gS==EGL_NO_SURFACE) { glog("init: eglSurface fail"); return false; }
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

    static const float dot[] = {
        -0.004f,-0.007f,0.f, 0.5f,0.5f,  0.004f,-0.007f,0.f, 0.5f,0.5f,  0.004f,0.007f,0.f, 0.5f,0.5f,
        -0.004f,-0.007f,0.f, 0.5f,0.5f,  0.004f, 0.007f,0.f, 0.5f,0.5f, -0.004f,0.007f,0.f, 0.5f,0.5f,
    };
    glGenBuffers(1, &gDotVBO);
    glBindBuffer(GL_ARRAY_BUFFER, gDotVBO);
    glBufferData(GL_ARRAY_BUFFER, sizeof(dot), dot, GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    uint8_t defRgba[16] = {240,240,240,235, 240,240,240,235, 240,240,240,235, 240,240,240,235};
    glGenTextures(1,&gDefaultTex); glBindTexture(GL_TEXTURE_2D,gDefaultTex);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,2,2,0,GL_RGBA,GL_UNSIGNED_BYTE,defRgba);

    gSplashTex  = loadRawTex(assetPath("/app0/assets/splash.rgba"), 1024, 512);
    gMenuTex[0] = loadRawTex(assetPath("/app0/assets/menu_0.rgba"), 1024, 512);
    gMenuTex[1] = loadRawTex(assetPath("/app0/assets/menu_1.rgba"), 1024, 512);
    gMenuTex[2] = loadRawTex(assetPath("/app0/assets/menu_2.rgba"), 1024, 512);
    gDayTex     = loadRawTex(assetPath("/app0/assets/day1.rgba"),   1024, 512);
    loadSceneBin(assetPath("/app0/assets/granny_scene.bin"));
    loadColliders(assetPath("/app0/assets/colliders.bin"));
    return true;
}

static void drawQuadVBO(GLuint vbo, GLuint tex, bool clearBg) {
    float I[16]; m4id(I);
    glDisable(GL_DEPTH_TEST);
    if (clearBg) { glClearColor(0.02f,0.01f,0.01f,1.f); glClear(GL_COLOR_BUFFER_BIT); }
    glUseProgram(gPg);
    glUniformMatrix4fv(uVP,1,GL_FALSE,I);
    if (uM>=0) glUniformMatrix4fv(uM,1,GL_FALSE,I);
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, tex ? tex : gDefaultTex);
    if (uSam>=0) glUniform1i(uSam,0);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glEnableVertexAttribArray(aPos); glEnableVertexAttribArray(aTex);
    glVertexAttribPointer(aPos,3,GL_FLOAT,GL_FALSE,5*sizeof(float),(const void*)0);
    glVertexAttribPointer(aTex,2,GL_FLOAT,GL_FALSE,5*sizeof(float),(const void*)(3*sizeof(float)));
    glDrawArrays(GL_TRIANGLES,0,6);
}

static void drawHouse3D(float cx, float cy, float cz, float yaw, float pitch, const float* P) {
    glEnable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    float T[16], RX[16], RY[16], V[16], VP[16];
    m4trans(T,-cx,-cy,-cz); m4rotX(RX,pitch); m4rotY(RY,yaw);
    m4mul(RX,RY,V); m4mul(V,T,V); m4mul(P,V,VP);
    glClearColor(0.04f, 0.05f, 0.06f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glUseProgram(gPg);
    glUniformMatrix4fv(uVP,1,GL_FALSE,VP);
    glActiveTexture(GL_TEXTURE0);
    if (uSam>=0) glUniform1i(uSam,0);
    glEnableVertexAttribArray(aPos); glEnableVertexAttribArray(aTex);
    GLuint lastTex = 0;
    for (size_t i=0; i<gInst.size(); i++) {
        if (i < gInstHidden.size() && gInstHidden[i]) continue;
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
    mkdir("/data/granny", 0777);
    remove(LOG_FILE);
    glog("=== Granny PS4 (Build #62 - Mipmaps + Horiz Drawers + Granny Steer + Real WALL_BLOCK) ===");
    if (!initPiglet()) { glog("init failed"); for(;;) sceKernelUsleep(100000); }
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_USER_SERVICE);
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_PAD);
    OrbisUserServiceInitializeParams up; up.priority=ORBIS_KERNEL_PRIO_FIFO_LOWEST; sceUserServiceInitialize(&up); scePadInit();
    OrbisUserServiceUserId uid=ORBIS_USER_SERVICE_USER_ID_SYSTEM; sceUserServiceGetInitialUser(&uid);
    gPad=scePadOpen(uid,ORBIS_PAD_PORT_TYPE_STANDARD,0,NULL);
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SYSTEM_SERVICE);
    sceSystemServiceHideSplashScreen();

    loadPcm(assetPath("/app0/assets/menu.pcm"), gMenuPcm);
    loadPcm(assetPath("/app0/assets/ambient.pcm"), gAmbPcm);
    loadPcm(assetPath("/app0/assets/step.pcm"), gStepPcm);
    loadPcm(assetPath("/app0/assets/ui.pcm"), gUiPcm);
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_AUDIOOUT);
    sceAudioOutInit();
    gAudioPort = sceAudioOutOpen(uid, ORBIS_AUDIO_OUT_PORT_TYPE_MAIN, 0, 256, 48000, ORBIS_AUDIO_OUT_PARAM_FORMAT_S16_STEREO);
    if (gAudioPort >= 0) { pthread_t ath; pthread_create(&ath, NULL, audioThread, NULL); }

    int state = gSplashTex ? 0 : 1;
    int splashFr = 0, menuSel = 0, dayBanner = 0, stepTimer = 0, wakeTimer = 0;
    float walkBob = 0.f, eyeH = 4.6f;
    float cx=gSpawnX, cy=gSpawnY, cz=gSpawnZ, yaw=0.f, pitch=0.f, vy=0.f;
    float P[16]; m4persp(P, 1.1f, (float)OUT_W/(float)OUT_H, 0.1f, 600.f);

    // Real 3D Granny instance (injected last by pack_house.py, mesh_pid=800)
    // Real level3 patrol waypoints extracted from full_audit.txt
    static const float gPatrol[6][3] = {
        {-30.30f, 12.57f, 13.07f},
        {-18.68f, 12.57f,  1.07f},
        { -6.40f, 12.57f, 11.58f},
        {-32.47f, 20.35f, 11.58f},
        {-24.87f, 20.35f,  2.23f},
        {-14.70f,  6.53f,  9.05f}
    };
    int gPatrolIdx = 3;
    int gGrannyInst = (gInst.size() >= 2) ? (int)(gInst.size() - 1) : -1;
    float grX = gPatrol[4][0], grY = gPatrol[4][1], grZ = gPatrol[4][2], grYaw = 0.f, grBob = 0.f;
    int grStuck = 0, grLogCd = 0;
    float grBase[16];
    int gDay = 1;
    int caughtTimer = 0;
    bool gNoClip = false;
    bool gGrannyFrozen = false;
    float curFov = 1.10f;
    float shakePhase = 0.f;
    if (gGrannyInst >= 0) {
        memcpy(grBase, gInst[gGrannyInst].model, sizeof(float) * 16);
        glog("GRANNY_AI_INIT inst=%d start=(%.2f,%.2f,%.2f)", gGrannyInst, grX, grY, grZ);
    }

    uint32_t prevBtn = 0;
    for (;;) {
        memset(&gPd,0,sizeof(gPd));
        uint32_t b=0, edge=0;
        if (gPad>=0 && scePadReadState(gPad,&gPd)==0) { b=gPd.buttons; edge=b&~prevBtn; prevBtn=b; }

        if (state == 0) {
            gAudioMode.store(1);
            drawQuadVBO(gQuadVBO, gSplashTex, true);
            if (++splashFr > 110 || (edge & ORBIS_PAD_BUTTON_CROSS)) state = 1;
        } else if (state == 1) {
            gAudioMode.store(1);
            if (edge & ORBIS_PAD_BUTTON_UP)   { menuSel = (menuSel + 2) % 3; gSfxTrig.store(2); }
            if (edge & ORBIS_PAD_BUTTON_DOWN) { menuSel = (menuSel + 1) % 3; gSfxTrig.store(2); }
            if (edge & ORBIS_PAD_BUTTON_CROSS) {
                gSfxTrig.store(2);
                if (menuSel == 0) {
                    state = 2; gAudioMode.store(2); dayBanner = 190; wakeTimer = 150;
                    gDay = 1; caughtTimer = 0; gNoClip = false; gGrannyFrozen = false;
                    eyeH = 4.6f;
                    cx = gSpawnX; cy = gSpawnY; cz = gSpawnZ; yaw = 0.f; pitch = 0.f; vy = 0.f;
                    grX = gPatrol[4][0]; grY = gPatrol[4][1]; grZ = gPatrol[4][2]; gPatrolIdx = 3; grStuck = 0;
                } else if (menuSel == 1) {
                    gAudioOn.store(!gAudioOn.load());
                }
            }
            drawQuadVBO(gQuadVBO, gMenuTex[menuSel], true);
        } else {
            gAudioMode.store(2);
            float lx=((int)gPd.leftStick.x-128)/127.f, ly=((int)gPd.leftStick.y-128)/127.f;
            float rx=((int)gPd.rightStick.x-128)/127.f, ry=((int)gPd.rightStick.y-128)/127.f;
            if (fabsf(lx)<0.12f) lx=0; if (fabsf(ly)<0.12f) ly=0;
            if (fabsf(rx)<0.12f) rx=0; if (fabsf(ry)<0.12f) ry=0;
            yaw += rx*0.036f; pitch += ry*0.028f;
            if (pitch > 1.4f) pitch = 1.4f;
            if (pitch < -1.4f) pitch = -1.4f;
            if (edge & ORBIS_PAD_BUTTON_CIRCLE) state = 1;

            // Real R2 anti-stuck step forward (pass tight doorframes/props if ever snagged)
            if (wakeTimer <= 0 && (edge & ORBIS_PAD_BUTTON_R2)) {
                float nsy=sinf(yaw), ncy=cosf(yaw);
                cx += -nsy * 1.6f; cz += ncy * 1.6f;
                glog("R2_NUDGE pos=(%.2f,%.2f,%.2f)", cx, cy, cz);
                gSfxTrig.store(2);
            }
            if (wakeTimer <= 0 && (edge & ORBIS_PAD_BUTTON_R3)) {
                gNoClip = !gNoClip;
                glog("NOCLIP=%d pos=(%.2f,%.2f,%.2f)", gNoClip ? 1 : 0, cx, cy, cz);
                gSfxTrig.store(2);
            }
            if (wakeTimer <= 0 && (edge & ORBIS_PAD_BUTTON_L3)) {
                gGrannyFrozen = !gGrannyFrozen;
                glog("GRANNY_FREEZE=%d", gGrannyFrozen ? 1 : 0);
                gSfxTrig.store(2);
            }

            // Exact level3 FirstPersonCharacter speeds (6.0 walk / 4.0 strafe / 2.0 crouch / 8.5 sprint)
            float sy=sinf(yaw), cyaw=cosf(yaw);
            float fwdSpd = (b & ORBIS_PAD_BUTTON_L1) ? (2.0f/60.f) : ((b & ORBIS_PAD_BUTTON_L2) ? (8.5f/60.f) : (6.0f/60.f));
            float strSpd = (b & ORBIS_PAD_BUTTON_L1) ? (2.0f/60.f) : ((b & ORBIS_PAD_BUTTON_L2) ? (5.5f/60.f) : (4.0f/60.f));
            float dx = (-ly * sy * fwdSpd + lx * cyaw * strSpd);
            float dz = ( ly * cyaw * fwdSpd + lx * sy * strSpd);

            // Smooth crouch (4.6 standing <-> 1.7 crouch at speed 5.0/s)
            float targetH = (b & ORBIS_PAD_BUTTON_L1) ? 1.7f : 4.6f;
            eyeH += (targetH - eyeH) * (5.0f / 60.0f);
            float feetY = cy - eyeH;

            // Wall sliding collision (radius 0.28 so doorways feel wide & clean)
            if (gNoClip) {
                cx += dx; cz += dz;
            } else {
                static int blkLogCd = 0;
                if (blkLogCd > 0) blkLogCd--;
                bool bx = false, bz = false;
                if (!hitWallTris(cx + dx, feetY, cz, 0.12f)) cx += dx;
                else if (!hitWallTris(cx + dx * 0.5f, feetY, cz, 0.09f)) cx += dx * 0.4f;
                else bx = (fabsf(dx) > 0.01f);
                int hitX = gLastHitInst;
                if (!hitWallTris(cx, feetY, cz + dz, 0.12f)) cz += dz;
                else if (!hitWallTris(cx, feetY, cz + dz * 0.5f, 0.09f)) cz += dz * 0.4f;
                else bz = (fabsf(dz) > 0.01f);
                if ((bx || bz) && blkLogCd == 0) {
                    glog("WALL_BLOCK inst=%d pos=(%.2f,%.2f,%.2f)", (bx ? hitX : gLastHitInst), cx, cy, cz);
                    blkLogCd = 90;
                }
            }

            // Gravity & floor snapping
            float floorY = 0.f;
            if (findFloorY(cx, feetY, cz, floorY)) {
                if ((edge & ORBIS_PAD_BUTTON_R1) && fabsf(feetY - floorY) < 0.35f) vy = 0.36f;
                vy -= 0.022f; if (vy < -0.6f) vy = -0.6f;
                cy += vy;
                if (cy - eyeH <= floorY) { cy = floorY + eyeH; vy = 0.f; }
            } else {
                vy = 0.f;
                if (cy < gSpawnY - 6.0f) { cx=gSpawnX; cy=gSpawnY; cz=gSpawnZ; }
            }

            if (fabsf(lx) > 0.2f || fabsf(ly) > 0.2f) {
                int stepRate = (b & ORBIS_PAD_BUTTON_L2) ? 14 : ((b & ORBIS_PAD_BUTTON_L1) ? 34 : 22);
                if (++stepTimer > stepRate) { gSfxTrig.store(1); stepTimer = 0; }
            }
            if (wakeTimer <= 0 && (edge & ORBIS_PAD_BUTTON_OPTIONS)) {
                eyeH = 4.6f; cx=gSpawnX; cy=gSpawnY; cz=gSpawnZ; vy=0.f;
                gDay = 1; caughtTimer = 0; gNoClip = false; gGrannyFrozen = false;
                grX = gPatrol[4][0]; grY = gPatrol[4][1]; grZ = gPatrol[4][2]; gPatrolIdx = 3; grStuck = 0;
                for (size_t hi = 0; hi < gInstHidden.size(); hi++) gInstHidden[hi] = 0;
                glog("RESET_FULL_GAME_AND_OBSTACLES");
            }

            // Authentic local-space hinge rotation (matches Unity Animator curves from door_exact_angles.txt)
            // Upright doors swing around local Y; +-90deg X-tilted doors (Door1/4/11/16) swing around local Z.
            for (size_t di = 0; di < gDoors.size(); di++) {
                DoorState& ds = gDoors[di];
                float diff = ds.target - ds.angle;
                if (fabsf(diff) > 0.005f) {
                    ds.angle += diff * 0.18f;
                    const float* bm = ds.baseModel;
                    float* om = gInst[ds.instIdx].model;
                    if (ds.isDrawer) {
                        // Authentic DrawerInteract: pick horizontal local axis so drawers slide OUT, never UP
                        float slide = (ds.angle / 1.83f) * 1.65f;
                        float lenZ = sqrtf(bm[8]*bm[8] + bm[9]*bm[9] + bm[10]*bm[10]);
                        float lenY = sqrtf(bm[4]*bm[4] + bm[5]*bm[5] + bm[6]*bm[6]);
                        bool zVertical = (lenZ > 1e-4f) && (fabsf(bm[9]) / lenZ > 0.65f);
                        bool yVertical = (lenY > 1e-4f) && (fabsf(bm[5]) / lenY > 0.65f);
                        float tx = 0.f, ty = 0.f, tz = 0.f;
                        if (zVertical && !yVertical) ty = slide;
                        else if (!zVertical) tz = slide;
                        else tx = slide;
                        float T[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, tx,ty,tz,1 };
                        m4mul(bm, T, om);
                    } else {
                        float R[16];
                        float lenZ = sqrtf(bm[8]*bm[8] + bm[9]*bm[9] + bm[10]*bm[10]);
                        bool useLocalZ = (lenZ > 1e-4f) && (fabsf(bm[9]) / lenZ > 0.70f);
                        if (useLocalZ) m4rotZ(R, ds.angle);
                        else m4rotY(R, ds.angle);
                        m4mul(bm, R, om);
                    }
                }
                gInstIsOpenDoor[ds.instIdx] = (ds.target > 0.5f || fabsf(ds.angle) > 0.20f) ? 1 : 0;
            }

            // Door interaction: REAL camera Raycast against FULL door 3D AABB (aim anywhere on a door!)
            bool nearDoor = false;
            int nearestDoor = -1;
            {
                float cp = cosf(pitch);
                float rdx = -sinf(yaw) * cp, rdy = sinf(pitch), rdz = cosf(yaw) * cp;
                float bestT = 9.5f;
                float bestDist = 0.f;
                // Pass 1: exact raycast hitting ANY point of the door's full AABB (+0.25m pad for thin doors)
                for (size_t di = 0; di < gDoors.size(); di++) {
                    const DoorState& d = gDoors[di];
                    float tHit = 0.f;
                    if (rayHitAABB(cx, cy, cz, rdx, rdy, rdz,
                                   d.x0 - 0.25f, d.y0 - 0.25f, d.z0 - 0.25f,
                                   d.x1 + 0.25f, d.y1 + 0.25f, d.z1 + 0.25f,
                                   bestT, tHit)) {
                        bestT = tHit; bestDist = tHit; nearestDoor = (int)di; nearDoor = true;
                    }
                }
                // Pass 2: closest point on door AABB fallback (within 5.5m on same floor)
                if (nearestDoor < 0) {
                    float bestScore = 1e9f;
                    for (size_t di = 0; di < gDoors.size(); di++) {
                        const DoorState& d = gDoors[di];
                        float clx = (cx < d.x0) ? d.x0 : ((cx > d.x1) ? d.x1 : cx);
                        float cly = (cy < d.y0) ? d.y0 : ((cy > d.y1) ? d.y1 : cy);
                        float clz = (cz < d.z0) ? d.z0 : ((cz > d.z1) ? d.z1 : cz);
                        float ddx = clx - cx, ddy = cly - cy, ddz = clz - cz;
                        if (fabsf(ddy) > 3.2f) continue;
                        float d2 = ddx*ddx + ddy*ddy*1.5f + ddz*ddz;
                        if (d2 > 5.5f * 5.5f) continue;
                        float dist = sqrtf(d2);
                        float dot = (dist > 0.01f) ? (ddx*rdx + ddz*rdz) / dist : 1.0f;
                        float score = dist - dot * 2.5f;
                        if (dot > -0.15f && score < bestScore) {
                            bestScore = score; bestDist = dist; nearestDoor = (int)di; nearDoor = true;
                        }
                    }
                }
                if (wakeTimer <= 0 && (edge & ORBIS_PAD_BUTTON_CROSS) && nearestDoor >= 0) {
                    DoorState& nd = gDoors[nearestDoor];
                    nd.target = (nd.target > 0.5f) ? 0.f : 1.83f;
                    gInstIsOpenDoor[nd.instIdx] = (nd.target > 0.5f) ? 1 : 0;
                    glog("DOOR_TOGGLE idx=%d inst=%u dist=%.2f target=%.2f doorpos=(%.2f,%.2f,%.2f)",
                         nearestDoor, nd.instIdx, bestDist, nd.target, nd.cx0, nd.cy0, nd.cz0);
                    gSfxTrig.store(2);
                }
                if (wakeTimer <= 0 && (edge & ORBIS_PAD_BUTTON_SQUARE)) {
                    int opened = 0;
                    for (size_t di = 0; di < gDoors.size(); di++) {
                        const DoorState& d = gDoors[di];
                        float ddx = d.cx0 - cx, ddy = d.cy0 - (cy - 2.0f), ddz = d.cz0 - cz;
                        if (ddx*ddx + ddy*ddy*0.20f + ddz*ddz < 24.0f * 24.0f) {
                            gDoors[di].target = 1.83f;
                            gInstIsOpenDoor[d.instIdx] = 1;
                            opened++;
                        }
                    }
                    if (opened > 0) { glog("DOORS_OPEN_ALL opened=%d", opened); gSfxTrig.store(2); }
                }
                if (wakeTimer <= 0 && (edge & ORBIS_PAD_BUTTON_TRIANGLE)) {
                    float fdx = -sinf(yaw), fdz = cosf(yaw);
                    int bestInst = -1;
                    float bestScore = 1e9f;
                    float bestSx = 0.f, bestSy = 0.f, bestSz = 0.f;
                    for (size_t i = 0; i < gInstCols.size(); i++) {
                        const InstCol& ic = gInstCols[i];
                        if (!ic.wCount) continue;
                        if (ic.instIdx >= gInstHidden.size() || gInstHidden[ic.instIdx]) continue;
                        float sx = ic.x1 - ic.x0, sy = ic.y1 - ic.y0, sz = ic.z1 - ic.z0;
                        // Protect giant outer room/house shells so the whole house doesn't vanish
                        if (sx > 18.0f || sz > 18.0f) continue;
                        float mx = (ic.x0 + ic.x1) * 0.5f;
                        float my = (ic.y0 + ic.y1) * 0.5f;
                        float mz = (ic.z0 + ic.z1) * 0.5f;
                        float rx = mx - cx, ry = my - (cy - 2.0f), rz = mz - cz;
                        if (fabsf(ry) > 3.8f) continue;
                        float dist2 = rx*rx + ry*ry*1.2f + rz*rz;
                        if (dist2 > 9.0f * 9.0f) continue;
                        float dist = sqrtf(dist2);
                        float dot = (dist > 0.01f) ? (rx*fdx + rz*fdz) / dist : 1.0f;
                        if (dot < -0.1f) continue;
                        float score = dist - dot * 3.5f;
                        if (score < bestScore) {
                            bestScore = score; bestInst = (int)ic.instIdx;
                            bestSx = sx; bestSy = sy; bestSz = sz;
                        }
                    }
                    if (bestInst >= 0) {
                        gInstHidden[bestInst] = 1;
                        gInstIsOpenDoor[bestInst] = 1;
                        glog("REMOVE_OBS inst=%d size=(%.2f,%.2f,%.2f) pos=(%.2f,%.2f,%.2f)",
                             bestInst, bestSx, bestSy, bestSz, cx, cy, cz);
                        gSfxTrig.store(2);
                    } else {
                        glog("REMOVE_OBS none_found pos=(%.2f,%.2f,%.2f)", cx, cy, cz);
                    }
                }
            }

            // Day 1 wake-up camera from real BedCam1 -> PlayerOutsideBed1
            float drawX = cx, drawY = cy, drawZ = cz, drawYaw = yaw, drawPitch = pitch;
            if (wakeTimer > 0) {
                wakeTimer--;
                if (edge & ORBIS_PAD_BUTTON_CROSS) wakeTimer = 0;
                float bx = gHasBedCam ? gBedCamX : (gSpawnX - 1.94f);
                float by = gHasBedCam ? gBedCamY : (gSpawnY - 1.35f);
                float bz = gHasBedCam ? gBedCamZ : (gSpawnZ - 0.66f);
                float t = (wakeTimer > 90) ? 0.0f : (90.0f - wakeTimer) / 90.0f;
                float s = t * t * (3.0f - 2.0f * t);
                drawX = bx + (cx - bx) * s;
                drawY = by + (cy - by) * s;
                drawZ = bz + (cz - bz) * s;
                drawPitch = -1.10f * (1.0f - s);
                drawYaw = -0.35f * (1.0f - s);
            } else {
                float bob = 0.f;
                if (fabsf(lx) > 0.15f || fabsf(ly) > 0.15f) {
                    walkBob += (b & ORBIS_PAD_BUTTON_L2) ? 0.24f : ((b & ORBIS_PAD_BUTTON_L1) ? 0.10f : 0.17f);
                    bob = sinf(walkBob) * 0.11f;
                }
                drawY = cy + bob;
            }

            bool isMoving = (fabsf(lx) > 0.15f || fabsf(ly) > 0.15f);
            bool isSprinting = isMoving && (b & ORBIS_PAD_BUTTON_L2) && !(b & ORBIS_PAD_BUTTON_L1);

            // Real 3D Granny AI: stealth (L1 crouch shrinks hearing), sprint noise, Day 1-5 speed scaling, catch loop
            float grannyDist = 999.f;
            if (wakeTimer <= 0 && gGrannyInst >= 0 && gGrannyInst < (int)gInst.size()) {
                float toX = cx - grX, toZ = cz - grZ;
                grannyDist = sqrtf(toX*toX + toZ*toZ);
                if (!gGrannyFrozen && caughtTimer <= 0) {
                    float detectRange = isSprinting ? 95.0f : ((b & ORBIS_PAD_BUTTON_L1) ? 16.0f : 50.0f);
                    bool sameFloor = (fabsf(grY - (cy - eyeH)) < 4.5f);
                    float movedX = grX, movedZ = grZ;
                    if (sameFloor && grannyDist > 2.2f && grannyDist < detectRange) {
                        float spd = (1.8f + (gDay - 1) * 0.35f) / 60.0f;
                        if (isSprinting) spd *= 1.18f;
                        float gsx = (toX / grannyDist) * spd;
                        float gsz = (toZ / grannyDist) * spd;
                        if (!hitWallTris(grX + gsx, grY, grZ, 0.25f)) grX += gsx;
                        if (!hitWallTris(grX, grY, grZ + gsz, 0.25f)) grZ += gsz;
                        grYaw = atan2f(toX, toZ) + 1.5708f;
                        grBob += 0.15f;
                    } else if (sameFloor && grannyDist <= 2.2f && !gNoClip) {
                        caughtTimer = 85;
                        gSfxTrig.store(2);
                        glog("GRANNY_CAUGHT day=%d pos=(%.2f,%.2f,%.2f)", gDay, cx, cy, cz);
                    } else {
                        // Authentic level3 patrol between real upstairs waypoints (3 <-> 4)
                        float px = gPatrol[gPatrolIdx][0], pz = gPatrol[gPatrolIdx][2];
                        float wx = px - grX, wz = pz - grZ;
                        float wd = sqrtf(wx*wx + wz*wz);
                        if (wd < 1.8f) {
                            gPatrolIdx = (gPatrolIdx == 3) ? 4 : 3;
                            grStuck = 0;
                        } else {
                            float pspd = (1.35f + (gDay - 1) * 0.20f) / 60.0f;
                            float gsx = (wx / wd) * pspd;
                            float gsz = (wz / wd) * pspd;
                            if (!hitWallTris(grX + gsx, grY, grZ, 0.25f)) grX += gsx;
                            if (!hitWallTris(grX, grY, grZ + gsz, 0.25f)) grZ += gsz;
                            grYaw = atan2f(wx, wz) + 1.5708f;
                            grBob += 0.11f;
                        }
                    }
                    if (fabsf(grX - movedX) < 0.002f && fabsf(grZ - movedZ) < 0.002f) {
                        grStuck++;
                        if (grStuck > 18 && grStuck <= 75) {
                            // Steer sideways around obstacle/corner instead of freezing in place
                            float side = ((grStuck / 20) & 1) ? 1.0f : -1.0f;
                            float px = gPatrol[gPatrolIdx][0] - grX;
                            float pz = gPatrol[gPatrolIdx][2] - grZ;
                            float pd = sqrtf(px*px + pz*pz);
                            if (pd > 0.1f) {
                                float sx = (-pz / pd) * side * 0.032f;
                                float sz = ( px / pd) * side * 0.032f;
                                if (!hitWallTris(grX + sx, grY, grZ, 0.22f)) grX += sx;
                                if (!hitWallTris(grX, grY, grZ + sz, 0.22f)) grZ += sz;
                            }
                        } else if (grStuck > 75) {
                            gPatrolIdx = (gPatrolIdx == 3) ? 4 : 3;
                            grStuck = 0;
                        }
                    } else {
                        grStuck = 0;
                    }
                    if (++grLogCd >= 240) {
                        glog("GRANNY_POS (%.2f,%.2f,%.2f) dist=%.1f sameFloor=%d wp=%d", grX, grY, grZ, grannyDist, sameFloor ? 1 : 0, gPatrolIdx);
                        grLogCd = 0;
                    }
                }
                float gFloor = grY;
                if (findFloorY(grX, grY + 1.0f, grZ, gFloor)) grY = gFloor;
                else grY = cy - eyeH;
                float* gm = gInst[gGrannyInst].model;
                float Rg[16];
                m4rotY(Rg, grYaw);
                m4mul(Rg, grBase, gm);
                gm[12] = grX; gm[13] = grY + fabsf(sinf(grBob)) * 0.10f; gm[14] = grZ; gm[15] = 1.0f;
            }

            if (caughtTimer > 0) {
                caughtTimer--;
                // Clean static hold (no invented sine-wave camera shake)
                if (caughtTimer == 0) {
                    if (gDay >= 5) {
                        glog("GAME_OVER_DAY_5 -> MENU");
                        state = 1; gDay = 1;
                    } else {
                        gDay++;
                        glog("NEXT_DAY day=%d", gDay);
                        wakeTimer = 140; dayBanner = 160;
                        eyeH = 4.6f; cx = gSpawnX; cy = gSpawnY; cz = gSpawnZ; vy = 0.f;
                        grX = gPatrol[4][0]; grY = gPatrol[4][1]; grZ = gPatrol[4][2]; gPatrolIdx = 3; grStuck = 0;
                    }
                }
            }

            drawHouse3D(drawX, drawY, drawZ, drawYaw, drawPitch, P);
            if (dayBanner > 0) {
                dayBanner--;
                drawQuadVBO(gQuadVBO, gDayTex, false);
            } else {
                drawQuadVBO(gDotVBO, gDefaultTex, false);
                if (nearDoor) {
                    glViewport(OUT_W/2 - 10, OUT_H/2 - 10, 20, 20);
                    drawQuadVBO(gQuadVBO, gDefaultTex, false);
                    glViewport(0, 0, OUT_W, OUT_H);
                }
            }
        }
        eglSwapBuffers(gD,gS);
    }
    return 0;
}