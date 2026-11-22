/* Temporal anti-aliasing / upscaling (NVIDIA DLSS, AMD FSR 3.1 / 4) and AMD FSR frame generation for the D3D12
 * draw engine. See rsx_dlss.h for the design and the switches. Ported from the inFAMOUS ps3recomp fork's
 * rsx_dlss.cpp: the motion-vector pass (camera reprojection from depth, zero-motion fallback), the debug views, the
 * NGX / FSR API calls and the frame generation swap chain are theirs; the scene-target votes, the in-place run on
 * the scene target, the squeeze for upscaling and the camera from the object and object-to-clip matrices are this
 * port's. */
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#ifdef PS3RECOMP_NGX
#include "nvsdk_ngx.h"
#include "nvsdk_ngx_defs.h"
#include "nvsdk_ngx_params.h"
#include "nvsdk_ngx_helpers_d3d.h"
#endif
#ifdef PS3RECOMP_FFX
#include "api/include/ffx_api.h"
#include "api/include/dx12/ffx_api_dx12.h"
#include "upscalers/include/ffx_upscale.h"
#include "framegeneration/include/ffx_framegeneration.h"
#include "framegeneration/include/dx12/ffx_api_framegeneration_dx12.h"
#endif
#include "rsx_dlss.h"

namespace {

/* ---------------------------------------------------------------- configuration */
struct Cfg {
    int mode = 0;            /* 0 off, 1 an upscaler is wanted */
    int backend = 0;         /* 0 NVIDIA DLSS (NGX), 1 AMD FSR (FSR API) */
    int up = 0;              /* 0 DLAA / Native AA, 1 Quality, 2 Balanced, 3 Performance */
    int jitter = 1, mv = 1, mvfix = 1, objmv = 1, debug_mv = 0, probe = 0, log = 0;
    float jsign = 1.0f;
    int preset = 0;
    float fsr_sharp = 0.0f;
    char fsr_ver[16] = {0};
    int fg = 0;
};
const float kDlssRatio[4] = { 1.0f, 0.6667f, 0.58f, 0.5f };
const float kFsrRatio[4]  = { 1.0f, 1.0f / 1.5f, 1.0f / 1.7f, 0.5f };
const char* const kDlssName[4] = { "DLAA", "DLSS Quality", "DLSS Balanced", "DLSS Performance" };
const char* const kFsrName[4]  = { "FSR Native AA", "FSR Quality", "FSR Balanced", "FSR Performance" };
Cfg g;
int g_cfg_loaded = 0;
#define TAG (g.backend ? "[FSR]" : "[DLSS]")
#define NL 10

int mode_of(const char* e)
{
    if (!e || !*e) return 0;
    if (!_stricmp(e, "quality")) return 1;
    if (!_stricmp(e, "balanced")) return 2;
    if (!_stricmp(e, "performance")) return 3;
    return 0;
}
int on_of(const char* e) { return e && *e && *e != '0' && _stricmp(e, "off") != 0; }

void cfg_load()
{
    if (g_cfg_loaded) return;
    g_cfg_loaded = 1;
    const char* u = getenv("UPSCALER");
    const char* e;
    if (u && *u && _stricmp(u, "off") != 0 && !on_of(getenv("DLSS")) && !on_of(getenv("FSR"))) {
        const char* m = strchr(u, '_');
        if (!_stricmp(u, "dlaa")) { g.mode = 1; g.backend = 0; g.up = 0; }
        else if (!_strnicmp(u, "dlss", 4)) { g.mode = 1; g.backend = 0; g.up = m ? mode_of(m + 1) : 0; }
        else if (!_strnicmp(u, "fsr", 3)) { g.mode = 1; g.backend = 1; g.up = m ? mode_of(m + 1) : 0; }
        else fprintf(stderr, "[DLSS] UPSCALER=%s not understood -- off%c", u, NL);
    }
    if (on_of(getenv("DLSS"))) { g.mode = 1; g.backend = 0; g.up = mode_of(getenv("DLSS_MODE")); }
    if (on_of(getenv("FSR")))  { g.mode = 1; g.backend = 1; g.up = mode_of(getenv("FSR_MODE")); }
    if ((e = getenv("DLSS_JITTER")) && *e == '0') g.jitter = 0;
    if ((e = getenv("DLSS_MV")) && *e == '0') g.mv = 0;
    if ((e = getenv("DLSS_MVFIX")) && *e == '0') g.mvfix = 0;
    if ((e = getenv("DLSS_OBJMV")) && *e == '0') g.objmv = 0;
    if ((e = getenv("DLSS_DEBUG")) && *e) {
        if (!_stricmp(e, "mv")) g.debug_mv = 1;
        else if (!_stricmp(e, "depth")) g.debug_mv = 2;
        else if (!_stricmp(e, "warp")) g.debug_mv = 3;
        else if (!_stricmp(e, "nowarp")) g.debug_mv = 4;
        else if (!_stricmp(e, "zcheck")) g.debug_mv = 5;
    }
    if ((e = getenv("DLSS_JSIGN")) && *e == '-') g.jsign = -1.0f;
    if ((e = getenv("DLSS_PROBE")) && *e) g.probe = atoi(e) > 0 ? atoi(e) : 1;
    if ((e = getenv("DLSS_LOG")) && *e && *e != '0') g.log = 1;
    if ((e = getenv("DLSS_PRESET")) && *e) {
        const char c = (char)toupper((unsigned char)*e);
        if (c >= 'A' && c <= 'O') g.preset = c - 'A' + 1;
    }
    if ((e = getenv("FSR_SHARPNESS")) && *e) { g.fsr_sharp = (float)atof(e); g.fsr_sharp = g.fsr_sharp < 0 ? 0 : g.fsr_sharp > 1 ? 1 : g.fsr_sharp; }
    if ((e = getenv("FSR_VERSION")) && *e) strncpy(g.fsr_ver, e, sizeof g.fsr_ver - 1);
    g.fg = on_of(getenv("FSR_FG"));
}
inline float ratio_of(int m) { return g.backend ? kFsrRatio[m] : kDlssRatio[m]; }
inline const char* name_of(int m) { return g.backend ? kFsrName[m] : kDlssName[m]; }

/* ---------------------------------------------------------------- state shared by both sides */
ID3D12Device* s_dev = nullptr;
int s_ngx_ok = 0, s_ffx_ok = 0, s_failed = 0;
float s_host_scale = 1.0f;     /* host pixels per guest pixel of the scene target (the engine's RSX_SCALE) */
uint32_t s_jidx = 0;           /* frames flipped: the jitter phase */
uint32_t s_jphases = 16;

/* ---------------------------------------------------------------- jitter (Halton 2,3) */
float halton(int i, int b)
{
    float f = 1.0f, r = 0.0f;
    while (i > 0) { f /= (float)b; r += f * (float)(i % b); i /= b; }
    return r;
}
void jitter_px(uint32_t k, float* jx, float* jy)
{
    const int i = (int)(k % s_jphases) + 1;
    *jx = halton(i, 2) - 0.5f;
    *jy = halton(i, 3) - 0.5f;
}

/* ---------------------------------------------------------------- scene target (record side)
 * Votes, per frame: depth-tested draws per (colour target, depth target) pair. The last frame's winner is this
 * frame's scene target. */
struct Vote { uint32_t n; uint32_t rt, z, rt_off, z_off, w, h; };
std::map<uint64_t, Vote> s_votes;
struct Scene { uint32_t rt = 0, z = 0, rt_off = 0, z_off = 0, w = 0, h = 0, draws = 0; };
Scene s_scene;
uint32_t s_rec_frame = 0, s_scene_frames = 0;

/* ---------------------------------------------------------------- camera (record side)
 * a PhyreEngine title's scene vertex programs read the object -> world matrix in c256..c258
 * (rows, x = dot(row.xyz, v) + row.w) and the object -> clip matrix in c264..c267 (rows x, y, z, w), and the
 * camera's position in c467 (docs/NOTES.md 2026-11-16 "DLSS: the camera"). The camera's world -> clip matrix is
 * then (object -> clip) x (object -> world)^-1, the same for every draw of a frame; it is voted on anyway, so a
 * draw with another meaning in those constants cannot win. The viewport epilogue (before the jitter) maps it to
 * D3D's NDC and depth. */
struct CamVote { uint32_t n; float m[16]; float pos[3]; int pos_ok; };
std::map<uint64_t, CamVote> s_cam_votes;
uint32_t s_cam_total = 0;
struct Cam { int valid = 0; float m[16] = {0}; float pos[3] = {0, 0, 0}; int pos_ok = 0; };
Cam s_cam_prev;                /* the last frame the upscaler ran on */
float s_cam_dp = 0, s_cam_da = 0;   /* its last move (cm) and turn (degrees) */

inline int uses(const uint32_t* cu, int i) { return (cu[i >> 5] >> (i & 31)) & 1u; }
uint64_t fnv(const void* p, size_t n, uint64_t h = 1469598103934665603ull)
{
    const unsigned char* b = (const unsigned char*)p;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ull; }
    return h;
}
/* affine 3x4 (rows) inverse into a 4x4 */
int affine_inverse(const float* r0, const float* r1, const float* r2, float* o)
{
    const double a = r0[0], b = r0[1], c = r0[2], d = r1[0], e = r1[1], f = r1[2], gg = r2[0], h = r2[1], i = r2[2];
    const double A = e * i - f * h, B = -(d * i - f * gg), C = d * h - e * gg;
    const double det = a * A + b * B + c * C;
    if (!(fabs(det) > 1e-20)) return 0;
    const double id = 1.0 / det;
    double m[3][3] = { { A * id, -(b * i - c * h) * id, (b * f - c * e) * id },
                       { B * id, (a * i - c * gg) * id, -(a * f - c * d) * id },
                       { C * id, -(a * h - b * gg) * id, (a * e - b * d) * id } };
    const double t[3] = { r0[3], r1[3], r2[3] };
    for (int r = 0; r < 3; r++) {
        for (int k = 0; k < 3; k++) o[r * 4 + k] = (float)m[r][k];
        o[r * 4 + 3] = (float)-(m[r][0] * t[0] + m[r][1] * t[1] + m[r][2] * t[2]);
    }
    o[12] = o[13] = o[14] = 0.0f; o[15] = 1.0f;
    return 1;
}
void mul4(const float* a, const float* b, float* o)
{
    for (int r = 0; r < 4; r++)
        for (int k = 0; k < 4; k++) {
            double s = 0;
            for (int j = 0; j < 4; j++) s += (double)a[r * 4 + j] * b[j * 4 + k];
            o[r * 4 + k] = (float)s;
        }
}

void cam_note(const rsx_dlss_draw* d, const float* xf)
{
    if (!d->cuse || !d->consts) return;
    static const int need[] = { 256, 257, 258, 264, 265, 266, 267 };
    for (int k : need) if (!uses(d->cuse, k)) return;
    const float* c = d->consts;
    float wi[16], p[16], vp[16];
    if (!affine_inverse(c + 256 * 4, c + 257 * 4, c + 258 * 4, wi)) return;
    for (int r = 0; r < 4; r++) for (int k = 0; k < 4; k++) p[r * 4 + k] = c[(264 + r) * 4 + k];
    mul4(p, wi, vp);
    float m[16];
    for (int k = 0; k < 4; k++) {   /* the epilogue: ndc = clip.xyz * posscale + clip.w * posoffset */
        m[0 + k] = xf[0] * vp[0 + k] + xf[4] * vp[12 + k];
        m[4 + k] = xf[1] * vp[4 + k] + xf[5] * vp[12 + k];
        m[8 + k] = xf[2] * vp[8 + k] + xf[6] * vp[12 + k];
        m[12 + k] = vp[12 + k];
    }
    for (int k = 0; k < 16; k++) if (!std::isfinite(m[k])) return;   /* a degenerate object matrix */
    int32_t q[16];
    for (int k = 0; k < 16; k++) q[k] = (int32_t)lrintf(m[k] * 256.0f);
    CamVote& v = s_cam_votes[fnv(q, sizeof q)];
    if (!v.n) {
        memcpy(v.m, m, sizeof v.m);
        v.pos_ok = uses(d->cuse, 467);
        if (v.pos_ok) memcpy(v.pos, c + 467 * 4, 12);
    }
    v.n++;
    s_cam_total++;
}

Cam cam_current()
{
    Cam out;
    const CamVote* best = nullptr;
    for (const auto& kv : s_cam_votes) if (!best || kv.second.n > best->n) best = &kv.second;
    if (best && best->n >= 4 && best->n * 3 >= s_cam_total) {
        out.valid = 1; memcpy(out.m, best->m, sizeof out.m);
        out.pos_ok = best->pos_ok; memcpy(out.pos, best->pos, sizeof out.pos);
    }
    return out;
}

/* ---------------------------------------------------------------- object motion (record side)
 * Each scene draw that writes depth is drawn a second time into a motion-vector target (the D3D12 engine, with the
 * draw's own vertex program, so it lands on exactly the same depth; depth test EQUAL). Its pixel shader turns the
 * pixel back into the draw's clip space and through this frame's and the last frame's object -> clip matrices
 * (c264..c267, the object matched across frames by program, vertex count and nearest position), giving the
 * object's own motion: a running character, a lunging enemy. Draws without those matrices write "use the camera".
 * The block the pixel shader reads (b1), 40 floats: A (clip as drawn -> this frame's render clip, no jitter),
 * T (clip as drawn -> last frame's render clip), dims (target w, h, render w, h), flag (1 object, 0 camera). */
struct ObjRec { float wvp[16]; float xf0[8]; float pos[3]; uint32_t used; };
std::map<uint64_t, std::vector<ObjRec>> s_objs_cur, s_objs_prev;
float s_mvcb[40]; int s_mv_pending = 0;

