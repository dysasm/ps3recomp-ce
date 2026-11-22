/* Temporal anti-aliasing / upscaling and frame generation for the D3D12 draw engine (rsx_dlss.cpp):
 * NVIDIA DLSS / DLAA, AMD FSR 3.1 / FSR 4 (AMD's loader picks by GPU) and AMD FSR frame generation.
 *
 * Ported from the inFAMOUS ps3recomp fork's rsx_dlss.cpp (same toolkit lineage: D3D12, camera reprojection
 * motion vectors from depth, a zero-motion fallback for what moves with the camera, Halton jitter, FSR frame
 * generation through AMD's swap chain proxy), fitted to the register-file draw engine and to a title that
 * renders its 3D scene into an off-screen target and post-processes it (tone map, bloom, colour filter) on
 * the way to the display buffer, where the HUD is drawn:
 *
 *   - the SCENE TARGET is found by votes: the colour target (with its depth target) that took the most
 *     depth-tested draws in the last frame. Draws into it get the sub-pixel jitter in their viewport epilogue
 *     (record time, rsx_dlss_note_draw).
 *   - the upscaler runs IN PLACE on that target, right before the first later draw that reads it (the start
 *     of the post chain): the scene colour and depth go in, the anti-aliased (or upscaled) image is written
 *     back into the same target, and the title's own post-processing and HUD follow untouched. So the HUD
 *     never goes through DLSS / FSR, and no HUD merge is needed.
 *   - upscaling modes (DLSS / FSR Quality, Balanced, Performance) render the scene draws into the top-left
 *     part of the target (render size = target size x the mode's ratio: viewport and scissor scaled), and the
 *     upscaler fills the whole target from it.
 *   - the camera (for the motion vectors and FSR's camera parameters) comes from the scene draws' transform
 *     constants (see rsx_dlss.cpp, "camera").
 *   - frame generation (FSR_FG=1) wraps the window's swap chain in AMD's proxy, which presents a generated
 *     frame between every two real ones (the game's logic and rendering stay at their own rate). It reuses
 *     the frame's depth and motion vectors, and is off for frames without a scene (menus, loading, video).
 *
 * Build: needs the SDKs next to the checkout (dlss-sdk/, fsr-sdk/; see the toolkit CMakeLists). Without them
 * this file still builds, the probe works and DLSS / FSR report themselves unavailable.
 *
 * Env (the port's launcher writes UPSCALER / FSR_FG; the rest are for testing):
 *   UPSCALER=off|dlaa|dlss_quality|dlss_balanced|dlss_performance|fsr_native|fsr_quality|fsr_balanced|fsr_performance
 *   DLSS=1 [DLSS_MODE=dlaa|quality|balanced|performance]   FSR=1 [FSR_MODE=native|quality|balanced|performance]
 *   FSR_FG=1                frame generation (with DLSS or FSR on)
 *   DLSS_PRESET=<letter>    DLSS model (default: DLSS picks)
 *   FSR_SHARPNESS=<0..1>    FSR's own sharpening (default 0)
 *   FSR_VERSION=<text>      the FSR provider whose name contains it (e.g. 3.1)
 *   DLSS_JITTER=0, DLSS_MV=0, DLSS_MVFIX=0   debug: no jitter, zero vectors, camera vectors only
 *   DLSS_JSIGN=-1           flip the jitter sign reported to the upscaler
 *   DLSS_DEBUG=mv|depth|warp|nowarp|zcheck   show the motion vectors / depth / reprojection error / which vector
 *   DLSS_PROBE=<n>          write one scene frame's draws and vertex constants (dlss_probe.txt + dlss_probe_vs_*.hlsl
 *                           in the working directory) after n frames with a scene
 *   DLSS_LOG=1              camera and scene-target findings every 2 s
 *   DLSS_DLL_DIR, FSR_DLL_DIR  where nvngx_dlss.dll / amd_fidelityfx_loader_dx12.dll are (default: next to the exe,
 *                           then ..\..\dlss-sdk\lib\Windows_x86_64\rel / ..\..\fsr-sdk\Kits\FidelityFX\signedbin)
 */
#ifndef RSX_DLSS_H
#define RSX_DLSS_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct ID3D12Device;
struct ID3D12GraphicsCommandList;
struct ID3D12Resource;
struct ID3D12CommandQueue;

/* ---- configuration (any thread, after the environment is final) ---- */
int   rsx_dlss_hooks_on(void);       /* an upscaler, frame generation or the probe is configured */
int   rsx_dlss_wanted(void);         /* an upscaler is configured (it may still turn out unavailable) */
float rsx_dlss_ratio(void);          /* render share of the scene target per axis: 1 for DLAA / Native AA */
float rsx_dlss_mip_bias(void);       /* add to the scene's mipmapped samplers' LOD bias (0 when off) */

