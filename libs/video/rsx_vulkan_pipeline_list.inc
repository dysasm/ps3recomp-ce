/* rsx_vulkan_engine.c (through rsx_vulkan_encode.inc): the Vulkan engine's
 * pipeline list -- the D3D12 engine's pipelines.bin and the Metal backend's
 * pipelines.list, for Vulkan.
 *
 * A pipeline the machine has not built is a glslang translation of each of
 * its programs (20-150 ms, kept by the SPIR-V cache) and the driver's compile
 * of the pipeline (tens of milliseconds, kept by the driver's own cache), and
 * while it builds the draw that wanted it is skipped: a character drawn piece
 * by piece the first time a stage is entered. The pipelines themselves cannot
 * travel; what they were made from can. Every guest pipeline the engine builds
 * is written once to <PS3RECOMP_SPIRV_CACHE>/vk_pipelines.bin -- the programs'
 * HLSL once each, and per pipeline what pipeline_create was given and which of
 * its builds were made (by primitive class: at the internal resolution, WPOS
 * undivided, MSAA, with the HDR plane) -- and at start-up workers at the lowest
 * priority make every listed pipeline and its builds, in the order the list
 * met them, so that the draw engine's ask finds it made (eng_pipeline_create's
 * key). A title can ship the list its own play-throughs recorded; a player's
 * sessions add what they meet. An MSAA build is made ahead only when MSAA is
 * on, an HDR-plane build only when HDR is.
 *
 * The file: a 16-byte header ("RSXVKPL", a version byte, the render state's
 * size in words), then chunks of a tag word, a size word and the payload:
 *   'T': a program's text: its hash (eng_text_hash, low word first), its stage, the bytes
 *   'P': a pipeline: ENG_LIST_PIPE_WORDS words (eng_list_pack); a later 'P'
 *        of the same pipeline adds builds to it
 * A list of another layout is kept aside as .old and a new one begun; a
 * chunk cut short (a crash while it was written) is cut off the file.
 *
 * PS3RECOMP_PSO_LIST=0 neither records nor builds ahead, PS3RECOMP_PSO_PREWARM=0
 * records only (the D3D12 engine's switches); neither runs with
 * RSX_ASYNC_SHADERS=0 (the replays) or without PS3RECOMP_SPIRV_CACHE. */

#define ENG_LIST_RS_WORDS   ((u32)(sizeof(rsx_be_render_state) / 4u))
#define ENG_LIST_PIPE_WORDS (4u + ENG_LIST_RS_WORDS + 3u + RSX_DSP_NUM_VERTEX_ATTR / 4u + 4u)
#define ENG_LIST_TAG_TEXT   0x54u   /* 'T' */
#define ENG_LIST_TAG_PIPE   0x50u   /* 'P' */
#define ENG_LIST_TEXT_SLOTS 16384u  /* power of two */
static const char kVkListMagic[7] = { 'R', 'S', 'X', 'V', 'K', 'P', 'L' };
#define ENG_LIST_VERSION    1

static SRWLOCK s_list_lock = SRWLOCK_INIT;
static FILE* s_list_file;
static u64* s_list_texts;                 /* text hashes in the file (open addressing, 0 = empty) */
static u32 s_list_ntexts;

/* The warm-up: the file as read, the texts in it, the pipelines in order. */
typedef struct { u64 hash; const char* text; u32 len; } EngListText;
typedef struct { u32 w[ENG_LIST_PIPE_WORDS]; } EngListPipe;
static u8* s_list_buf;
static EngListText* s_list_tx; static u32 s_list_ntx;
static EngListPipe* s_list_pp; static u32 s_list_npp;
static volatile LONG s_warm_next, s_warm_done, s_warm_made, s_warm_had, s_warm_missing, s_warm_failed, s_warm_quit;
static HANDLE s_warm_threads[8];
static u32 s_warm_nthreads;
static LARGE_INTEGER s_warm_t0;