void epilogue(const float* xf, float* e)   /* ndc = clip.xyz * posscale + clip.w * posoffset, as a 4x4 */
{
    memset(e, 0, 64);
    e[0] = xf[0]; e[3] = xf[4]; e[5] = xf[1]; e[7] = xf[5]; e[10] = xf[2]; e[11] = xf[6]; e[15] = 1.0f;
}
int invert4(const float* m, float* o);   /* below */

void obj_motion(const rsx_dlss_draw* d, const float* xf0, const float* xf_eff, float tw, float th, float rw, float rh)
{
    memset(s_mvcb, 0, sizeof s_mvcb);
    s_mvcb[32] = tw; s_mvcb[33] = th; s_mvcb[34] = rw; s_mvcb[35] = rh;
    s_mv_pending = 1;
    static const int need[] = { 256, 257, 258, 264, 265, 266, 267 };
    if (!d->cuse || !d->consts) return;
    for (int k : need) if (!uses(d->cuse, k)) return;
    const float* c = d->consts;
    ObjRec cur;
    for (int r = 0; r < 4; r++) for (int k = 0; k < 4; k++) cur.wvp[r * 4 + k] = c[(264 + r) * 4 + k];
    memcpy(cur.xf0, xf0, sizeof cur.xf0);
    cur.pos[0] = c[256 * 4 + 3]; cur.pos[1] = c[257 * 4 + 3]; cur.pos[2] = c[258 * 4 + 3]; cur.used = 0;
    for (int k = 0; k < 16; k++) if (!std::isfinite(cur.wvp[k])) return;
    uint64_t key = fnv(&d->vs_hash, 8); key = fnv(&d->fp_hash, 8, key); key = fnv(&d->nverts, 4, key);
    s_objs_cur[key].push_back(cur);
    /* last frame's copy: the nearest unused one of the same kind, within 3 m */
    auto it = s_objs_prev.find(key);
    if (it == s_objs_prev.end()) return;
    ObjRec* best = nullptr; float bd = 300.0f * 300.0f;
    for (ObjRec& o : it->second) {
        if (o.used) continue;
        const float dx = o.pos[0] - cur.pos[0], dy = o.pos[1] - cur.pos[1], dz = o.pos[2] - cur.pos[2];
        const float dd = dx * dx + dy * dy + dz * dz;
        if (dd < bd) { bd = dd; best = &o; }
    }
    if (g.log && d->nverts >= 3000 && (s_rec_frame % 30) == 0)
        fprintf(stderr, "[DLSS] object f%u nv=%u vs=%016llx pos (%.1f %.1f %.1f) prev %s%c", s_rec_frame, d->nverts,
                (unsigned long long)d->vs_hash, cur.pos[0], cur.pos[1], cur.pos[2], best ? "matched" : "none", NL);
    if (!best) return;
    best->used = 1;
    float ee[16], iee[16], e0[16], e0p[16], iwvp[16], t1[16], t2[16], A[16], T[16];
    epilogue(xf_eff, ee); epilogue(xf0, e0); epilogue(best->xf0, e0p);
    if (!invert4(ee, iee) || !invert4(cur.wvp, iwvp)) return;
    mul4(e0, iee, A);
    mul4(best->wvp, iwvp, t1); mul4(t1, iee, t2); mul4(e0p, t2, T);
    for (int k = 0; k < 16; k++) if (!std::isfinite(A[k]) || !std::isfinite(T[k])) return;
    memcpy(s_mvcb, A, 64); memcpy(s_mvcb + 16, T, 64);
    s_mvcb[36] = 1.0f;
}

/* ---------------------------------------------------------------- probe */
struct ProbeDraw { rsx_dlss_draw d; int scene; std::vector<std::pair<int, std::array<float, 4>>> c; float xf[8]; };
std::vector<ProbeDraw> s_pd;
std::map<uint64_t, std::string> s_pvs;
int s_pstate = 0;   /* 0 waiting, 1 recording this frame, 2 done */

void probe_write()
{
    FILE* f = fopen("dlss_probe.txt", "w");
    if (!f) return;
    fprintf(f, "# DLSS probe: frame %u, %zu draws; scene target handle %u off 0x%X %ux%u, depth %u off 0x%X\n",
            s_rec_frame, s_pd.size(), s_scene.rt, s_scene.rt_off, s_scene.w, s_scene.h, s_scene.z, s_scene.z_off);
    for (size_t i = 0; i < s_pd.size(); i++) {
        const ProbeDraw& p = s_pd[i]; const rsx_dlss_draw& d = p.d;
        fprintf(f, "d %zu scene=%d rt=%u@%X %ux%u z=%u@%X dt=%u dw=%u bl=%u full=%u nv=%u vs=%016llx fp=%016llx xf=%g,%g,%g,%g,%g,%g\n",
                i, p.scene, d.rt_handle, d.rt_off, d.rt_w, d.rt_h, d.z_handle, d.z_off, d.depth_test, d.depth_write,
                d.blend, d.full, d.nverts, (unsigned long long)d.vs_hash, (unsigned long long)d.fp_hash,
                p.xf[0], p.xf[1], p.xf[2], p.xf[4], p.xf[5], p.xf[6]);
        for (const auto& c : p.c)
            fprintf(f, " c%d=%.9g,%.9g,%.9g,%.9g\n", c.first, c.second[0], c.second[1], c.second[2], c.second[3]);
    }
    fclose(f);
    for (const auto& v : s_pvs) {
        char name[64]; snprintf(name, sizeof name, "dlss_probe_vs_%016llx.hlsl", (unsigned long long)v.first);
        FILE* h = fopen(name, "w");
        if (h) { fwrite(v.second.data(), 1, v.second.size(), h); fclose(h); }
    }
    fprintf(stderr, "[DLSS] probe: wrote dlss_probe.txt (%zu draws) and %zu vertex programs%c", s_pd.size(), s_pvs.size(), NL);
}

void probe_draw(const rsx_dlss_draw* d, int scene, const float* xf)
{
    if (s_pstate != 1 || s_pd.size() >= 20000) return;
    ProbeDraw p; p.d = *d; p.scene = scene; memcpy(p.xf, xf, sizeof p.xf);
    p.d.vs_src = nullptr; p.d.cuse = nullptr; p.d.consts = nullptr;
    if (d->consts && d->cuse)
        for (int i = 0; i < 512; i++) {
            if (!uses(d->cuse, i)) continue;
            std::array<float, 4> v; memcpy(v.data(), d->consts + i * 4, 16);
            p.c.push_back({ i, v });
        }
    s_pd.push_back(std::move(p));
    if (d->vs_src && !s_pvs.count(d->vs_hash)) s_pvs[d->vs_hash] = d->vs_src;
}

/* ---------------------------------------------------------------- NGX / FSR API */
#ifdef PS3RECOMP_NGX
NVSDK_NGX_Parameter* s_params = nullptr;
NVSDK_NGX_Handle* s_feature = nullptr;
HANDLE s_warm = nullptr;   /* the warm-up thread (ngx_warmup), until the first real creation has waited for it */
#endif
#ifdef PS3RECOMP_FFX
PfnFfxCreateContext p_ffxCreate = nullptr;
PfnFfxDestroyContext p_ffxDestroy = nullptr;
PfnFfxQuery p_ffxQuery = nullptr;
PfnFfxDispatch p_ffxDispatch = nullptr;
PfnFfxConfigure p_ffxConfigure = nullptr;
ffxContext s_ffx = nullptr;
ffxContext s_fg_sc = nullptr, s_fg = nullptr;
IDXGISwapChain4* s_fg_swap = nullptr;
uint64_t s_fg_frame = 0;
const char* s_fg_provider = "?";
const char* s_ffx_provider = "?";
uint32_t s_fg_w = 0, s_fg_h = 0;
#endif

void exe_dir(wchar_t* out)
{
    GetModuleFileNameW(nullptr, out, MAX_PATH);
    if (wchar_t* sl = wcsrchr(out, L'\\')) *sl = 0;
}

#ifdef PS3RECOMP_FFX
/* amd_fidelityfx_loader_dx12.dll next to the exe (the build copies it there), else FSR_DLL_DIR, else
 * ..\..\fsr-sdk\Kits\FidelityFX\signedbin. That folder also goes on the DLL search path: the loader loads the
 * effect DLLs by name. */
int ffx_load()
{
    static int done = 0, ok = 0;
    if (done) return ok;
    done = 1;
    wchar_t ed[MAX_PATH], dir[MAX_PATH], path[MAX_PATH + 64];
    exe_dir(ed);
    const char* fd = getenv("FSR_DLL_DIR");
    if (fd && *fd) MultiByteToWideChar(CP_ACP, 0, fd, -1, dir, MAX_PATH);
    else _snwprintf(dir, MAX_PATH, L"%ls\\..\\..\\fsr-sdk\\Kits\\FidelityFX\\signedbin", ed);
    HMODULE h = nullptr;
    _snwprintf(path, MAX_PATH + 64, L"%ls\\amd_fidelityfx_loader_dx12.dll", ed);
    if (!(fd && *fd) && GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) h = LoadLibraryW(path);
    if (!h) {
        SetDllDirectoryW(dir);
        _snwprintf(path, MAX_PATH + 64, L"%ls\\amd_fidelityfx_loader_dx12.dll", dir);
        h = LoadLibraryW(path);
    }
    if (h) {
        p_ffxCreate = (PfnFfxCreateContext)(void*)GetProcAddress(h, "ffxCreateContext");
        p_ffxDestroy = (PfnFfxDestroyContext)(void*)GetProcAddress(h, "ffxDestroyContext");
        p_ffxQuery = (PfnFfxQuery)(void*)GetProcAddress(h, "ffxQuery");
        p_ffxDispatch = (PfnFfxDispatch)(void*)GetProcAddress(h, "ffxDispatch");
        p_ffxConfigure = (PfnFfxConfigure)(void*)GetProcAddress(h, "ffxConfigure");
    }
    ok = h && p_ffxCreate && p_ffxDestroy && p_ffxQuery && p_ffxDispatch && p_ffxConfigure;
    if (!ok) fprintf(stderr, "[FSR] amd_fidelityfx_loader_dx12.dll not found or incomplete (next to the exe or in %ls)%c", dir, NL);
    return ok;
}
void ffx_message(uint32_t type, const wchar_t* m)
{
    static int n = 0;
    if (n++ < 40) fprintf(stderr, "[FSR] %s: %ls%c", type == FFX_API_MESSAGE_TYPE_ERROR ? "error" : "warning", m, NL);
}
#endif

void fail(const char* what, long long code)
{
    fprintf(stderr, "%s %s failed (0x%llX) -- %s off for this run%c", TAG, what, (unsigned long long)code, g.backend ? "FSR" : "DLSS", NL);
    s_failed = 1;
}

/* ---------------------------------------------------------------- GPU resources */
ID3D12Resource *s_in = nullptr, *s_out = nullptr, *s_mv = nullptr, *s_dz = nullptr, *s_pdz = nullptr, *s_prev = nullptr;
/* the objects' motion target (target size): drawn by the engine, read by the vector pass as t5 */
ID3D12Resource* s_mvo = nullptr; D3D12_RESOURCE_STATES s_mvo_st = D3D12_RESOURCE_STATE_RENDER_TARGET;
ID3D12DescriptorHeap* s_mvo_rtv = nullptr; uint32_t s_mvo_w = 0, s_mvo_h = 0, s_mvo_frame = 0xFFFFFFFFu;
D3D12_RESOURCE_STATES s_in_st, s_out_st, s_mv_st, s_dz_st, s_pdz_st, s_prev_st;
uint32_t s_res_w = 0, s_res_h = 0, s_res_rw = 0, s_res_rh = 0; DXGI_FORMAT s_res_fmt = DXGI_FORMAT_UNKNOWN;
ID3D12DescriptorHeap* s_heap = nullptr;   /* 0 depth SRV, 1-3 UAV mv/dz/out, 4 SRV in, 5 (unused), 6 SRV prev, 7 SRV prev depth */
UINT s_heap_inc = 0;
ID3D12RootSignature* s_rs = nullptr;
ID3D12PipelineState *s_pso_mv = nullptr, *s_pso_dbg = nullptr;
ID3D12Resource* s_depth_for = nullptr;    /* the depth resource slot 0's view was made for */
uint32_t s_feat_w = 0, s_feat_h = 0, s_feat_ow = 0, s_feat_oh = 0;
int s_feat_mode = -1;
int s_hist_ok = 0;
float s_prev_jx = 0, s_prev_jy = 0;
float s_last_dt = 16.7f; int s_last_reset = 1;
int s_ran = 0;                            /* the upscaler ran on this frame (for frame generation) */
ID3D12Resource* s_hud = nullptr; D3D12_RESOURCE_STATES s_hud_st = D3D12_RESOURCE_STATE_COPY_DEST;
uint32_t s_hud_w = 0, s_hud_h = 0; DXGI_FORMAT s_hud_fmt = DXGI_FORMAT_UNKNOWN;
int s_hud_ok = 0;                         /* s_hud holds this frame's composite, taken before the UI */
float s_veil_mul = 1.0f;                  /* this frame's black full-screen quads, as one multiplier */
int s_rec_comp = 0;                       /* record side: the frame's composite (full-screen into 1280x720) was seen */
ID3D12RootSignature* s_rs_scale = nullptr; ID3D12PipelineState* s_pso_scale = nullptr;
ID3D12DescriptorHeap* s_hud_heap = nullptr;

/* the HUD-less image darkened like the frame: rgb *= k */
const char* kCSScale =
    "cbuffer K : register(b0) { float4 k; };\n"
    "RWTexture2D<unorm float4> o : register(u0);\n"
    "[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {\n"
    "  uint w, h; o.GetDimensions(w, h);\n"
    "  if (id.x >= w || id.y >= h) return;\n"
    "  float4 c = o[id.xy]; o[id.xy] = float4(c.rgb * k.x, c.a);\n"
    "}\n";
