/* cellAudio's stereo output stage (audio_stereo.h) on synthetic signals.
 *
 * The downmix: one channel at a time, each must land on the side(s) and at
 * the level of the ITU-R BS.775 fold-down scaled by -3 dB (fronts 0.707,
 * centre and surrounds 0.5, LFE dropped).
 *
 * The limiter, fed one mixer block (256 frames) per call: quiet music with a
 * burst to 3x full scale, a short one to 1.5x, a one-sample spike and a NaN.
 * Every output frame must be the input from AUDIO_LIMIT_AHEAD frames earlier
 * times one gain in (0, 1] for both sides, never over AUDIO_LIMIT_CEIL and
 * never NaN; the gain may not fall faster than the look-ahead ramp; and away
 * from the loud parts (before the first, and once the release has settled
 * after each) the samples must be the input's own, bit for bit.
 *
 * The old stage (AUDIO_LIMITER=0) is a hard clip at +-1 with no delay. */
#include "../audio_stereo.h"

#include <stdio.h>
#include <stdlib.h>

#define BLOCK  256
#define BLOCKS 2000                 /* 10.7 s at 48 kHz */
#define FRAMES (BLOCK * BLOCKS)

static float in[FRAMES * 2], out[FRAMES * 2];
static int fails;

#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static int near(float a, float b) { return fabsf(a - b) <= 1e-6f; }

static void test_downmix(void)
{
    const float f = 0.70710678f;    /* -3 dB */
    const float h = 0.5f;           /* -6 dB */
    static const struct { int ch; float l, r; } want[8] = {
        { 0, f, 0.0f }, { 1, 0.0f, f },           /* fronts -3 dB */
        { 2, h, h },                               /* centre to both, -6 dB */
        { 3, 0.0f, 0.0f },                         /* LFE dropped */
        { 4, h, 0.0f }, { 5, 0.0f, h },            /* first surround pair */
        { 6, h, 0.0f }, { 7, 0.0f, h },            /* second surround pair */
    };
    for (int i = 0; i < 8; i++) {
        float ch[8] = { 0 };
        ch[want[i].ch] = 0.5f;
        float l = -9.0f, r = -9.0f;
        audio_downmix_8ch(ch, &l, &r);
        CHECK(near(l, 0.5f * want[i].l) && near(r, 0.5f * want[i].r),
              "channel %d alone: %f %f, want %f %f", want[i].ch, l, r, 0.5f * want[i].l, 0.5f * want[i].r);
    }
    /* All eight at full scale: 0.707 + 3 x 0.5 a side, before the limiter. */
    float all[8] = { 1, 1, 1, 1, 1, 1, 1, 1 }, l, r;
    audio_downmix_8ch(all, &l, &r);
    CHECK(near(l, f + 3.0f * h) && near(r, l), "all channels: %f %f", l, r);
}

static int quiet_at(double t)   /* before the first burst, or a second after one ended */
{
    return (t > 0.5 && t < 1.9) || (t > 3.5 && t < 4.9) || t > 9.0;
}

static void test_limiter(void)
{
    srand(7);
    for (unsigned i = 0; i < FRAMES; i++) {
        const double t = i / 48000.0;
        double amp = 0.3;
        if (t > 2.0 && t < 2.3) amp = 3.0;
        if (t > 5.0 && t < 5.01) amp = 1.5;
        double l = amp * sin(6.283185307179586 * 440.0 * t) + 0.02 * (rand() / (double)RAND_MAX - 0.5);
        double r = amp * sin(6.283185307179586 * 660.0 * t);
        if (i == 48000 * 7) l = 2.5;    /* a one-sample spike */
        in[i * 2] = (float)l;
        in[i * 2 + 1] = (float)r;
    }
    in[48000 * 8 * 2] = NAN;

    static audio_limiter lim;
    audio_limiter_init(&lim);
    for (unsigned b = 0; b < BLOCKS; b++) {
        memcpy(&out[b * BLOCK * 2], &in[b * BLOCK * 2], BLOCK * 2 * sizeof(float));
        audio_limiter_run(&lim, &out[b * BLOCK * 2], BLOCK);
    }

    const unsigned D = AUDIO_LIMIT_AHEAD;
    for (unsigned k = 0; k < D; k++)
        CHECK(out[k * 2] == 0.0f && out[k * 2 + 1] == 0.0f, "frame %u: not the ring's silence", k);
    unsigned quiet = 0, exact = 0, limited = 0, nan_seen = 0;
    double prev = 1.0, steepest = 0.0;
    unsigned prev_k = 0;
    for (unsigned k = D; k < FRAMES; k++) {
        const float ol = out[k * 2], orr = out[k * 2 + 1];
        CHECK(ol == ol && orr == orr, "frame %u: NaN out", k);
        CHECK(fabsf(ol) <= AUDIO_LIMIT_CEIL + 1e-6f && fabsf(orr) <= AUDIO_LIMIT_CEIL + 1e-6f,
              "frame %u: %f %f over the ceiling", k, ol, orr);
        const float xl = in[(k - D) * 2], xr = in[(k - D) * 2 + 1];
        if (xl != xl) { nan_seen++; CHECK(ol == 0.0f, "frame %u: a NaN must leave as 0 (%f)", k, ol); continue; }
        if (fabsf(xl) > 0.05f && fabsf(xr) > 0.05f) {
            const double g = ol / xl, gr = orr / xr;
            CHECK(g > 0.0 && g <= 1.0 + 1e-6, "frame %u: gain %f", k, g);
            CHECK(fabs(g - gr) <= 1e-4, "frame %u: the sides got gains %f and %f", k, g, gr);
            if (g < 0.999) limited++;
            if (k == prev_k + 1 && prev - g > steepest) steepest = prev - g;
            prev = g;
            prev_k = k;
        }
        if (quiet_at(k / 48000.0)) {
            quiet++;
            if (ol == xl && orr == xr) exact++;
        }
    }
    /* The steepest the gain may fall: from 1 to the lowest need, over the look-ahead. */
    const double worst = (1.0 - AUDIO_LIMIT_CEIL / 3.0) / AUDIO_LIMIT_AHEAD;
    CHECK(steepest <= worst * 1.01, "the gain fell %f in a frame (at most %f)", steepest, worst);
    CHECK(quiet > 200000 && exact == quiet, "%u of %u quiet frames not the input's own", quiet - exact, quiet);
    CHECK(limited > 10000, "only %u frames limited: the bursts were not reached", limited);
    CHECK(nan_seen == 1, "the NaN frame was not seen (%u)", nan_seen);
    printf("limiter: %u frames limited, steepest gain step %.4f, %u quiet frames exact\n", limited, steepest, quiet);
}

static void test_hard_clip(void)
{
    float blk[8] = { 0.5f, -0.5f, 1.5f, -1.5f, 1.0f, -1.0f, 0.99f, -2.0f };
    const float want[8] = { 0.5f, -0.5f, 1.0f, -1.0f, 1.0f, -1.0f, 0.99f, -1.0f };
    audio_hard_clip(blk, 4);
    for (int i = 0; i < 8; i++) CHECK(blk[i] == want[i], "clip, sample %d: %f, want %f", i, blk[i], want[i]);
}

int main(void)
{
    test_downmix();
    test_limiter();
    test_hard_clip();
    if (fails) {
        printf("audio stereo stage: %d failed\n", fails);
        return 1;
    }
    printf("audio stereo stage: all passed\n");
    return 0;
}