static int eng_list_set_add(u64 h)
{
    if (!h) h = 1;
    if (s_list_ntexts + 1u >= ENG_LIST_TEXT_SLOTS / 2u) return 0;   /* full enough: stop listing */
    for (u32 i = (u32)(h ^ (h >> 29)) & (ENG_LIST_TEXT_SLOTS - 1u);; i = (i + 1u) & (ENG_LIST_TEXT_SLOTS - 1u)) {
        if (s_list_texts[i] == h) return 0;
        if (!s_list_texts[i]) { s_list_texts[i] = h; s_list_ntexts++; return 1; }
    }
}

static void eng_list_chunk(u32 tag, const void* a, u32 an, const void* b, u32 bn)
{
    const u32 head[2] = { tag, an + bn };
    fwrite(head, 4, 2, s_list_file);
    if (an) fwrite(a, 1, an, s_list_file);
    if (bn) fwrite(b, 1, bn, s_list_file);
    fflush(s_list_file);
}

/* A program's text into the file, once. */
static void eng_list_text(u64 hash, int stage, const char* text)
{
    if (!s_list_file) return;
    AcquireSRWLockExclusive(&s_list_lock);
    if (s_list_file && eng_list_set_add(hash)) {
        const u32 pre[3] = { (u32)hash, (u32)(hash >> 32), (u32)stage };
        eng_list_chunk(ENG_LIST_TAG_TEXT, pre, sizeof pre, text, (u32)strlen(text));
    }
    ReleaseSRWLockExclusive(&s_list_lock);
}

static void eng_list_pack(const EngPipeline* p, u32* w)
{
    memset(w, 0, ENG_LIST_PIPE_WORDS * 4u);
    u32 k = 0;
    w[k++] = (u32)p->vs_h; w[k++] = (u32)(p->vs_h >> 32);
    w[k++] = (u32)p->ps_h; w[k++] = (u32)(p->ps_h >> 32);
    memcpy(w + k, &p->rs, ENG_LIST_RS_WORDS * 4u); k += ENG_LIST_RS_WORDS;
    w[k++] = p->layout.mask; w[k++] = p->layout.stride; w[k++] = p->layout.count;
    const u32 n = p->layout.count < RSX_DSP_NUM_VERTEX_ATTR ? p->layout.count : RSX_DSP_NUM_VERTEX_ATTR;
    memcpy(w + k, p->layout.attrs, n); k += RSX_DSP_NUM_VERTEX_ATTR / 4u;
    w[k++] = p->stride; w[k++] = p->rt_fmt_raw; w[k++] = p->rt_count_raw; w[k++] = p->lflags;
}

/* A build of p was made: listed unless the list has it. */
static void eng_list_note(EngPipeline* p, u32 bit)
{
    if (!s_list_file || !p->vs_h) return;   /* the helpers are not guest pipelines */
    AcquireSRWLockExclusive(&s_list_lock);
    if (s_list_file && !(p->lflags & bit)) {
        p->lflags |= bit;
        u32 w[ENG_LIST_PIPE_WORDS];
        eng_list_pack(p, w);
        eng_list_chunk(ENG_LIST_TAG_PIPE, w, sizeof w, NULL, 0);
    }
    ReleaseSRWLockExclusive(&s_list_lock);
}

static const EngListText* eng_list_find_text(u64 h)
{
    for (u32 i = 0; i < s_list_ntx; i++) if (s_list_tx[i].hash == h) return &s_list_tx[i];
    return NULL;
}