int build_scale()
{
    if (s_pso_scale) return 1;
    D3D12_DESCRIPTOR_RANGE r0 = {}; r0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; r0.NumDescriptors = 1;
    D3D12_ROOT_PARAMETER p[2] = {};
    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; p[0].Constants.Num32BitValues = 4;
    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[1].DescriptorTable.NumDescriptorRanges = 1;
    p[1].DescriptorTable.pDescriptorRanges = &r0;
    D3D12_ROOT_SIGNATURE_DESC rsd = {}; rsd.NumParameters = 2; rsd.pParameters = p;
    ID3DBlob *sig = nullptr, *err = nullptr, *cs = nullptr;
    if (FAILED(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err))) { if (err) err->Release(); return 0; }
    HRESULT hr = s_dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&s_rs_scale));
    sig->Release();
    if (FAILED(hr)) return 0;
    if (FAILED(D3DCompile(kCSScale, strlen(kCSScale), "dlss_scale", nullptr, nullptr, "main", "cs_5_0", 0, 0, &cs, &err))) {
        if (err) { fprintf(stderr, "[DLSS] shader: %s%c", (const char*)err->GetBufferPointer(), NL); err->Release(); }
        return 0;
    }
    D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {}; pd.pRootSignature = s_rs_scale;
    pd.CS.pShaderBytecode = cs->GetBufferPointer(); pd.CS.BytecodeLength = cs->GetBufferSize();
    hr = s_dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&s_pso_scale));
    cs->Release();
    if (FAILED(hr)) return 0;
    D3D12_DESCRIPTOR_HEAP_DESC hd = {}; hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV; hd.NumDescriptors = 1;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    return SUCCEEDED(s_dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&s_hud_heap)));
}
float s_run_jx = 0, s_run_jy = 0;
Cam s_run_cam;
uint32_t s_run_rw = 0, s_run_rh = 0;

void release(ID3D12Resource*& r) { if (r) { r->Release(); r = nullptr; } }

ID3D12Resource* make_tex(DXGI_FORMAT fmt, uint32_t w, uint32_t h, D3D12_RESOURCE_FLAGS fl, D3D12_RESOURCE_STATES st)
{
    D3D12_HEAP_PROPERTIES hp = {}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd = {};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; rd.Width = w; rd.Height = h;
    rd.DepthOrArraySize = 1; rd.MipLevels = 1; rd.Format = fmt; rd.SampleDesc.Count = 1; rd.Flags = fl;
    ID3D12Resource* r = nullptr;
    if (FAILED(s_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, st, nullptr, IID_PPV_ARGS(&r)))) return nullptr;
    return r;
}

/* Constants: ic = inverse of this frame's camera, pv = last frame's camera; dims = render size, this frame's jitter
 * (px); opt.x = 0 no vectors, 1 camera only, 2 camera + fallback; opt.y = debug view; opt.zw = last frame's jitter;
 * outd.xy = output size. pz = last frame's depth. */
#define DLSS_HLSL_COMMON \
    "cbuffer K : register(b0) { float4 ic0, ic1, ic2, ic3; float4 pv0, pv1, pv2, pv3; float4 dims; float4 opt; float4 outd; };\n" \
    "Texture2D<float> pz : register(t4);\n" \
    "float2 zerr(float2 pos, float zq) {\n" \
    "  if (pos.x < 0 || pos.y < 0 || pos.x >= dims.x || pos.y >= dims.y) return float2(-1, 0);\n" \
    "  int2 i = (int2)floor(pos - 0.5); float2 b = float2(1e9, 0);\n" \
    "  [unroll] for (int k = 0; k < 4; k++) {\n" \
    "    float zp = pz.Load(int3(clamp(i + int2(k & 1, k >> 1), int2(0, 0), int2(dims.xy) - 1), 0));\n" \
    "    float s = (zq - zp) / max(1.0 - zp, 1e-7);\n" \
    "    if (abs(s) < b.x) b = float2(abs(s), s);\n" \
    "  }\n" \
    "  return b;\n" \
    "}\n" \
    "float4 reproj(uint2 id, float z) {\n" \
    "  float2 pc = (float2(id) + 0.5) - dims.zw;\n" \
    "  float4 p = float4(pc.x / dims.x * 2.0 - 1.0, 1.0 - pc.y / dims.y * 2.0, z, 1.0);\n" \
    "  float4 w = float4(dot(ic0, p), dot(ic1, p), dot(ic2, p), dot(ic3, p));\n" \
    "  float4 q = float4(dot(pv0, w), dot(pv1, w), dot(pv2, w), dot(pv3, w));\n" \
    "  if (q.w <= 1e-6) return float4(0, 0, z, 0);\n" \
    "  float2 n = q.xy / q.w;\n" \
    "  return float4(float2((n.x * 0.5 + 0.5) * dims.x, (0.5 - n.y * 0.5) * dims.y) - pc, q.z / q.w, 1);\n" \
    "}\n" \
    "float3 pick(uint2 id, float z) {\n" \
    "  float4 r = reproj(id, z);\n" \
    "  if (r.w == 0) return float3(0, 0, 2);\n" \
    "  if (z >= 1.0 || opt.x < 1.5) return float3(r.xy, 0);\n" \
    "  float2 pc = (float2(id) + 0.5) - dims.zw;\n" \
    "  float2 ec = zerr(pc + r.xy + opt.zw, r.z);\n" \
    "  if (ec.x < 0.02) return float3(r.xy, 0);\n" \
    "  if (ec.y > 0.0) return float3(r.xy, 3);\n" \
    "  float2 e0 = zerr(pc + opt.zw, z);\n" \
    "  if (e0.x >= 0.0 && e0.x < 0.005 && e0.x * 4.0 < ec.x) return float3(0, 0, 1);\n" \
    "  return float3(r.xy, 2);\n" \
    "}\n"

const char* kCS =
    DLSS_HLSL_COMMON
    "Texture2D<float> zt : register(t0);\n"
    "Texture2D<float2> mo : register(t5);\n"
    "RWTexture2D<float2> mv : register(u0);\n"
    "RWTexture2D<float> dz : register(u1);\n"
    "[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {\n"
    "  if (id.x >= (uint)dims.x || id.y >= (uint)dims.y) return;\n"
    "  float z = zt.Load(int3(id.xy, 0));\n"
    "  dz[id.xy] = z;\n"
    "  float2 o = (opt.x > 0.5 && outd.z > 0.5) ? mo.Load(int3(id.xy, 0)) : float2(30000, 0);\n"
    "  mv[id.xy] = o.x < 20000.0 ? o : (opt.x > 0.5 ? pick(id.xy, z).xy : float2(0, 0));\n"
    "}\n";

/* DLSS_DEBUG views, written over the upscaler's output (output size; each output pixel shows the render pixel under
 * it): mv = vectors as colour (red x, green y, 8 px = full); depth (bright = near); warp = |this frame - last frame
 * fetched along the vectors| x4, nowarp = the same without them; zcheck = which vector (green camera, cyan zero
 * motion, red nothing fits, orange newly visible, blue sky). */
const char* kCSDbg =
    DLSS_HLSL_COMMON
    "RWTexture2D<float2> mv : register(u0);\n"
    "RWTexture2D<float> dz : register(u1);\n"
    "RWTexture2D<unorm float4> o : register(u2);\n"
    "Texture2D<float4> sc : register(t1);\n"
    "Texture2D<float4> pr : register(t3);\n"
    "Texture2D<float2> mo : register(t5);\n"
    "float4 ld(int2 i) { return pr.Load(int3(clamp(i, int2(0, 0), int2(dims.xy) - 1), 0)); }\n"
    "[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {\n"
    "  if (id.x >= (uint)outd.x || id.y >= (uint)outd.y) return;\n"
    "  const uint2 r = min(uint2(float2(id.xy) * dims.xy / outd.xy), uint2(dims.xy) - 1);\n"
    "  if (opt.y > 4.5) {\n"
    "    float z = dz[r];\n"
    "    if (z >= 1.0) { o[id.xy] = float4(0, 0, 0.4, 1); return; }\n"
    "    const float3 cols[4] = { float3(0, 1, 0), float3(0, 0.8, 1), float3(1, 0, 0), float3(1, 0.6, 0) };\n"
    "    float3 c = opt.x > 0.5 ? cols[(int)pick(r, z).z] : float3(1, 0, 1);\n"
    "    if (opt.x > 0.5 && outd.z > 0.5 && mo.Load(int3(r, 0)).x < 20000.0) c = float3(1, 0.2, 1);\n"
    "    float lum = dot(sc.Load(int3(r, 0)).rgb, float3(0.3, 0.5, 0.2));\n"
    "    o[id.xy] = float4(c * (0.35 + 0.65 * lum), 1);\n"
    "    return;\n"
    "  }\n"
    "  if (opt.y > 2.5) {\n"
    "    float2 m = opt.y > 3.5 ? float2(0, 0) : mv[r];\n"
    "    float2 q = float2(r) + m - dims.zw + opt.zw;\n"
    "    int2 i = (int2)floor(q); float2 f = q - floor(q);\n"
    "    float4 p = lerp(lerp(ld(i), ld(i + int2(1, 0)), f.x), lerp(ld(i + int2(0, 1)), ld(i + int2(1, 1)), f.x), f.y);\n"
    "    o[id.xy] = float4(saturate(abs(sc.Load(int3(r, 0)).rgb - p.rgb) * 4.0), 1);\n"
    "    return;\n"
    "  }\n"
    "  if (opt.y > 1.5) { float z = dz[r]; float v = saturate((1.0 - z) * 20.0); o[id.xy] = float4(v, v, z >= 1.0 ? 1 : v, 1); return; }\n"
    "  float2 m = mv[r];\n"
    "  o[id.xy] = float4(saturate(0.5 + m.x / 16.0), saturate(0.5 + m.y / 16.0), saturate(length(m) / 32.0), 1);\n"
    "}\n";

int build_pipeline()
{
    if (s_pso_mv) return 1;
    D3D12_DESCRIPTOR_RANGE r0 = {}; r0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r0.NumDescriptors = 1;
    D3D12_DESCRIPTOR_RANGE r1 = {}; r1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; r1.NumDescriptors = 3;
    D3D12_DESCRIPTOR_RANGE r2 = {}; r2.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r2.NumDescriptors = 5; r2.BaseShaderRegister = 1;
    D3D12_ROOT_PARAMETER p[4] = {};
    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; p[0].Constants.Num32BitValues = 44;
    p[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    const D3D12_DESCRIPTOR_RANGE* rr[3] = { &r0, &r1, &r2 };
    for (int k = 1; k < 4; k++) {
        p[k].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[k].DescriptorTable.NumDescriptorRanges = 1;
        p[k].DescriptorTable.pDescriptorRanges = rr[k - 1]; p[k].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    }
    D3D12_ROOT_SIGNATURE_DESC rsd = {}; rsd.NumParameters = 4; rsd.pParameters = p;
    ID3DBlob *sig = nullptr, *err = nullptr;
    if (FAILED(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err))) {
        if (err) { fprintf(stderr, "[DLSS] root signature: %s%c", (const char*)err->GetBufferPointer(), NL); err->Release(); }
        return 0;
    }
    HRESULT hr = s_dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&s_rs));
    sig->Release();
    if (FAILED(hr)) return 0;
    const char* srcs[2] = { kCS, kCSDbg };
    const char* names[2] = { "dlss_mv", "dlss_dbg" };
    ID3D12PipelineState** outs[2] = { &s_pso_mv, &s_pso_dbg };
    for (int k = 0; k < 2; k++) {
        ID3DBlob *cs = nullptr; err = nullptr;
        if (FAILED(D3DCompile(srcs[k], strlen(srcs[k]), names[k], nullptr, nullptr, "main", "cs_5_0",
                              D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &cs, &err))) {
            if (err) { fprintf(stderr, "[DLSS] shader: %s%c", (const char*)err->GetBufferPointer(), NL); err->Release(); }
            return 0;
        }
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
        pd.pRootSignature = s_rs; pd.CS.pShaderBytecode = cs->GetBufferPointer(); pd.CS.BytecodeLength = cs->GetBufferSize();
        hr = s_dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(outs[k]));
        cs->Release();
        if (FAILED(hr)) return 0;
    }
    D3D12_DESCRIPTOR_HEAP_DESC hd = {}; hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV; hd.NumDescriptors = 9;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(s_dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&s_heap)))) return 0;
    s_heap_inc = s_dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return 1;
}

