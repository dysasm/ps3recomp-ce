/*
 * ps3recomp - cellAudio's stereo output: the 7.1 downmix and the peak limiter.
 *
 * The host plays stereo. An 8-channel port (L, R, C, LFE, then two surround
 * pairs) is folded down with the ITU-R BS.775 proportions (the centre and
 * each surround -3 dB against the fronts, no LFE), the whole fold scaled by
 * -3 dB: fronts 0.707, centre and surrounds 0.5. A full-scale frame on every
 * channel folds to 2.2x full scale a side rather than 3.1x, so the limiter
 * below has less to take out and dips less often.
 *
 * The finished mix (all ports added up) can still pass full scale on a loud
 * moment; clipped there, it crackles. A peak limiter with 1 ms of look-ahead
 * instead: each frame leaves AUDIO_LIMIT_AHEAD frames late, times a gain that
 * falls in a straight line over the look-ahead to bring every frame's louder
 * side to at most AUDIO_LIMIT_CEIL as it leaves, and recovers toward 1 with
 * an 80 ms time constant. While nothing in reach is over the ceiling the gain
 * is exactly 1, so the samples are the mix's own. A NaN leaves as 0.
 *
 * Pure functions on caller-owned state, so libs/audio/tests/test_audio_stereo.c
 * tests them alone; cellAudio.c holds the one limiter of its output.
 */
#ifndef PS3RECOMP_AUDIO_STEREO_H
#define PS3RECOMP_AUDIO_STEREO_H

#include <math.h>
#include <string.h>

/* ---- the downmix ------------------------------------------------------- */

#define AUDIO_DMX_FRONT    0.70710678f   /* -3 dB */
#define AUDIO_DMX_SIDE     0.5f          /* centre and surrounds: -3 dB against a front */

/* ch: one frame of an 8-channel port, already scaled by the port's level. */
static inline void audio_downmix_8ch(const float ch[8], float* left, float* right)
{
    const float c = ch[2] * AUDIO_DMX_SIDE;
    *left  = ch[0] * AUDIO_DMX_FRONT + c + (ch[4] + ch[6]) * AUDIO_DMX_SIDE;
    *right = ch[1] * AUDIO_DMX_FRONT + c + (ch[5] + ch[7]) * AUDIO_DMX_SIDE;
}

/* ---- the limiter ------------------------------------------------------- */

#define AUDIO_LIMIT_AHEAD   48            /* frames of look-ahead: 1 ms at 48 kHz */
#define AUDIO_LIMIT_CEIL    0.98f
#define AUDIO_LIMIT_RATE    48000.0f
#define AUDIO_LIMIT_RELEASE 0.080f        /* seconds */

typedef struct audio_limiter {
    float    delay[AUDIO_LIMIT_AHEAD][2]; /* the last AHEAD input frames, a ring */
    float    need[AUDIO_LIMIT_AHEAD];     /* the most gain each of them may leave with */
    unsigned pos;                         /* the oldest: the next to leave */
    float    atten;                       /* 1 - gain: the release can reach 0 exactly */
    float    keep;                        /* the release's per-frame decay */
} audio_limiter;

static inline void audio_limiter_init(audio_limiter* lim)
{
    memset(lim, 0, sizeof *lim);
    for (unsigned k = 0; k < AUDIO_LIMIT_AHEAD; k++) lim->need[k] = 1.0f;
    lim->keep = expf(-1.0f / (AUDIO_LIMIT_RELEASE * AUDIO_LIMIT_RATE));
}

/* mix: n interleaved stereo frames, in place. Each leaves AUDIO_LIMIT_AHEAD
 * frames late (the first call's first frames are the ring's silence). */
static inline void audio_limiter_run(audio_limiter* lim, float* mix, unsigned n)
{
    for (unsigned j = 0; j < n; j++) {
        float l = mix[j * 2], r = mix[j * 2 + 1];
        if (l != l) l = 0.0f;
        if (r != r) r = 0.0f;
        const float pk = fmaxf(fabsf(l), fabsf(r));
        const float need_in = pk > AUDIO_LIMIT_CEIL ? AUDIO_LIMIT_CEIL / pk : 1.0f;

        /* The release first; then no more than any frame in the ring allows.
         * The frame d frames from leaving (0: the one leaving now) must have
         * its need by then, so the gain now may be at most the straight line
         * from its need back up to 1 at AHEAD frames before it leaves. The
         * frame just in is AHEAD away and asks nothing yet. */
        float rel = lim->atten * lim->keep;
        if (rel < 1e-6f) rel = 0.0f;
        float g = 1.0f - rel;
        int held = 0;
        for (unsigned d = 0; d < AUDIO_LIMIT_AHEAD; d++) {
            const float q = lim->need[(lim->pos + d) % AUDIO_LIMIT_AHEAD];
            if (q < 1.0f) {
                const float line = q + (1.0f - q) * (float)d / (float)AUDIO_LIMIT_AHEAD;
                if (line < g) { g = line; held = 1; }
            }
        }
        /* The release decays the attenuation itself: taken back from the
         * gain, 1 - (1 - rel) rounds to the gain's float steps near 1 and
         * the decay stalls a hair under unity. */
        lim->atten = held ? 1.0f - g : rel;

        const unsigned o = lim->pos;
        mix[j * 2]     = lim->delay[o][0] * g;
        mix[j * 2 + 1] = lim->delay[o][1] * g;
        lim->delay[o][0] = l;
        lim->delay[o][1] = r;
        lim->need[o] = need_in;
        lim->pos = (o + 1) % AUDIO_LIMIT_AHEAD;
    }
}

/* The old output stage, for AUDIO_LIMITER=0: a hard clip at +-1, no delay. */
static inline void audio_hard_clip(float* mix, unsigned n)
{
    for (unsigned i = 0; i < n * 2; i++) {
        if (mix[i] > 1.0f) mix[i] = 1.0f;
        if (mix[i] < -1.0f) mix[i] = -1.0f;
    }
}

#endif /* PS3RECOMP_AUDIO_STEREO_H */