/* One listed pipeline and its builds, unless the draw engine made them first. */
static void eng_warm_one(const EngListPipe* e)
{
    const u32* w = e->w;
    const u64 vs_h = (u64)w[1] << 32 | w[0], ps_h = (u64)w[3] << 32 | w[2];
    const EngListText* vt = eng_list_find_text(vs_h);
    const EngListText* ft = eng_list_find_text(ps_h);
    if (!vt || !ft) { InterlockedIncrement(&s_warm_missing); return; }
    u32 k = 4;
    rsx_be_render_state rs;
    memcpy(&rs, w + k, ENG_LIST_RS_WORDS * 4u); k += ENG_LIST_RS_WORDS;
    rsx_vertex_layout_plan layout;
    memset(&layout, 0, sizeof layout);
    memset(layout.slot_by_attr, -1, sizeof layout.slot_by_attr);
    layout.mask = w[k++]; layout.stride = w[k++]; layout.count = (u8)w[k++];
    memcpy(layout.attrs, w + k, RSX_DSP_NUM_VERTEX_ATTR); k += RSX_DSP_NUM_VERTEX_ATTR / 4u;
    for (u32 i = 0; i < layout.count && i < RSX_DSP_NUM_VERTEX_ATTR; i++)
        if (layout.attrs[i] < RSX_DSP_NUM_VERTEX_ATTR) layout.slot_by_attr[layout.attrs[i]] = (s8)i;
    const u32 stride = w[k++], rt_fmt = w[k++], rt_count = w[k++], flags = w[k++];
    /* The texts as strings (the buffer holds them back to back, unterminated). */
    char* vs = (char*)malloc(vt->len + 1u);
    char* ps = (char*)malloc(ft->len + 1u);
    if (!vs || !ps) { free(vs); free(ps); return; }
    memcpy(vs, vt->text, vt->len); vs[vt->len] = 0;
    memcpy(ps, ft->text, ft->len); ps[ft->len] = 0;
    AcquireSRWLockShared(&s_pipe_lock);
    const u32 had = eng_key_find(eng_pipe_key(vs_h, ps_h, &rs, &layout, stride, (rsx_be_format)rt_fmt, rt_count));
    ReleaseSRWLockShared(&s_pipe_lock);
    const u32 h = had ? had : eng_pipeline_create_ex(vs, ps, &rs, &layout, stride, (rsx_be_format)rt_fmt, rt_count, flags);
    free(vs); free(ps);
    if (!h) { InterlockedIncrement(&s_warm_failed); return; }
    if (had) InterlockedIncrement(&s_warm_had); else InterlockedIncrement(&s_warm_made);
    if (!had) {   /* made here: what the list holds for it is listed already */
        AcquireSRWLockExclusive(&s_list_lock);
        s_pipe[h - 1].lflags |= flags;
        ReleaseSRWLockExclusive(&s_list_lock);
    }
    const int plane = s_hdr_on && s_hdr_highlights;
    for (int cls = 0; cls < 3 && !s_warm_quit; cls++) {
        if (flags & ENG_LIST_PSO(cls)) eng_pso_for(h, cls, 0);
        if (flags & ENG_LIST_PSO1(cls)) eng_pso_for(h, cls, 1);
        if ((flags & ENG_LIST_MS(cls)) && s_ms_n > 1) eng_pso_ms(h, cls);
        if ((flags & ENG_LIST_PLANE(cls)) && plane) eng_pso_plane(h, cls, 0);
    }
}

static DWORD WINAPI eng_warm_worker(LPVOID arg)
{
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    for (;;) {
        if (s_warm_quit) break;
        const LONG i = InterlockedIncrement(&s_warm_next) - 1;
        if (i >= (LONG)s_list_npp) break;
        /* The engine's table is shared with play: leave it room. */
        if (s_pipe_count < ENG_MAX_PIPES - ENG_MAX_PIPES / 4u) eng_warm_one(&s_list_pp[i]);
        if (InterlockedIncrement(&s_warm_done) == (LONG)s_list_npp) {
            LARGE_INTEGER t1, f; QueryPerformanceCounter(&t1); QueryPerformanceFrequency(&f);
            fprintf(stderr, "[rsx engine/vulkan] pipeline list: %ld pipelines made ahead in %.1f s (%ld were made already, "
                            "%ld named a program the list does not hold, %ld failed)\n",
                    (long)s_warm_made, (double)(t1.QuadPart - s_warm_t0.QuadPart) / (double)f.QuadPart,
                    (long)s_warm_had, (long)s_warm_missing, (long)s_warm_failed);
        }
    }
    return 0;
}