/* in / out at the target size and format; vectors and depth at the render size. */
int ensure_resources(uint32_t w, uint32_t h, uint32_t rw, uint32_t rh, DXGI_FORMAT fmt)
{
    if (s_in && s_res_w == w && s_res_h == h && s_res_rw == rw && s_res_rh == rh && s_res_fmt == fmt) return 1;
    release(s_in); release(s_out); release(s_mv); release(s_dz); release(s_pdz); release(s_prev);
    s_in  = make_tex(fmt, w, h, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    s_out = make_tex(fmt, w, h, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    s_mv  = make_tex(DXGI_FORMAT_R16G16_FLOAT, rw, rh, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    s_dz  = make_tex(DXGI_FORMAT_R32_FLOAT, rw, rh, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    s_pdz = make_tex(DXGI_FORMAT_R32_FLOAT, rw, rh, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    if (g.debug_mv == 3 || g.debug_mv == 4) s_prev = make_tex(fmt, w, h, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    if (!s_in || !s_out || !s_mv || !s_dz || !s_pdz) return 0;
    s_in_st = s_pdz_st = s_prev_st = D3D12_RESOURCE_STATE_COPY_DEST;
    s_out_st = s_mv_st = s_dz_st = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    s_res_w = w; s_res_h = h; s_res_rw = rw; s_res_rh = rh; s_res_fmt = fmt;
    D3D12_CPU_DESCRIPTOR_HANDLE c = s_heap->GetCPUDescriptorHandleForHeapStart();
    D3D12_UNORDERED_ACCESS_VIEW_DESC u = {}; u.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    u.Format = DXGI_FORMAT_R16G16_FLOAT; c.ptr += s_heap_inc; s_dev->CreateUnorderedAccessView(s_mv, nullptr, &u, c);
    u.Format = DXGI_FORMAT_R32_FLOAT;    c.ptr += s_heap_inc; s_dev->CreateUnorderedAccessView(s_dz, nullptr, &u, c);
    u.Format = fmt;                      c.ptr += s_heap_inc; s_dev->CreateUnorderedAccessView(s_out, nullptr, &u, c);
    D3D12_SHADER_RESOURCE_VIEW_DESC sv = {};
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D; sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    sv.Format = fmt;                     c.ptr += s_heap_inc; s_dev->CreateShaderResourceView(s_in, &sv, c);          /* t1 */
    sv.Format = fmt;                     c.ptr += s_heap_inc; s_dev->CreateShaderResourceView(nullptr, &sv, c);       /* t2 */
    sv.Format = fmt;                     c.ptr += s_heap_inc; s_dev->CreateShaderResourceView(s_prev, &sv, c);        /* t3 */
    sv.Format = DXGI_FORMAT_R32_FLOAT;   c.ptr += s_heap_inc; s_dev->CreateShaderResourceView(s_pdz, &sv, c);         /* t4 */
    sv.Format = DXGI_FORMAT_R16G16_FLOAT; c.ptr += s_heap_inc; s_dev->CreateShaderResourceView(s_mvo, &sv, c);        /* t5 */
    s_depth_for = nullptr;
    s_hist_ok = 0;
    fprintf(stderr, "%s buffers ready: render %ux%u in a %ux%u scene target (format %d)%c", TAG, rw, rh, w, h, (int)fmt, NL);
    return 1;
}

void barrier(ID3D12GraphicsCommandList* cl, ID3D12Resource* r, D3D12_RESOURCE_STATES& cur, D3D12_RESOURCE_STATES to)
{
    if (cur == to) return;
    D3D12_RESOURCE_BARRIER b = {};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = cur; b.Transition.StateAfter = to;
    cl->ResourceBarrier(1, &b);
    cur = to;
}
void uav_barrier(ID3D12GraphicsCommandList* cl, ID3D12Resource* r)
{
    D3D12_RESOURCE_BARRIER b = {}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; b.UAV.pResource = r;
    cl->ResourceBarrier(1, &b);
}

int invert4(const float* m, float* o)
{
    double inv[16], a[16];
    for (int i = 0; i < 16; i++) a[i] = m[i];
    inv[0] = a[5]*a[10]*a[15] - a[5]*a[11]*a[14] - a[9]*a[6]*a[15] + a[9]*a[7]*a[14] + a[13]*a[6]*a[11] - a[13]*a[7]*a[10];
    inv[4] = -a[4]*a[10]*a[15] + a[4]*a[11]*a[14] + a[8]*a[6]*a[15] - a[8]*a[7]*a[14] - a[12]*a[6]*a[11] + a[12]*a[7]*a[10];
    inv[8] = a[4]*a[9]*a[15] - a[4]*a[11]*a[13] - a[8]*a[5]*a[15] + a[8]*a[7]*a[13] + a[12]*a[5]*a[11] - a[12]*a[7]*a[9];
    inv[12] = -a[4]*a[9]*a[14] + a[4]*a[10]*a[13] + a[8]*a[5]*a[14] - a[8]*a[6]*a[13] - a[12]*a[5]*a[10] + a[12]*a[6]*a[9];
    inv[1] = -a[1]*a[10]*a[15] + a[1]*a[11]*a[14] + a[9]*a[2]*a[15] - a[9]*a[3]*a[14] - a[13]*a[2]*a[11] + a[13]*a[3]*a[10];
    inv[5] = a[0]*a[10]*a[15] - a[0]*a[11]*a[14] - a[8]*a[2]*a[15] + a[8]*a[3]*a[14] + a[12]*a[2]*a[11] - a[12]*a[3]*a[10];
    inv[9] = -a[0]*a[9]*a[15] + a[0]*a[11]*a[13] + a[8]*a[1]*a[15] - a[8]*a[3]*a[13] - a[12]*a[1]*a[11] + a[12]*a[3]*a[9];
    inv[13] = a[0]*a[9]*a[14] - a[0]*a[10]*a[13] - a[8]*a[1]*a[14] + a[8]*a[2]*a[13] + a[12]*a[1]*a[10] - a[12]*a[2]*a[9];
    inv[2] = a[1]*a[6]*a[15] - a[1]*a[7]*a[14] - a[5]*a[2]*a[15] + a[5]*a[3]*a[14] + a[13]*a[2]*a[7] - a[13]*a[3]*a[6];
    inv[6] = -a[0]*a[6]*a[15] + a[0]*a[7]*a[14] + a[4]*a[2]*a[15] - a[4]*a[3]*a[14] - a[12]*a[2]*a[7] + a[12]*a[3]*a[6];
    inv[10] = a[0]*a[5]*a[15] - a[0]*a[7]*a[13] - a[4]*a[1]*a[15] + a[4]*a[3]*a[13] + a[12]*a[1]*a[7] - a[12]*a[3]*a[5];
    inv[14] = -a[0]*a[5]*a[14] + a[0]*a[6]*a[13] + a[4]*a[1]*a[14] - a[4]*a[2]*a[13] - a[12]*a[1]*a[6] + a[12]*a[2]*a[5];
    inv[3] = -a[1]*a[6]*a[11] + a[1]*a[7]*a[10] + a[5]*a[2]*a[11] - a[5]*a[3]*a[10] - a[9]*a[2]*a[7] + a[9]*a[3]*a[6];
    inv[7] = a[0]*a[6]*a[11] - a[0]*a[7]*a[10] - a[4]*a[2]*a[11] + a[4]*a[3]*a[10] + a[8]*a[2]*a[7] - a[8]*a[3]*a[6];
    inv[11] = -a[0]*a[5]*a[11] + a[0]*a[7]*a[9] + a[4]*a[1]*a[11] - a[4]*a[3]*a[9] - a[8]*a[1]*a[7] + a[8]*a[3]*a[5];
    inv[15] = a[0]*a[5]*a[10] - a[0]*a[6]*a[9] - a[4]*a[1]*a[10] + a[4]*a[2]*a[9] + a[8]*a[1]*a[6] - a[8]*a[2]*a[5];
    const double det = a[0]*inv[0] + a[1]*inv[4] + a[2]*inv[8] + a[3]*inv[12];
    if (!(fabs(det) > 1e-30)) return 0;
    for (int i = 0; i < 16; i++) o[i] = (float)(inv[i] / det);
    return 1;
}

/* The camera's eye (where x = y = w = 0), near and far distances along the view direction and vertical field of
 * view, from its world -> D3D-clip matrix (rows). */
void cam_planes(const Cam& c, float* nearp, float* farp, float* fov, float* eye)
{
    const float* m = c.m;
    double A[3][4] = { { m[0], m[1], m[2], -m[3] }, { m[4], m[5], m[6], -m[7] }, { m[12], m[13], m[14], -m[15] } };
    for (int col = 0; col < 3; col++) {   /* Gaussian elimination with partial pivoting */
        int piv = col;
        for (int r = col + 1; r < 3; r++) if (fabs(A[r][col]) > fabs(A[piv][col])) piv = r;
        if (piv != col) for (int k = 0; k < 4; k++) { double t = A[col][k]; A[col][k] = A[piv][k]; A[piv][k] = t; }
        if (fabs(A[col][col]) < 1e-12) return;
        for (int r = 0; r < 3; r++) if (r != col) {
            const double f = A[r][col] / A[col][col];
            for (int k = col; k < 4; k++) A[r][k] -= f * A[col][k];
        }
    }
    double e[3] = { A[0][3] / A[0][0], A[1][3] / A[1][1], A[2][3] / A[2][2] };
    for (int i = 0; i < 3; i++) eye[i] = (float)e[i];
    const double lw = sqrt((double)m[12] * m[12] + (double)m[13] * m[13] + (double)m[14] * m[14]);
    const double ly = sqrt((double)m[4] * m[4] + (double)m[5] * m[5] + (double)m[6] * m[6]);
    if (lw < 1e-9 || ly < 1e-9) return;
    double f[3] = { m[12] / lw, m[13] / lw, m[14] / lw };   /* view direction: w grows along it */
    const double ze = m[8] * e[0] + m[9] * e[1] + m[10] * e[2] + m[11];
    const double zf = m[8] * f[0] + m[9] * f[1] + m[10] * f[2];
    /* depth(d) = (ze + d zf) / (d lw): 0 at near, 1 at far */
    if (fabs(zf) > 1e-12) { const double n = -ze / zf; if (n > 0) *nearp = (float)n; }
    if (fabs(lw - zf) > 1e-12) { const double fa = ze / (lw - zf); *farp = fa > *nearp ? (float)fa : 1e7f; } else *farp = 1e7f;
    *fov = (float)(2.0 * atan(lw / ly));
    for (int i = 0; i < 3; i++) if (!std::isfinite(eye[i])) eye[i] = 0.0f;
    if (!std::isfinite(*nearp) || *nearp <= 0) *nearp = 1.0f;
    if (!std::isfinite(*farp) || *farp <= *nearp) *farp = 1e7f;
    if (!std::isfinite(*fov) || *fov <= 0) *fov = 1.0f;
}

/* The upscaler for render rw x rh -> output w x h. */
#ifdef PS3RECOMP_FFX
int ffx_create(uint32_t rw, uint32_t rh, uint32_t w, uint32_t h, int mode)
{
    if (s_ffx && s_feat_w == rw && s_feat_h == rh && s_feat_ow == w && s_feat_oh == h && s_feat_mode == mode) return 1;
    if (s_ffx) { p_ffxDestroy(&s_ffx, nullptr); s_ffx = nullptr; }
    ffxCreateBackendDX12Desc be = {};
    be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12; be.device = s_dev;
    ffxCreateContextDescUpscaleVersion ver = {};
    ver.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION; ver.version = FFX_UPSCALER_VERSION;
    ver.header.pNext = &be.header;
    ffxCreateContextDescUpscale cd = {};
    cd.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE; cd.header.pNext = &ver.header;
    /* the scene colour is 8-bit (not tone-mapped yet, but 0..1 and gamma-like); depth 0 near, 1 far (infinite) */
    cd.flags = FFX_UPSCALE_ENABLE_AUTO_EXPOSURE | FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE | FFX_UPSCALE_ENABLE_DEPTH_INFINITE;
    cd.maxRenderSize.width = rw; cd.maxRenderSize.height = rh;
    cd.maxUpscaleSize.width = w; cd.maxUpscaleSize.height = h;
    cd.fpMessage = ffx_message;
    ffxOverrideVersion ov = {};
    {
        uint64_t cnt = 0;
        ffxQueryDescGetVersions q = {};
        q.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS; q.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
        q.device = s_dev; q.outputCount = &cnt;
        if (p_ffxQuery(nullptr, &q.header) == FFX_API_RETURN_OK && cnt > 0 && cnt < 32) {
            uint64_t ids[32] = {0}; const char* names[32] = {0};
            q.versionIds = ids; q.versionNames = names;
            if (p_ffxQuery(nullptr, &q.header) == FFX_API_RETURN_OK) {
                static int logged = 0;
                for (uint64_t i = 0; i < cnt && !logged; i++) fprintf(stderr, "[FSR] provider %llu: %s%c", (unsigned long long)i, names[i] ? names[i] : "?", NL);
                logged = 1;
                if (g.fsr_ver[0])
                    for (uint64_t i = 0; i < cnt; i++)
                        if (names[i] && strstr(names[i], g.fsr_ver)) {
                            ov.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION; ov.versionId = ids[i];
                            ov.header.pNext = cd.header.pNext; cd.header.pNext = &ov.header;
                            fprintf(stderr, "[FSR] FSR_VERSION=%s: using %s%c", g.fsr_ver, names[i], NL);
                            break;
                        }
            }
        }
    }
    const ffxReturnCode_t r = p_ffxCreate(&s_ffx, &cd.header, nullptr);
    if (r != FFX_API_RETURN_OK || !s_ffx) { fail("FSR context creation", r); s_ffx = nullptr; return 0; }
    ffxQueryGetProviderVersion pv = {};
    pv.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
    if (p_ffxQuery(&s_ffx, &pv.header) == FFX_API_RETURN_OK && pv.versionName) s_ffx_provider = pv.versionName;
    s_feat_w = rw; s_feat_h = rh; s_feat_ow = w; s_feat_oh = h; s_feat_mode = mode;
    fprintf(stderr, "[FSR] %s %ux%u -> %ux%u created (provider %s, sharpening %.2f)%c", kFsrName[mode], rw, rh, w, h,
            s_ffx_provider, g.fsr_sharp, NL);
    return 1;
}
#endif
#ifdef PS3RECOMP_NGX
double now_ms();   /* below */
int ngx_create(ID3D12GraphicsCommandList* cl, uint32_t rw, uint32_t rh, uint32_t w, uint32_t h, int mode)
{
    if (s_feature && s_feat_w == rw && s_feat_h == rh && s_feat_ow == w && s_feat_oh == h && s_feat_mode == mode) return 1;
    double waited = 0;
    if (s_warm) {   /* NGX is never called from two threads at once: the warm-up finishes first */
        const double t = now_ms();
        WaitForSingleObject(s_warm, INFINITE);
        CloseHandle(s_warm);
        s_warm = nullptr;
        waited = now_ms() - t;
    }
    const double t0 = now_ms();
    if (s_feature) { NVSDK_NGX_D3D12_ReleaseFeature(s_feature); s_feature = nullptr; }
    static const NVSDK_NGX_PerfQuality_Value pq[4] = { NVSDK_NGX_PerfQuality_Value_DLAA, NVSDK_NGX_PerfQuality_Value_MaxQuality,
        NVSDK_NGX_PerfQuality_Value_Balanced, NVSDK_NGX_PerfQuality_Value_MaxPerf };
    NVSDK_NGX_DLSS_Create_Params cp = {};
    cp.Feature.InWidth = rw; cp.Feature.InHeight = rh;
    cp.Feature.InTargetWidth = w; cp.Feature.InTargetHeight = h;
    cp.Feature.InPerfQualityValue = pq[mode];
    cp.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes | NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;
    if (g.preset) {
        NVSDK_NGX_Parameter_SetUI(s_params, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA, (unsigned)g.preset);
        NVSDK_NGX_Parameter_SetUI(s_params, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality, (unsigned)g.preset);
        NVSDK_NGX_Parameter_SetUI(s_params, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced, (unsigned)g.preset);
        NVSDK_NGX_Parameter_SetUI(s_params, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance, (unsigned)g.preset);
    }
    NVSDK_NGX_Result r = NGX_D3D12_CREATE_DLSS_EXT(cl, 1, 1, &s_feature, s_params, &cp);
    if (NVSDK_NGX_FAILED(r)) { fail("DLSS feature creation", r); s_feature = nullptr; return 0; }
    s_feat_w = rw; s_feat_h = rh; s_feat_ow = w; s_feat_oh = h; s_feat_mode = mode;
    fprintf(stderr, "[DLSS] %s %ux%u -> %ux%u created in %.0f ms (preset %s)", kDlssName[mode], rw, rh, w, h,
            now_ms() - t0, g.preset ? "set" : "default");
    if (waited >= 1.0) fprintf(stderr, ", after waiting %.0f ms for the warm-up", waited);
    fprintf(stderr, "%c", NL);
    return 1;
}

/* DLSS warm-up (DLSS_WARMUP, default on; docs/NOTES.md 2026-11-21 "DLSS start-up freeze"). The first feature
 * creation in a process is where the driver does its one-off work (the model, its kernels); usually quick, but one
 * run took 8.2 s -- on the drawing thread, at the first 3D frame (the title screen), so the picture froze. Here a
 * throwaway feature is created and released at device init, on a thread and a queue of its own, behind the logos
 * and boot's loading; the real creation then finds that work done (and waits for this thread if it is still
 * running). Same mode as the real one, at 1280x720 out. */
DWORD WINAPI ngx_warmup(LPVOID)
{
    const double t0 = now_ms();
    ID3D12CommandQueue* q = nullptr; ID3D12CommandAllocator* a = nullptr; ID3D12GraphicsCommandList* cl = nullptr;
    ID3D12Fence* f = nullptr;
    D3D12_COMMAND_QUEUE_DESC qd = {}; qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    const bool ok = SUCCEEDED(s_dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&q))) &&
                    SUCCEEDED(s_dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a))) &&
                    SUCCEEDED(s_dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, a, nullptr, IID_PPV_ARGS(&cl))) &&
                    SUCCEEDED(s_dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&f)));
    if (!ok) {
        fprintf(stderr, "[DLSS] warm-up: no queue of its own -- skipped (the first frame creates DLSS as before)%c", NL);
    } else {
        static const NVSDK_NGX_PerfQuality_Value pq[4] = { NVSDK_NGX_PerfQuality_Value_DLAA,
            NVSDK_NGX_PerfQuality_Value_MaxQuality, NVSDK_NGX_PerfQuality_Value_Balanced, NVSDK_NGX_PerfQuality_Value_MaxPerf };
        const uint32_t w = 1280, h = 720;
        const float r = ratio_of(g.up);
        const int mode = r < 1.0f ? g.up : 0;
        NVSDK_NGX_DLSS_Create_Params cp = {};
        cp.Feature.InWidth = r < 1.0f ? (uint32_t)lrintf((float)w * r) : w;
        cp.Feature.InHeight = r < 1.0f ? (uint32_t)lrintf((float)h * r) : h;
        cp.Feature.InTargetWidth = w; cp.Feature.InTargetHeight = h;
        cp.Feature.InPerfQualityValue = pq[mode];
        cp.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes | NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;
        NVSDK_NGX_Handle* hnd = nullptr;
        /* A parameter block of its own, so this throwaway feature's settings (1280x720, its flags) are never
         * left in the shared one (s_params) the real feature is created and evaluated with. (Suspected on
         * 2026-11-22 of the soft picture; repeated A/Bs cleared it -- the cause was the skipped logos,
         * docs/NOTES.md "Soft 3D picture with the logos skipped".) */
        NVSDK_NGX_Parameter* wp = nullptr;
        NVSDK_NGX_Result res = NVSDK_NGX_D3D12_GetCapabilityParameters(&wp);
        if (NVSDK_NGX_SUCCEED(res) && wp) res = NGX_D3D12_CREATE_DLSS_EXT(cl, 1, 1, &hnd, wp, &cp);
        const double t_create = now_ms() - t0;
        cl->Close();
        ID3D12CommandList* lists[1] = { cl };
        q->ExecuteCommandLists(1, lists);
        q->Signal(f, 1);
        if (f->GetCompletedValue() < 1) {
            HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (ev && SUCCEEDED(f->SetEventOnCompletion(1, ev))) WaitForSingleObject(ev, 10000);
            if (ev) CloseHandle(ev);
        }
        if (NVSDK_NGX_FAILED(res) || !hnd)
            fprintf(stderr, "[DLSS] warm-up: creation failed (0x%08X); the first frame tries again%c", (unsigned)res, NL);
        else {
            NVSDK_NGX_D3D12_ReleaseFeature(hnd);
            fprintf(stderr, "[DLSS] warm-up: %s created in %.0f ms and released, %.0f ms in all (own thread, own parameters)%c",
                    kDlssName[mode], t_create, now_ms() - t0, NL);
        }
        if (wp) NVSDK_NGX_D3D12_DestroyParameters(wp);
    }
    if (f) f->Release();
    if (cl) cl->Release();
    if (a) a->Release();
    if (q) q->Release();
    return 0;
}
#endif

