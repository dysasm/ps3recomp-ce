/*
 * ps3recomp - the D3D12 engine's fence wait, apart from D3D12.
 *
 * The engine registers the value it wants (SetEventOnCompletion) on an event
 * and sleeps on the event. The event is auto-reset and every wait on a thread
 * shares it, so a wake can be the late signal of an earlier registration that
 * timed out (a lower value): only the fence's completed value says the wait is
 * over, and the wanted value's own registration stays armed when it is not.
 * A live device is waited for however long its GPU takes; a removed one gives
 * up, and so does a completed value of UINT64_MAX, which is what a removed
 * device's fence reads (rsx_fence_wait.h). A value no Signal has been queued
 * for yet is the encoder thread's to submit (a first frame's pipeline states
 * can be many seconds of driver compiles); when the waiting thread is the one
 * that would queue it, nothing will, and after 10 s the wait gives up.
 *
 * The device is reached through callbacks, so libs/video/tests/
 * test_d3d12_fence_wait.c runs this against a fake fence.
 */
#ifndef PS3RECOMP_RSX_D3D12_FENCE_WAIT_H
#define PS3RECOMP_RSX_D3D12_FENCE_WAIT_H

#include <stdint.h>

typedef struct rsx_fence_wait_ops {
    void* user;
    uint64_t (*completed)(void* user);              /* the fence's completed value */
    int      (*wait)(void* user, unsigned ms);      /* the event: 0 signalled, 1 timed out, -1 failed */
    long     (*removed)(void* user);                /* the device-removed reason: 0 while it is live */
    uint64_t (*queued)(void* user);                 /* the highest value a Signal has been queued for */
    int      (*encoder_pending)(void* user);        /* another thread will queue what is not queued yet */
    void     (*poll_sleep)(void* user);             /* a short sleep, when the wait itself failed */
    void     (*stuck)(void* user, uint64_t v, int secs, uint64_t completed, int queued);
    void     (*gone)(void* user, uint64_t v, uint64_t completed, long reason);
} rsx_fence_wait_ops;

enum { RSX_FENCE_DONE = 0, RSX_FENCE_REMOVED = 1, RSX_FENCE_NEVER_QUEUED = 2 };

#define RSX_FENCE_WAIT_SLICE_MS 2000u

/* After `v` has been registered on the event: wait until the fence reaches it. */
static inline int rsx_fence_wait_loop(uint64_t v, const rsx_fence_wait_ops* o)
{
    for (int secs = 0;;) {
        const int w = o->wait(o->user, RSX_FENCE_WAIT_SLICE_MS);
        const uint64_t c = o->completed(o->user);
        if (c >= v && c != UINT64_MAX) return RSX_FENCE_DONE;
        if (w == 0 && c != UINT64_MAX) continue;   /* an earlier registration's signal */
        if (w < 0) o->poll_sleep(o->user);         /* the wait itself failed: poll */
        const long rr = o->removed(o->user);
        if (rr || c == UINT64_MAX) {
            o->gone(o->user, v, o->completed(o->user), rr);
            return RSX_FENCE_REMOVED;
        }
        if (w != 1) continue;
        secs += (int)(RSX_FENCE_WAIT_SLICE_MS / 1000u);
        const int queued = v <= o->queued(o->user);
        if (!queued && o->encoder_pending(o->user)) continue;
        if (secs <= 10 || secs % 30 == 0) o->stuck(o->user, v, secs, o->completed(o->user), queued);
        if (!queued && secs >= 10) return RSX_FENCE_NEVER_QUEUED;
    }
}

#endif /* PS3RECOMP_RSX_D3D12_FENCE_WAIT_H */