/* Read the list (or begin one), open it to add to, start the warm-up. From
 * rsx_vulkan_engine_init, once the device, the scale and MSAA are set. */
static void eng_list_start(void)
{
    const char* on = getenv("PS3RECOMP_PSO_LIST");
    const char* dir = getenv("PS3RECOMP_SPIRV_CACHE");
    const char* async = getenv("RSX_ASYNC_SHADERS");
    if ((on && on[0] == '0') || !dir || !*dir || (async && async[0] == '0')) return;
    s_list_texts = (u64*)calloc(ENG_LIST_TEXT_SLOTS, sizeof(u64));
    if (!s_list_texts) return;
    char path[1024];
    snprintf(path, sizeof path, "%s/vk_pipelines.bin", dir);
    long size = 0, good = 16;
    int bad_layout = 0;
    FILE* f = fopen(path, "rb");
    if (f) {
        if (fseek(f, 0, SEEK_END) == 0) size = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (size > 0 && size < 16) {
            bad_layout = 1;
        } else if (size >= 16) {
            s_list_buf = (u8*)malloc((size_t)size);
            if (s_list_buf && fread(s_list_buf, 1, (size_t)size, f) == (size_t)size) {
                u32 words = 0;
                memcpy(&words, s_list_buf + 8, 4);
                if (memcmp(s_list_buf, kVkListMagic, 7) || s_list_buf[7] != ENG_LIST_VERSION || words != ENG_LIST_RS_WORDS)
                    bad_layout = 1;
            } else {   /* not read: added to as it is, built from next time */
                free(s_list_buf); s_list_buf = NULL; size = 0;
            }
        }
        fclose(f);
    }
    u32 cap_tx = 0, cap_pp = 0;
    if (s_list_buf && !bad_layout) {
        /* The chunks; `good` ends at the last whole one. */
        for (long o = 16; o + 8 <= size;) {
            u32 head[2];
            memcpy(head, s_list_buf + o, 8);
            const long end = o + 8 + (long)head[1];
            if (end > size) break;
            const u8* pl = s_list_buf + o + 8;
            if (head[0] == ENG_LIST_TAG_TEXT && head[1] >= 12u) {
                u32 pre[3]; memcpy(pre, pl, 12);
                const u64 h = (u64)pre[1] << 32 | pre[0];
                if (eng_list_set_add(h)) {
                    if (s_list_ntx == cap_tx) {
                        cap_tx = cap_tx ? cap_tx * 2u : 1024u;
                        EngListText* nt = (EngListText*)realloc(s_list_tx, cap_tx * sizeof *nt);
                        if (!nt) break;
                        s_list_tx = nt;
                    }
                    s_list_tx[s_list_ntx].hash = h;
                    s_list_tx[s_list_ntx].text = (const char*)pl + 12;
                    s_list_tx[s_list_ntx].len = head[1] - 12u;
                    s_list_ntx++;
                }
            } else if (head[0] == ENG_LIST_TAG_PIPE && head[1] == ENG_LIST_PIPE_WORDS * 4u) {
                EngListPipe e; memcpy(e.w, pl, sizeof e.w);
                u32 i = 0;   /* a later line of the same pipeline adds its builds (a few thousand: a walk is fine) */
                for (; i < s_list_npp; i++)
                    if (!memcmp(s_list_pp[i].w, e.w, (ENG_LIST_PIPE_WORDS - 1u) * 4u)) break;
                if (i < s_list_npp) {
                    s_list_pp[i].w[ENG_LIST_PIPE_WORDS - 1u] |= e.w[ENG_LIST_PIPE_WORDS - 1u];
                } else {
                    if (s_list_npp == cap_pp) {
                        cap_pp = cap_pp ? cap_pp * 2u : 1024u;
                        EngListPipe* np = (EngListPipe*)realloc(s_list_pp, cap_pp * sizeof *np);
                        if (!np) break;
                        s_list_pp = np;
                    }
                    s_list_pp[s_list_npp++] = e;
                }
            } else {
                break;   /* not a chunk this build writes: the rest is not trusted */
            }
            o = end;
            good = end;
        }
    }
    if (bad_layout) {
        char old[1100];
        snprintf(old, sizeof old, "%s.old", path);
        remove(old); rename(path, old);
        fprintf(stderr, "[rsx engine/vulkan] pipeline list: %s is of another layout; kept as .old, a new list begun\n", path);
        free(s_list_buf); s_list_buf = NULL; size = 0;
    } else if (s_list_buf && good < size) {
        /* A chunk cut short: the whole ones written back, so that new chunks follow them. */
        FILE* t = fopen(path, "wb");
        if (t) { fwrite(s_list_buf, 1, (size_t)good, t); fclose(t); }
        fprintf(stderr, "[rsx engine/vulkan] pipeline list: %ld bytes at its end were not a whole chunk; cut off\n", size - good);
    }
    s_list_file = fopen(path, "ab");
    if (s_list_file && fseek(s_list_file, 0, SEEK_END) == 0 && ftell(s_list_file) == 0) {
        u8 head[16] = { 0 };
        memcpy(head, kVkListMagic, 7); head[7] = ENG_LIST_VERSION;
        const u32 words = ENG_LIST_RS_WORDS;
        memcpy(head + 8, &words, 4);
        fwrite(head, 1, sizeof head, s_list_file); fflush(s_list_file);
    }
    const char* pw = getenv("PS3RECOMP_PSO_PREWARM");
    if (!s_list_npp || (pw && pw[0] == '0')) return;
    SYSTEM_INFO si; GetSystemInfo(&si);
    u32 n = si.dwNumberOfProcessors * 2u / 3u;
    if (n < 1) n = 1;
    if (n > 8) n = 8;
    s_warm_next = s_warm_done = s_warm_made = s_warm_had = s_warm_missing = s_warm_failed = s_warm_quit = 0;
    QueryPerformanceCounter(&s_warm_t0);
    for (u32 t = 0; t < n; t++) {
        /* glslang recurses deeply: the draw engine's build workers' stack */
        HANDLE th = CreateThread(NULL, 64u << 20, eng_warm_worker, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
        if (!th) break;
        s_warm_threads[s_warm_nthreads++] = th;
    }
    fprintf(stderr, "[rsx engine/vulkan] pipeline list: %u pipelines to make ahead on %u threads (%u programs)\n",
            s_list_npp, s_warm_nthreads, s_list_ntx);
}

/* The warm-up stopped and the list closed: before the engine lets go of its
 * pipelines or the device. */
static void eng_list_stop(void)
{
    s_warm_quit = 1;
    for (u32 t = 0; t < s_warm_nthreads; t++) {
        WaitForSingleObject(s_warm_threads[t], INFINITE);
        CloseHandle(s_warm_threads[t]);
        s_warm_threads[t] = NULL;
    }
    s_warm_nthreads = 0;
    AcquireSRWLockExclusive(&s_list_lock);
    if (s_list_file) { fclose(s_list_file); s_list_file = NULL; }
    ReleaseSRWLockExclusive(&s_list_lock);
    free(s_list_tx); s_list_tx = NULL; s_list_ntx = 0;
    free(s_list_pp); s_list_pp = NULL; s_list_npp = 0;
    free(s_list_buf); s_list_buf = NULL;
    free(s_list_texts); s_list_texts = NULL; s_list_ntexts = 0;
}