void bind_compute(ID3D12GraphicsCommandList* cl, const float* k)
{
    ID3D12DescriptorHeap* heaps[] = { s_heap };
    cl->SetDescriptorHeaps(1, heaps);
    cl->SetComputeRootSignature(s_rs);
    cl->SetComputeRoot32BitConstants(0, 44, k, 0);
    D3D12_GPU_DESCRIPTOR_HANDLE g0 = s_heap->GetGPUDescriptorHandleForHeapStart(), g1 = g0, g4 = g0;
    g1.ptr += s_heap_inc; g4.ptr += 4 * (UINT64)s_heap_inc;
    cl->SetComputeRootDescriptorTable(1, g0);
    cl->SetComputeRootDescriptorTable(2, g1);
    cl->SetComputeRootDescriptorTable(3, g4);
}

double now_ms()
{
    static LARGE_INTEGER f; LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
}

/* encode side, per frame */
int s_enc_scene_draws = 0, s_enc_done = 0;
/* the run's steadiness: jitter and the squeeze go on only while the upscaler ran on the frame before, so a frame
 * it misses (no draw read the scene target) is not left jittered or squeezed on screen */
int s_ran_frame = 0, s_steady = 0;
uint32_t s_rec_scene_draws = 0, s_missed = 0, s_missed_logged = 0;

} // namespace

/* ======================================================================= C API */
extern "C" {

int rsx_dlss_hooks_on(void) { cfg_load(); return (g.mode || g.probe) ? 1 : 0; }
int rsx_dlss_wanted(void) { cfg_load(); return g.mode; }
float rsx_dlss_ratio(void) { cfg_load(); return (g.mode && !s_failed) ? ratio_of(g.up) : 1.0f; }
int rsx_dlss_active(void) { return (s_ngx_ok || s_ffx_ok) && !s_failed; }
float rsx_dlss_mip_bias(void)
{
    cfg_load();
    if (!rsx_dlss_active()) return 0.0f;
    static float b = 1e9f;
    if (b > 1e8f) {
        const char* e = getenv("DLSS_MIPBIAS");
        b = (e && *e) ? (float)atof(e) : log2f(ratio_of(g.up)) - (g.up ? 1.0f : 0.0f);
    }
    return b;
}

int rsx_dlss_note_draw(const rsx_dlss_draw* d, float* xf, uint32_t* sc)
{
    (void)sc;
    if (!d) return 0;
    s_mv_pending = 0;
    s_rec_frame = d->frame;
    if (d->depth_test && d->rt_handle && d->z_handle && d->rt_w >= 640 && !d->display) {
        const uint64_t key = ((uint64_t)d->rt_handle << 32) | d->z_handle;
        Vote& v = s_votes[key];
        if (!v.n) { v.rt = d->rt_handle; v.z = d->z_handle; v.rt_off = d->rt_off; v.z_off = d->z_off; v.w = d->rt_w; v.h = d->rt_h; }
        v.n++;
    }
    const int scene = s_scene.rt && d->rt_handle == s_scene.rt;
    if (!scene && d->full && d->rt_w == 1280 && d->rt_h == 720 && s_rec_scene_draws >= 20) s_rec_comp = 1;
    if (g.probe) probe_draw(d, scene, xf);
    if (!scene || !rsx_dlss_active()) return scene;
    s_rec_scene_draws++;
    if (d->depth_test) cam_note(d, xf);
    int ret = 1;
    if (!s_steady) return ret;
    float xf0[8]; memcpy(xf0, xf, sizeof xf0);
    const float r = ratio_of(g.up);
    const float rw = (float)d->rt_w * s_host_scale * r, rh = (float)d->rt_h * s_host_scale * r;
    if (g.jitter && !d->full && rw > 0 && rh > 0) {   /* +jx px right, +jy px down (NDC y is up) */
        float jx, jy; jitter_px(s_jidx, &jx, &jy);
        xf[4] += 2.0f * jx / rw;
        xf[5] -= 2.0f * jy / rh;
    }
    if (r < 1.0f) {   /* the render part: the top-left r x r of the target */
        xf[0] *= r; xf[1] *= r; xf[4] = xf[4] * r + (r - 1.0f); xf[5] = xf[5] * r + (1.0f - r);
        ret |= 2;
    }
    s_mv_pending = 0;
    if (g.mv && g.objmv && d->depth_test && d->depth_write && !d->full)
        obj_motion(d, xf0, xf, (float)d->rt_w * s_host_scale, (float)d->rt_h * s_host_scale, rw, rh);
    return ret;
}

/* The objects' motion target for the engine's motion draws (rsx_dlss_draw_mv in rsx_d3d12_engine.c): made or remade
 * at the scene target's size w x h; *fresh = 1 for the first draw of a frame (the engine clears it to 30000). The
 * state is the engine's to change through *state. */
int rsx_dlss_mv_target(uint32_t w, uint32_t h, ID3D12Resource** res, uint32_t** state, uint64_t* rtv, int* fresh)
{
    if (!rsx_dlss_active() || !s_dev || !w || !h) return 0;
    if (!s_mvo || s_mvo_w != w || s_mvo_h != h) {
        release(s_mvo);
        D3D12_HEAP_PROPERTIES hp = {}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC rd = {};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; rd.Width = w; rd.Height = h; rd.DepthOrArraySize = 1;
        rd.MipLevels = 1; rd.Format = DXGI_FORMAT_R16G16_FLOAT; rd.SampleDesc.Count = 1;
        rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        D3D12_CLEAR_VALUE cv = {}; cv.Format = DXGI_FORMAT_R16G16_FLOAT; cv.Color[0] = 30000.0f;
        if (FAILED(s_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_RENDER_TARGET, &cv, IID_PPV_ARGS(&s_mvo)))) {
            s_mvo = nullptr; return 0;
        }
        s_mvo_st = D3D12_RESOURCE_STATE_RENDER_TARGET;
        if (!s_mvo_rtv) {
            D3D12_DESCRIPTOR_HEAP_DESC hd = {}; hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV; hd.NumDescriptors = 1;
            if (FAILED(s_dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&s_mvo_rtv)))) { release(s_mvo); return 0; }
        }
        s_dev->CreateRenderTargetView(s_mvo, nullptr, s_mvo_rtv->GetCPUDescriptorHandleForHeapStart());
        s_mvo_w = w; s_mvo_h = h; s_mvo_frame = 0xFFFFFFFFu;
        if (s_heap) {   /* t5 */
            D3D12_SHADER_RESOURCE_VIEW_DESC sv = {};
            sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D; sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            sv.Texture2D.MipLevels = 1; sv.Format = DXGI_FORMAT_R16G16_FLOAT;
            D3D12_CPU_DESCRIPTOR_HANDLE c = s_heap->GetCPUDescriptorHandleForHeapStart(); c.ptr += 8 * (SIZE_T)s_heap_inc;
            s_dev->CreateShaderResourceView(s_mvo, &sv, c);
        }
    }
    *fresh = s_mvo_frame != s_jidx;
    s_mvo_frame = s_jidx;
    *res = s_mvo; *state = (uint32_t*)&s_mvo_st; *rtv = s_mvo_rtv->GetCPUDescriptorHandleForHeapStart().ptr;
    return 1;
}

int rsx_dlss_take_mv(float* out40)
{
    if (!s_mv_pending) return 0;
    s_mv_pending = 0;
    memcpy(out40, s_mvcb, sizeof s_mvcb);
    return 1;
}