/* ---- record side: the draw engine, once per draw (FIFO walker thread) ---- */
typedef struct rsx_dlss_draw {
    uint32_t frame;                  /* the engine's frame counter */
    uint32_t rt_handle, rt_off, rt_w, rt_h;   /* first colour target: backend handle, guest offset, guest size */
    uint32_t z_handle, z_off;        /* depth target (0 = none) */
    uint32_t depth_test, depth_write, blend, full, nverts;
    uint32_t display;                /* the colour target is a display buffer (never the scene target) */
    uint64_t vs_hash, fp_hash;
    const char* vs_src;              /* decompiled vertex program (may be NULL) */
    const uint32_t* cuse;            /* 16 words: transform constants the program reads (NULL = unknown) */
    const float* consts;             /* 512 x float4 transform constants */
} rsx_dlss_draw;
/* xf: the 8-float viewport epilogue (posscale.xyzw, posoffset.xyzw, NDC). Adds the jitter (and the render-size
 * squeeze when upscaling) for a draw into the scene target. Returns 1 for such a draw. sc (x, y, w, h in guest
 * pixels, may be NULL) is the scissor, squeezed the same way. */
int   rsx_dlss_note_draw(const rsx_dlss_draw* d, float* xf, uint32_t* sc);
/* The engine's flip: the end of a frame on the record side. */
void  rsx_dlss_flip(void);

/* ---- encode side: the D3D12 engine, as it encodes a draw record (same thread) ---- */
/* Before encoding a draw into rt (backend handle) that samples the textures tex[0..n): 1 when the upscaler
 * should run now (the scene target is finished: this is the first draw that reads it). */
int   rsx_dlss_before_draw(uint32_t rt, const uint32_t* tex, uint32_t n);
uint32_t rsx_dlss_scene_color(void);   /* backend handles of the scene target and its depth for this frame */
uint32_t rsx_dlss_scene_depth(void);
/* Object motion (rsx_dlss.cpp, "object motion"): the block (40 floats, the motion draw's pixel-shader constants) for
 * the draw just noted, once; 0 when the draw gets no motion draw. Called by the engine as it records the draw. */
int   rsx_dlss_take_mv(float* out40);
/* The objects' motion target (R16G16_FLOAT, w x h), its state (the engine changes it through *state) and RTV
 * (D3D12_CPU_DESCRIPTOR_HANDLE.ptr); *fresh = first motion draw of the frame: clear it to 30000 first. */
int   rsx_dlss_mv_target(uint32_t w, uint32_t h, struct ID3D12Resource** res, uint32_t** state, uint64_t* rtv, int* fresh);
/* Device creation (before the swap chain), and the engine's internal resolution (RSX_SCALE). */
void  rsx_dlss_device_init(struct ID3D12Device* dev);
void  rsx_dlss_set_scale(float host_scale);
int   rsx_dlss_active(void);
/* Run the upscaler on the scene target: color (its format fmt, DXGI) and depth (R24G8 typeless, D24S8) are
 * the full target; the scene was rendered into the top-left render part. Their states are given and restored. */
void  rsx_dlss_run(struct ID3D12GraphicsCommandList* cl, struct ID3D12Resource* color, uint32_t* color_state,
                   uint32_t fmt, struct ID3D12Resource* depth, uint32_t* depth_state, uint32_t w, uint32_t h);
/* The presented frame (encode side, at present, before the list closes): frame generation's per-frame inputs.
 * out_w x out_h = the window's back buffer. */
void  rsx_dlss_present(struct ID3D12GraphicsCommandList* cl, uint32_t out_w, uint32_t out_h);
/* Frame generation's HUD-less image: the encode side offers each full-screen draw into a target of the display
 * buffer's guest size (1280x720) right after encoding it; the first one after the upscaler ran (the game's composite
 * of the finished scene, before any UI) is copied. At present it is handed to frame generation when it has the back
 * buffer's size, so the UI is kept in place instead of being moved with the scene. Returns 1 when taken. */
/* Record side: a black full-screen quad blended over the frame (alpha a; the game's brightness veil, a fade): the
 * HUD-less image gets the same darkening, else frame generation would take it for UI over the whole picture. */
void  rsx_dlss_note_veil(float a);
int   rsx_dlss_offer_hudless(struct ID3D12GraphicsCommandList* cl, struct ID3D12Resource* res, uint32_t* state,
                             uint32_t fmt, uint32_t w, uint32_t h);

/* Right after the swap chain is created, before its buffers are taken: FSR_FG=1 replaces it (*swapchain3, the
 * engine's IDXGISwapChain3 and only reference to it) with AMD's frame generation swap chain. Returns 1 when
 * replaced, 0 when not (unchanged), -1 when no swap chain is left. */
int   rsx_dlss_wrap_swapchain(void** swapchain3, struct ID3D12CommandQueue* queue, uint32_t w, uint32_t h);
/* Around the engine's release of the swap chain (display change): phase 0 before (frame generation's context and
 * reference), phase 1 after (the proxy). */
void  rsx_dlss_swapchain_release(int phase);
int   rsx_dlss_fg_on(void);          /* frame generation's swap chain is in place */

#ifdef __cplusplus
}
#endif
#endif