void rsx_dlss_flip(void)
{
    if (!rsx_dlss_hooks_on()) return;
    const Vote* best = nullptr;
    for (const auto& kv : s_votes) if (!best || kv.second.n > best->n) best = &kv.second;
    {   /* the current target stays while it still takes most of the scene (menus draw two scenes a frame, and the
         * winner of a near tie would change every frame: a new upscaler history each time) */
        auto it = s_votes.find(((uint64_t)s_scene.rt << 32) | s_scene.z);
        if (s_scene.rt && it != s_votes.end() && it->second.n >= 20 && best && best->n * 2 < it->second.n * 3) best = &it->second;
    }
    Scene sc;
    if (best && best->n >= 20) { sc.rt = best->rt; sc.z = best->z; sc.rt_off = best->rt_off; sc.z_off = best->z_off; sc.w = best->w; sc.h = best->h; sc.draws = best->n; }
    if (g.log && (s_rec_frame % 300) == 0) {   /* every vote now and then: which targets a frame draws its scene into */
        for (const auto& kv : s_votes)
            if (kv.second.n >= 10)
                fprintf(stderr, "[DLSS] frame %u votes: colour %u @0x%X %ux%u depth %u @0x%X: %u depth-tested draws%s%c", s_rec_frame,
                        kv.second.rt, kv.second.rt_off, kv.second.w, kv.second.h, kv.second.z, kv.second.z_off, kv.second.n,
                        kv.second.rt == s_scene.rt ? " (scene)" : "", NL);
    }
    if (g.log && (sc.rt != s_scene.rt || sc.z != s_scene.z))
        fprintf(stderr, "[DLSS] scene target: %s (colour %u @0x%X %ux%u, depth %u @0x%X, %u depth-tested draws)%c",
                sc.rt ? "found" : "none", sc.rt, sc.rt_off, sc.w, sc.h, sc.z, sc.z_off, sc.draws, NL);
    if (rsx_dlss_active()) {
        if (s_ran_frame) s_steady = 1;
        else {
            if (s_steady && s_rec_scene_draws >= 20) {
                s_missed++;
                if (s_missed_logged < 8 || g.log) { s_missed_logged++;
                    fprintf(stderr, "%s frame %u: %u scene draws but no draw read the scene target -- the upscaler did not run (%u so far)%c",
                            TAG, s_rec_frame, s_rec_scene_draws, s_missed, NL); }
            }
            s_steady = 0;
        }
    }
    s_ran_frame = 0; s_rec_scene_draws = 0; s_rec_comp = 0; s_veil_mul = 1.0f;
    s_scene = sc;
    s_votes.clear();
    s_cam_votes.clear(); s_cam_total = 0;
    s_objs_prev.swap(s_objs_cur); s_objs_cur.clear(); s_mv_pending = 0;
    s_jidx++;
    s_enc_scene_draws = 0; s_enc_done = 0;
    if (g.probe) {
        if (s_pstate == 1) { probe_write(); s_pstate = 2; s_pd.clear(); }
        else if (s_pstate == 0 && sc.rt) { if (++s_scene_frames >= (uint32_t)g.probe) s_pstate = 1; }
    }
}

uint32_t rsx_dlss_scene_color(void) { return s_scene.rt; }
uint32_t rsx_dlss_scene_depth(void) { return s_scene.z; }

/* Encode side. The engine calls this for every draw record before it encodes it, with the record's target and
 * whether it samples the scene target (the engine resolves views to their surfaces). */
int rsx_dlss_before_draw(uint32_t rt, const uint32_t* tex, uint32_t n)
{
    if (!rsx_dlss_active() || !s_scene.rt || s_enc_done) return 0;
    if (rt == s_scene.rt) { s_enc_scene_draws++; return 0; }
    if (s_enc_scene_draws < 20) return 0;
    for (uint32_t i = 0; i < n; i++) if (tex[i] == s_scene.rt) { s_enc_done = 1; return 1; }
    return 0;
}

void rsx_dlss_device_init(ID3D12Device* dev)
{
    cfg_load();
    if (!g.mode || !dev || s_ngx_ok || s_ffx_ok || s_failed) return;
    s_dev = dev;
    s_jphases = (uint32_t)ceilf(8.0f / (ratio_of(g.up) * ratio_of(g.up)));
    if (s_jphases < 16) s_jphases = 16;
    if (s_jphases > 64) s_jphases = 64;
    if (g.backend) {
#ifdef PS3RECOMP_FFX
        if (!ffx_load()) { fprintf(stderr, "[FSR] -- off%c", NL); s_failed = 1; return; }
        s_ffx_ok = 1;
        fprintf(stderr, "[FSR] ready: %s, jitter %s (%u phases), motion vectors %s%c", kFsrName[g.up],
                g.jitter ? "on" : "off", s_jphases, g.mv ? "on" : "off", NL);
#else
        fprintf(stderr, "[FSR] this build has no AMD FSR (no fsr-sdk folder at build time) -- off%c", NL);
        s_failed = 1;
#endif
        return;
    }
#ifndef PS3RECOMP_NGX
    fprintf(stderr, "[DLSS] this build has no NVIDIA DLSS (no dlss-sdk folder at build time) -- off%c", NL);
    s_failed = 1;
#else
    /* The DLSS model DLL (nvngx_dlss.dll) is looked up next to the exe (the build copies it there) and in
     * ..\..\dlss-sdk\lib\Windows_x86_64\rel (DLSS_DLL_DIR first when set). NGX keeps its logs in the exe folder. */
    static wchar_t data_dir[MAX_PATH], dll_dir[MAX_PATH], ed[MAX_PATH];
    exe_dir(ed);
    wcscpy(data_dir, ed);
    const char* dd = getenv("DLSS_DLL_DIR");
    if (dd && *dd) MultiByteToWideChar(CP_ACP, 0, dd, -1, dll_dir, MAX_PATH);
    else _snwprintf(dll_dir, MAX_PATH, L"%ls\\..\\..\\dlss-sdk\\lib\\Windows_x86_64\\rel", ed);
    static const wchar_t* paths[2];
    if (dd && *dd) { paths[0] = dll_dir; paths[1] = ed; } else { paths[0] = ed; paths[1] = dll_dir; }
    NVSDK_NGX_FeatureCommonInfo fi = {};
    fi.PathListInfo.Path = paths; fi.PathListInfo.Length = 2;
    fi.LoggingInfo.MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_OFF;
    const double t_init = now_ms();
    NVSDK_NGX_Result r = NVSDK_NGX_D3D12_Init_with_ProjectID("4f1e2c6a-7b3d-4e8a-9c51-0d2b6e7f8a14",
        NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0", data_dir, dev, &fi, NVSDK_NGX_Version_API);
    if (NVSDK_NGX_FAILED(r)) { fail("NGX init", r); return; }
    r = NVSDK_NGX_D3D12_GetCapabilityParameters(&s_params);
    if (NVSDK_NGX_FAILED(r) || !s_params) { fail("NGX capability query", r); return; }
    int avail = 0, need_drv = 0; unsigned drv_maj = 0, drv_min = 0;
    NVSDK_NGX_Parameter_GetI(s_params, NVSDK_NGX_Parameter_SuperSampling_Available, &avail);
    NVSDK_NGX_Parameter_GetI(s_params, NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver, &need_drv);
    NVSDK_NGX_Parameter_GetUI(s_params, NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMajor, &drv_maj);
    NVSDK_NGX_Parameter_GetUI(s_params, NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMinor, &drv_min);
    if (!avail) {
        fprintf(stderr, "[DLSS] DLSS is not available on this system%s (min driver %u.%u) -- off%c",
                need_drv ? ": the graphics driver is too old" : "", drv_maj, drv_min, NL);
        s_failed = 1; return;
    }
    s_ngx_ok = 1;
    fprintf(stderr, "[DLSS] NGX ready in %.0f ms: %s, jitter %s (%u phases), motion vectors %s%c", now_ms() - t_init,
            kDlssName[g.up], g.jitter ? "on" : "off", s_jphases, g.mv ? "on" : "off", NL);
    {   /* the first creation's one-off driver work, done now on a thread of its own (ngx_warmup) */
        const char* wu = getenv("DLSS_WARMUP");
        if (!(wu && (*wu == '0' || !_stricmp(wu, "off"))))
            s_warm = CreateThread(nullptr, 0, ngx_warmup, nullptr, 0, nullptr);
    }
#endif
}

void rsx_dlss_run(ID3D12GraphicsCommandList* cl, ID3D12Resource* color, uint32_t* color_state, uint32_t fmt_u,
                  ID3D12Resource* depth, uint32_t* depth_state, uint32_t w, uint32_t h)
{
    s_ran = 0;
    if (!rsx_dlss_active() || !cl || !color || !depth || !w || !h) return;
    /* a frame drawn without jitter or squeeze (the upscaler missed the frame before): it is shown as drawn, and its
     * trigger having been found, the next frame is jittered again */
    if (!s_steady) { s_ran_frame = 1; s_hist_ok = 0; return; }
    const DXGI_FORMAT fmt = (DXGI_FORMAT)fmt_u;
    const float r = ratio_of(g.up);
    const uint32_t rw = r < 1.0f ? (uint32_t)lrintf((float)w * r) : w, rh = r < 1.0f ? (uint32_t)lrintf((float)h * r) : h;
    if (s_scene.w) s_host_scale = (float)w / (float)s_scene.w;
    const int mode = rw < w ? g.up : 0;
    if (!build_pipeline() || !ensure_resources(w, h, rw, rh, fmt)) { fail("resources", 0); return; }
    int ok = 0;
#ifdef PS3RECOMP_FFX
    if (g.backend) ok = ffx_create(rw, rh, w, h, mode);
#endif
#ifdef PS3RECOMP_NGX
    if (!g.backend) ok = ngx_create(cl, rw, rh, w, h, mode);
#endif
    if (!ok) return;
    float jx = 0, jy = 0;
    if (g.jitter) jitter_px(s_jidx, &jx, &jy);
    const Cam cam = cam_current();

    /* 1. colour in: the scene target as the scene left it */
    D3D12_RESOURCE_STATES cst = (D3D12_RESOURCE_STATES)*color_state, zst = (D3D12_RESOURCE_STATES)*depth_state;
    barrier(cl, color, cst, D3D12_RESOURCE_STATE_COPY_SOURCE);
    barrier(cl, s_in, s_in_st, D3D12_RESOURCE_STATE_COPY_DEST);
    cl->CopyResource(s_in, color);
    barrier(cl, s_in, s_in_st, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    /* 2. depth + motion vectors at the render size */
    barrier(cl, depth, zst, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    if (s_depth_for != depth) {   /* the last frame's list may still read the view: rewritten only for a new surface */
        D3D12_SHADER_RESOURCE_VIEW_DESC sv = {};
        sv.Format = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS; sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; sv.Texture2D.MipLevels = 1;
        s_dev->CreateShaderResourceView(depth, &sv, s_heap->GetCPUDescriptorHandleForHeapStart());
        s_depth_for = depth;
    }
    barrier(cl, s_mv, s_mv_st, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    barrier(cl, s_dz, s_dz_st, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    barrier(cl, s_pdz, s_pdz_st, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    float k[44] = {0};
    int mv_on = 0, cut = 0;
    if (g.mv && cam.valid && s_cam_prev.valid && s_hist_ok) {
        float inv[16];
        /* a cut: the camera jumped or turned far more than it has been moving (a menu's or a cutscene's hard cut is
         * 50-300 cm and 5-30 degrees from a standstill; smooth camera work stays under ~2 cm and ~1.3 degrees a
         * frame; docs/NOTES.md 2026-11-16) */
        float e0[3] = {0, 0, 0}, e1[3] = {0, 0, 0}, nn = 0, ff = 0, fv = 0;
        cam_planes(cam, &nn, &ff, &fv, e0); cam_planes(s_cam_prev, &nn, &ff, &fv, e1);
        const float dx = e0[0] - e1[0], dy = e0[1] - e1[1], dz = e0[2] - e1[2];
        const float* a = cam.m + 12; const float* b = s_cam_prev.m + 12;
        const float la = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]), lb = sqrtf(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]);
        const float cosang = (la > 0 && lb > 0) ? (a[0] * b[0] + a[1] * b[1] + a[2] * b[2]) / (la * lb) : 0.0f;
        const float dp = sqrtf(dx * dx + dy * dy + dz * dz);
        const float da = acosf(cosang > 1.0f ? 1.0f : cosang < -1.0f ? -1.0f : cosang) * 57.29578f;
        if (!(dp == dp) || !(da == da) || dp > 20.0f + 10.0f * s_cam_dp || da > 3.0f + 5.0f * s_cam_da) cut = 1;
        s_cam_dp = cut ? 0.0f : dp; s_cam_da = cut ? 0.0f : da;
        if (!cut && invert4(cam.m, inv)) { memcpy(k, inv, 64); memcpy(k + 16, s_cam_prev.m, 64); mv_on = 1; }
    }
    if (cam.valid) {   /* DLSS_CAMLOG=<file>: the camera per frame (eye, view direction, vertical fov) */
        static FILE* cf = (FILE*)1;
        if (cf == (FILE*)1) { const char* e = getenv("DLSS_CAMLOG"); cf = (e && *e) ? fopen(e, "w") : nullptr; }
        if (cf) {
            float nn = 0, ff = 0, fv = 0, ey[3] = {0, 0, 0};
            cam_planes(cam, &nn, &ff, &fv, ey);
            const float* f = cam.m + 12; const float l = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
            fprintf(cf, "%u %.3f %.3f %.3f %.5f %.5f %.5f %.4f %d%c", s_rec_frame, ey[0], ey[1], ey[2], f[0] / l, f[1] / l, f[2] / l, fv, cut, NL);
            fflush(cf);
        }
    }
    k[32] = (float)rw; k[33] = (float)rh; k[34] = jx; k[35] = jy;
    k[36] = mv_on ? (g.mvfix ? 2.0f : 1.0f) : 0.0f; k[37] = (float)g.debug_mv; k[38] = s_prev_jx; k[39] = s_prev_jy;
    k[40] = (float)w; k[41] = (float)h;
    k[42] = (s_mvo && s_mvo_frame == s_jidx && s_mvo_w == w && s_mvo_h == h) ? 1.0f : 0.0f;
    if (s_mvo) barrier(cl, s_mvo, s_mvo_st, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    bind_compute(cl, k);
    cl->SetPipelineState(s_pso_mv);
    cl->Dispatch((rw + 7) / 8, (rh + 7) / 8, 1);
    uav_barrier(cl, s_mv); uav_barrier(cl, s_dz);
    barrier(cl, depth, zst, (D3D12_RESOURCE_STATES)*depth_state);
    *depth_state = (uint32_t)zst;
    barrier(cl, s_mv, s_mv_st, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    barrier(cl, s_dz, s_dz_st, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    /* 3. the upscaler: vectors in render pixels, from this frame to the last; jitter in render pixels */
    barrier(cl, s_out, s_out_st, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    const int reset = (s_hist_ok && !cut) ? 0 : 1;
    if (reset && g.log) fprintf(stderr, "%s frame %u: history reset (%s)%c", TAG, s_rec_frame,
                                cut ? "camera cut" : !s_hist_ok ? "no history" : "?", NL);
    static double t0 = 0;
    const double t = now_ms();
    float dt_ms = t0 > 0 ? (float)(t - t0) : 16.7f;
    if (dt_ms > 100.0f) dt_ms = 100.0f;
    t0 = t;
    float nearp = 20.0f, farp = 1e7f, fov = 1.0f, eye[3] = {0, 0, 0};
    if (cam.valid) cam_planes(cam, &nearp, &farp, &fov, eye);
    { static int n = 0; if (cam.valid && n++ == 0)
        fprintf(stderr, "%s camera: near %.2f, far %.0f, vertical fov %.1f deg, eye (%.1f %.1f %.1f)%s%c", TAG, nearp, farp,
                fov * 57.29578f, eye[0], eye[1], eye[2], cam.pos_ok ? " (c467 agrees below)" : "", NL);
      if (cam.valid && n == 1 && cam.pos_ok) fprintf(stderr, "%s camera: c467 = (%.1f %.1f %.1f)%c", TAG, cam.pos[0], cam.pos[1], cam.pos[2], NL); }
    int up_ok = 1;
#ifdef PS3RECOMP_FFX
    if (g.backend) {
        ffxDispatchDescUpscale d = {};
        d.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
        d.commandList = cl;
        d.color = ffxApiGetResourceDX12(s_in, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        d.depth = ffxApiGetResourceDX12(s_dz, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        d.motionVectors = ffxApiGetResourceDX12(s_mv, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        d.output = ffxApiGetResourceDX12(s_out, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
        d.jitterOffset.x = g.jsign * jx; d.jitterOffset.y = g.jsign * jy;
        d.motionVectorScale.x = 1.0f; d.motionVectorScale.y = 1.0f;
        d.renderSize.width = rw; d.renderSize.height = rh;
        d.upscaleSize.width = w; d.upscaleSize.height = h;
        d.enableSharpening = g.fsr_sharp > 0.0f; d.sharpness = g.fsr_sharp;
        d.frameTimeDelta = dt_ms; d.preExposure = 1.0f; d.reset = reset != 0;
        d.cameraNear = nearp; d.cameraFar = farp; d.cameraFovAngleVertical = fov;
        d.viewSpaceToMetersFactor = 0.01f;   /* the game works in centimetres */
        d.flags = FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB;
        const ffxReturnCode_t rc = p_ffxDispatch(&s_ffx, &d.header);
        if (rc != FFX_API_RETURN_OK) { static int n = 0; if (n++ < 5) fprintf(stderr, "[FSR] dispatch failed (%u)%c", (unsigned)rc, NL); up_ok = 0; }
    }
#endif
#ifdef PS3RECOMP_NGX
    if (!g.backend) {
        NVSDK_NGX_D3D12_DLSS_Eval_Params ep = {};
        ep.Feature.pInColor = s_in; ep.Feature.pInOutput = s_out;
        ep.pInDepth = s_dz; ep.pInMotionVectors = s_mv;
        ep.InJitterOffsetX = g.jsign * jx; ep.InJitterOffsetY = g.jsign * jy;
        ep.InRenderSubrectDimensions.Width = rw; ep.InRenderSubrectDimensions.Height = rh;
        ep.InReset = reset;
        ep.InMVScaleX = 1.0f; ep.InMVScaleY = 1.0f;
        ep.InFrameTimeDeltaInMsec = dt_ms;
        NVSDK_NGX_Result rc = NGX_D3D12_EVALUATE_DLSS_EXT(cl, s_feature, s_params, &ep);
        if (NVSDK_NGX_FAILED(rc)) { static int n = 0; if (n++ < 5) fprintf(stderr, "[DLSS] evaluate failed (0x%X)%c", (unsigned)rc, NL); up_ok = 0; }
    }
#endif
    if (!up_ok) {   /* the scene target stays as it was (aliased, or squeezed when upscaling) */
        s_hist_ok = 0;
        barrier(cl, color, cst, (D3D12_RESOURCE_STATES)*color_state);
        *color_state = (uint32_t)cst;
        return;
    }
    if (g.debug_mv) {
        bind_compute(cl, k);
        cl->SetPipelineState(s_pso_dbg);
        barrier(cl, s_mv, s_mv_st, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        barrier(cl, s_dz, s_dz_st, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (s_prev) barrier(cl, s_prev, s_prev_st, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        uav_barrier(cl, s_out);
        cl->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
        uav_barrier(cl, s_out);
        if (s_prev) {
            barrier(cl, s_prev, s_prev_st, D3D12_RESOURCE_STATE_COPY_DEST);
            barrier(cl, s_in, s_in_st, D3D12_RESOURCE_STATE_COPY_SOURCE);
            cl->CopyResource(s_prev, s_in);
        }
        barrier(cl, s_mv, s_mv_st, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        barrier(cl, s_dz, s_dz_st, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    /* 4. the result back into the scene target; this frame's depth becomes the next one's "last frame" */
    barrier(cl, s_out, s_out_st, D3D12_RESOURCE_STATE_COPY_SOURCE);
    barrier(cl, color, cst, D3D12_RESOURCE_STATE_COPY_DEST);
    cl->CopyResource(color, s_out);
    *color_state = (uint32_t)cst;
    barrier(cl, s_pdz, s_pdz_st, D3D12_RESOURCE_STATE_COPY_DEST);
    barrier(cl, s_dz, s_dz_st, D3D12_RESOURCE_STATE_COPY_SOURCE);
    cl->CopyResource(s_pdz, s_dz);
    barrier(cl, s_dz, s_dz_st, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    s_prev_jx = jx; s_prev_jy = jy;
    s_last_reset = reset; s_last_dt = dt_ms;
    s_cam_prev = cam;
    s_hist_ok = 1;
    s_ran = 1; s_ran_frame = 1; s_run_jx = jx; s_run_jy = jy; s_run_cam = cam; s_run_rw = rw; s_run_rh = rh;
    { static int n = 0; if (n++ == 0) fprintf(stderr, "%s first %s frame (%u scene draws, %ux%u -> %ux%u, camera %s)%c",
                                              TAG, name_of(mode), s_enc_scene_draws, rw, rh, w, h, cam.valid ? "found" : "NOT found", NL); }
    if (g.log) {
        static double last = 0;
        if (t - last > 2000.0) {
            last = t;
            fprintf(stderr, "%s frame: camera %s (%zu matrices among %u draws), vectors %s%s, reset %d, jitter (%.2f %.2f)%c", TAG,
                    cam.valid ? "found" : "NOT found", s_cam_votes.size(), s_cam_total,
                    mv_on ? "camera" : "zero", cut ? " (cut)" : "", reset, jx, jy, NL);
        }
    }
}

/* ---------------------------------------------------------------- frame generation */
#ifdef PS3RECOMP_FFX
/* DLSS_FGGRAB=<prefix>: touching <prefix>.req grabs the next 8 frame-generation dispatches: each one's generated
 * frame and the real frame after it, as <prefix>_NN_gen.ppm / _real.ppm (what reaches the screen, generated frames
 * included: a frame grab of the game sees only its own frames). Read back a second later. */
namespace {
struct FgGrab { ID3D12Resource* rb[16] = {}; uint32_t w = 0, h = 0, pitch = 0; int n = 0, armed = 0, left = 0, wait = 0; };
FgGrab s_fgg;
D3D12_RESOURCE_STATES ffx_to_d3d(uint32_t st)
{
    if (st & FFX_API_RESOURCE_STATE_UNORDERED_ACCESS) return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    if (st & FFX_API_RESOURCE_STATE_RENDER_TARGET) return D3D12_RESOURCE_STATE_RENDER_TARGET;
    if (st & FFX_API_RESOURCE_STATE_COPY_SRC) return D3D12_RESOURCE_STATE_COPY_SOURCE;
    if (st & FFX_API_RESOURCE_STATE_COPY_DEST) return D3D12_RESOURCE_STATE_COPY_DEST;
    D3D12_RESOURCE_STATES r = D3D12_RESOURCE_STATE_COMMON;
    if (st & FFX_API_RESOURCE_STATE_COMPUTE_READ) r = (D3D12_RESOURCE_STATES)(r | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    if (st & FFX_API_RESOURCE_STATE_PIXEL_READ) r = (D3D12_RESOURCE_STATES)(r | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    return r;
}
void fgg_copy(ID3D12GraphicsCommandList* cl, const FfxApiResource& src, ID3D12Resource* dst)
{
    ID3D12Resource* res = (ID3D12Resource*)src.resource;
    if (!res || !dst) return;
    D3D12_RESOURCE_STATES st = ffx_to_d3d(src.state);
    const D3D12_RESOURCE_STATES orig = st;
    barrier(cl, res, st, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION d = {}, sl = {};
    d.pResource = dst; d.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    d.PlacedFootprint.Footprint.Format = res->GetDesc().Format;
    d.PlacedFootprint.Footprint.Width = s_fgg.w; d.PlacedFootprint.Footprint.Height = s_fgg.h;
    d.PlacedFootprint.Footprint.Depth = 1; d.PlacedFootprint.Footprint.RowPitch = s_fgg.pitch;
    sl.pResource = res; sl.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; sl.SubresourceIndex = 0;
    cl->CopyTextureRegion(&d, 0, 0, 0, &sl, nullptr);
    barrier(cl, res, st, orig);
}
void fgg_dispatch(ffxDispatchDescFrameGeneration* p)
{
    if (!s_fgg.armed || s_fgg.left <= 0 || !p->commandList || !p->outputs[0].resource) return;
    ID3D12Resource* out = (ID3D12Resource*)p->outputs[0].resource;
    const D3D12_RESOURCE_DESC od = out->GetDesc();
    if (!s_fgg.rb[0]) {
        s_fgg.w = (uint32_t)od.Width; s_fgg.h = od.Height; s_fgg.pitch = (s_fgg.w * 4 + 255) & ~255u;
        D3D12_HEAP_PROPERTIES hp = {}; hp.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC rd = {}; rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; rd.Width = (UINT64)s_fgg.pitch * s_fgg.h;
        rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1; rd.SampleDesc.Count = 1; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        for (int i = 0; i < 16; i++)
            if (FAILED(s_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&s_fgg.rb[i])))) { s_fgg.armed = 0; return; }
    }
    ID3D12GraphicsCommandList* cl = (ID3D12GraphicsCommandList*)p->commandList;
    const int k = s_fgg.n;
    fgg_copy(cl, p->outputs[0], s_fgg.rb[2 * k]);      /* generated */
    fgg_copy(cl, p->presentColor, s_fgg.rb[2 * k + 1]); /* the real frame it leads into */
    s_fgg.n++; s_fgg.left--;
    if (s_fgg.left == 0) s_fgg.wait = 60;
}
void fgg_tick()   /* walker thread, at each present */
{
    static const char* pre = (const char*)1;
    if (pre == (const char*)1) { pre = getenv("DLSS_FGGRAB"); if (pre && !*pre) pre = nullptr; }
    if (!pre) return;
    char path[1024];
    if (!s_fgg.armed) {
        snprintf(path, sizeof path, "%s.req", pre);
        if (FILE* f = fopen(path, "rb")) { fclose(f); remove(path); s_fgg.armed = 1; s_fgg.left = 8; s_fgg.n = 0; }
        return;
    }
    if (s_fgg.left > 0 || s_fgg.wait <= 0 || --s_fgg.wait > 0) return;
    for (int i = 0; i < 2 * s_fgg.n; i++) {
        void* m = nullptr; D3D12_RANGE rr = { 0, (SIZE_T)s_fgg.pitch * s_fgg.h };
        if (FAILED(s_fgg.rb[i]->Map(0, &rr, &m)) || !m) continue;
        snprintf(path, sizeof path, "%s_%02d_%s.ppm", pre, i / 2, (i & 1) ? "real" : "gen");
        if (FILE* f = fopen(path, "wb")) {
            fprintf(f, "P6%c%u %u%c255%c", NL, s_fgg.w, s_fgg.h, NL, NL);
            std::vector<unsigned char> row(s_fgg.w * 3);
            for (uint32_t y = 0; y < s_fgg.h; y++) {
                const unsigned char* src = (const unsigned char*)m + (size_t)y * s_fgg.pitch;
                for (uint32_t x = 0; x < s_fgg.w; x++) { row[x * 3] = src[x * 4]; row[x * 3 + 1] = src[x * 4 + 1]; row[x * 3 + 2] = src[x * 4 + 2]; }
                fwrite(row.data(), 1, row.size(), f);
            }
            fclose(f);
        }
        D3D12_RANGE none = { 0, 0 };
        s_fgg.rb[i]->Unmap(0, &none);
    }
    fprintf(stderr, "[FSR] DLSS_FGGRAB: wrote %d generated + real frame pairs%c", s_fgg.n, NL);
    s_fgg.armed = 0;
}
} // namespace

static ffxReturnCode_t fg_dispatch(ffxDispatchDescFrameGeneration* params, void* ctx)
{
    const ffxReturnCode_t r = p_ffxDispatch((ffxContext*)ctx, &params->header);
    fgg_dispatch(params);
    return r;
}
#endif

void rsx_dlss_note_veil(float a)
{
    if (a > 0.0f && a < 1.0f && s_rec_comp) s_veil_mul *= 1.0f - a;   /* only after the composite (the HUD-less image) */
}

int rsx_dlss_offer_hudless(ID3D12GraphicsCommandList* cl, ID3D12Resource* res, uint32_t* state, uint32_t fmt_u,
                           uint32_t w, uint32_t h)
{
#ifdef PS3RECOMP_FFX
    static int off = -1;   /* DLSS_HUDLESS=0: frame generation without it (A/B) */
    if (off < 0) { const char* e = getenv("DLSS_HUDLESS"); off = e && *e == '0'; }
    if (off || !s_fg || !s_ran || s_hud_ok || !cl || !res || !state) return 0;
    const DXGI_FORMAT fmt = (DXGI_FORMAT)fmt_u;
    if (fmt != DXGI_FORMAT_R8G8B8A8_UNORM) return 0;
    if (!s_hud || s_hud_w != w || s_hud_h != h || s_hud_fmt != fmt) {
        release(s_hud);
        s_hud = make_tex(fmt, w, h, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
        if (!s_hud) return 0;
        s_hud_st = D3D12_RESOURCE_STATE_COPY_DEST; s_hud_w = w; s_hud_h = h; s_hud_fmt = fmt;
        if (build_scale()) {
            D3D12_UNORDERED_ACCESS_VIEW_DESC u = {}; u.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D; u.Format = fmt;
            s_dev->CreateUnorderedAccessView(s_hud, nullptr, &u, s_hud_heap->GetCPUDescriptorHandleForHeapStart());
        }
    }
    D3D12_RESOURCE_STATES st = (D3D12_RESOURCE_STATES)*state;
    barrier(cl, res, st, D3D12_RESOURCE_STATE_COPY_SOURCE);
    barrier(cl, s_hud, s_hud_st, D3D12_RESOURCE_STATE_COPY_DEST);
    cl->CopyResource(s_hud, res);
    *state = (uint32_t)st;
    s_hud_ok = 1;
    return 1;
#else
    (void)cl; (void)res; (void)state; (void)fmt_u; (void)w; (void)h;
    return 0;
#endif
}

void rsx_dlss_present(ID3D12GraphicsCommandList* cl, uint32_t out_w, uint32_t out_h)
{
    const int ran = s_ran;
    s_ran = 0;
    const int hud = s_hud_ok;
    s_hud_ok = 0;
#ifdef PS3RECOMP_FFX
    if (!s_fg || !s_fg_swap || !cl) return;
    fgg_tick();
    s_fg_frame++;
    if (g.log) {   /* DLSS_LOG: presents the swap chain made (real + generated) against the game's frames */
        static double t0 = 0; static UINT pc0 = 0; static uint64_t f0 = 0;
        const double t = now_ms();
        UINT pc = 0; s_fg_swap->GetLastPresentCount(&pc);
        if (t0 == 0) { t0 = t; pc0 = pc; f0 = s_fg_frame; }
        else if (t - t0 >= 2000.0) {
            const double secs = (t - t0) / 1000.0;
            fprintf(stderr, "[FSR] frame generation: %.1f game frames/s, %.1f presents/s%c",
                    (double)(s_fg_frame - f0) / secs, (double)(pc - pc0) / secs, NL);
            t0 = t; pc0 = pc; f0 = s_fg_frame;
        }
    }
    /* not across a cut (or the first frame of a run): a frame blended from two unrelated shots is a flash */
    const int on = ran && s_dz && s_mv && !s_last_reset;
    ffxConfigureDescFrameGeneration c = {};
    c.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
    c.swapChain = s_fg_swap;
    c.frameGenerationCallback = fg_dispatch; c.frameGenerationCallbackUserContext = &s_fg;
    c.frameGenerationEnabled = on != 0;
    c.allowAsyncWorkloads = false;
    c.generationRect.left = 0; c.generationRect.top = 0;
    c.generationRect.width = (int32_t)out_w; c.generationRect.height = (int32_t)out_h;
    c.frameID = s_fg_frame;
    const float veil = s_veil_mul;
    s_veil_mul = 1.0f;
    if (on && hud && s_hud && s_hud_w == out_w && s_hud_h == out_h) {
        if (veil < 0.999f && s_pso_scale) {   /* the frame's veil / fade, on the HUD-less image too */
            barrier(cl, s_hud, s_hud_st, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            const float k4[4] = { veil, 0, 0, 0 };
            ID3D12DescriptorHeap* hp[] = { s_hud_heap };
            cl->SetDescriptorHeaps(1, hp);
            cl->SetComputeRootSignature(s_rs_scale);
            cl->SetComputeRoot32BitConstants(0, 4, k4, 0);
            cl->SetComputeRootDescriptorTable(1, s_hud_heap->GetGPUDescriptorHandleForHeapStart());
            cl->SetPipelineState(s_pso_scale);
            cl->Dispatch((s_hud_w + 7) / 8, (s_hud_h + 7) / 8, 1);
            uav_barrier(cl, s_hud);
        }
        barrier(cl, s_hud, s_hud_st, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        c.HUDLessColor = ffxApiGetResourceDX12(s_hud, FFX_API_RESOURCE_STATE_COMPUTE_READ);
        static int n = 0; if (n++ == 0) fprintf(stderr, "[FSR] frame generation: HUD-less image in use (%ux%u)%c", out_w, out_h, NL);
    } else if (on && hud && s_hud) {
        static int n = 0; if (n++ == 0) fprintf(stderr, "[FSR] frame generation: HUD-less image %ux%u is not the window's %ux%u -- UI not protected%c",
                                               s_hud_w, s_hud_h, out_w, out_h, NL);
    }
    ffxReturnCode_t r = p_ffxConfigure(&s_fg, &c.header);
    if (r != FFX_API_RETURN_OK) { static int n = 0; if (n++ < 5) fprintf(stderr, "[FSR] frame generation configure failed (%u)%c", (unsigned)r, NL); return; }
    if (!on) return;
    barrier(cl, s_dz, s_dz_st, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    barrier(cl, s_mv, s_mv_st, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    float nearp = 20.0f, farp = 1e7f, fov = 1.0f, eye[3] = {0, 0, 0};
    if (s_run_cam.valid) cam_planes(s_run_cam, &nearp, &farp, &fov, eye);
    ffxDispatchDescFrameGenerationPrepareV2 d = {};
    d.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
    d.frameID = s_fg_frame; d.flags = 0; d.commandList = cl;
    d.renderSize.width = s_run_rw; d.renderSize.height = s_run_rh;
    d.jitterOffset.x = g.jsign * s_run_jx; d.jitterOffset.y = g.jsign * s_run_jy;
    d.motionVectorScale.x = 1.0f; d.motionVectorScale.y = 1.0f;
    d.frameTimeDelta = s_last_dt; d.reset = s_last_reset != 0;
    d.cameraNear = nearp; d.cameraFar = farp; d.cameraFovAngleVertical = fov; d.viewSpaceToMetersFactor = 0.01f;
    d.depth = ffxApiGetResourceDX12(s_dz, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    d.motionVectors = ffxApiGetResourceDX12(s_mv, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    if (s_run_cam.valid) {   /* axes from the camera's rows (right, up, forward), position its eye */
        const float* m = s_run_cam.m;
        const float* rows[3] = { m, m + 4, m + 12 };
        float* outs[3] = { d.cameraRight, d.cameraUp, d.cameraForward };
        for (int k = 0; k < 3; k++) {
            const float l = sqrtf(rows[k][0] * rows[k][0] + rows[k][1] * rows[k][1] + rows[k][2] * rows[k][2]);
            for (int i = 0; i < 3; i++) outs[k][i] = l > 1e-9f ? rows[k][i] / l : 0.0f;
        }
        for (int i = 0; i < 3; i++) d.cameraPosition[i] = eye[i];
    }
    r = p_ffxDispatch(&s_fg, &d.header);
    if (r != FFX_API_RETURN_OK) { static int n = 0; if (n++ < 5) fprintf(stderr, "[FSR] frame generation prepare failed (%u)%c", (unsigned)r, NL); }
    { static int n = 0; if (n++ == 0) fprintf(stderr, "[FSR] frame generation running (%s)%c", s_fg_provider, NL); }
#else
    (void)ran; (void)cl; (void)out_w; (void)out_h;
#endif
}

int rsx_dlss_wrap_swapchain(void** swap3, ID3D12CommandQueue* queue, uint32_t w, uint32_t h)
{
    cfg_load();
#ifdef PS3RECOMP_FFX
    if (!g.fg) return 0;
    if (!rsx_dlss_active()) { static int n = 0; if (n++ == 0) fprintf(stderr, "[FSR] frame generation needs DLSS or FSR on (their depth and motion vectors) -- off%c", NL); return 0; }
    if (!swap3 || !*swap3 || !queue || !ffx_load()) return 0;
    IDXGISwapChain3* sc3 = (IDXGISwapChain3*)*swap3;
    DXGI_SWAP_CHAIN_DESC1 desc = {};
    sc3->GetDesc1(&desc);
    IDXGISwapChain4* sc4 = nullptr;
    if (FAILED(sc3->QueryInterface(IID_PPV_ARGS(&sc4))) || !sc4) return 0;
    sc3->Release();
    *swap3 = nullptr;
    ffxCreateContextDescFrameGenerationSwapChainVersionDX12 v = {};
    v.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_VERSION_DX12;
    v.version = FFX_FRAMEGENERATION_SWAPCHAIN_DX12_VERSION;
    ffxCreateContextDescFrameGenerationSwapChainWrapDX12 wr = {};
    wr.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_WRAP_DX12; wr.header.pNext = &v.header;
    wr.swapchain = &sc4; wr.gameQueue = queue;
    ffxReturnCode_t r = p_ffxCreate(&s_fg_sc, &wr.header, nullptr);
    const int wrapped = r == FFX_API_RETURN_OK && sc4;
    if (!wrapped) fprintf(stderr, "[FSR] frame generation swap chain failed (%u) -- frame generation off%c", (unsigned)r, NL);
    if (!sc4) return -1;
    IDXGISwapChain3* out = nullptr;
    if (FAILED(sc4->QueryInterface(IID_PPV_ARGS(&out))) || !out) { sc4->Release(); return -1; }
    *swap3 = out;
    if (!wrapped) { sc4->Release(); s_fg_sc = nullptr; return 0; }
    s_fg_swap = sc4;

    ffxCreateBackendDX12Desc be = {};
    be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12; be.device = s_dev;
    ffxCreateContextDescFrameGenerationVersion fv = {};
    fv.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION; fv.version = FFX_FRAMEGENERATION_VERSION;
    fv.header.pNext = &be.header;
    ffxCreateContextDescFrameGenerationHudless hl = {};   /* the HUD-less image (rsx_dlss_offer_hudless) */
    hl.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_HUDLESS;
    hl.hudlessBackBufferFormat = FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
    hl.header.pNext = &fv.header;
    ffxCreateContextDescFrameGeneration fd = {};
    fd.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION; fd.header.pNext = &hl.header;
    fd.flags = FFX_FRAMEGENERATION_ENABLE_DEPTH_INFINITE;
    fd.displaySize.width = w; fd.displaySize.height = h;
    fd.maxRenderSize.width = w; fd.maxRenderSize.height = h;
    fd.backBufferFormat = ffxApiGetSurfaceFormatDX12(desc.Format);
    r = p_ffxCreate(&s_fg, &fd.header, nullptr);
    if (r != FFX_API_RETURN_OK || !s_fg) {
        fprintf(stderr, "[FSR] frame generation context failed (%u) -- the swap chain stays, generation off%c", (unsigned)r, NL);
        s_fg = nullptr;
        return 1;
    }
    s_fg_w = w; s_fg_h = h;
    ffxQueryGetProviderVersion pv = {};
    pv.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
    if (p_ffxQuery(&s_fg, &pv.header) == FFX_API_RETURN_OK && pv.versionName) s_fg_provider = pv.versionName;
    fprintf(stderr, "[FSR] frame generation ready: provider %s, %ux%u output%c", s_fg_provider, w, h, NL);
    return 1;
#else
    (void)swap3; (void)queue; (void)w; (void)h;
    if (g.fg) fprintf(stderr, "[FSR] FSR_FG=1, but this build has no AMD FSR (no fsr-sdk folder at build time) -- off%c", NL);
    return 0;
#endif
}

void rsx_dlss_swapchain_release(int phase)
{
#ifdef PS3RECOMP_FFX
    if (phase == 0) {
        if (s_fg) { p_ffxDestroy(&s_fg, nullptr); s_fg = nullptr; }
        if (s_fg_swap) { s_fg_swap->Release(); s_fg_swap = nullptr; }
    } else if (s_fg_sc) { p_ffxDestroy(&s_fg_sc, nullptr); s_fg_sc = nullptr; }
#else
    (void)phase;
#endif
}

int rsx_dlss_fg_on(void)
{
#ifdef PS3RECOMP_FFX
    return s_fg != nullptr;
#else
    return 0;
#endif
}

void rsx_dlss_set_scale(float host_scale) { if (host_scale > 0) s_host_scale = host_scale; }

} // extern "C"
