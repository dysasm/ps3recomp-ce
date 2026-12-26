/*
 * The warm-up: what a backend prepares at start-up, in the background,
 * before the title asks for it -- such as the Direct3D 12 engine's pipeline
 * list or Metal's archive warm-up -- and how far it has got, for a port's
 * "preparing shaders" bar. Nothing waits for it: a draw whose state is not
 * ready is built on demand, and a skipped warm-up leaves the rest to be built
 * on demand.
 *
 * A backend that has one registers its two callbacks when it starts
 * (rsx_warmup_register) and clears them when it stops. Without one,
 * rsx_warmup_progress returns 0.
 */
#ifndef PS3RECOMP_RSX_WARMUP_H
#define PS3RECOMP_RSX_WARMUP_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct rsx_warmup_state {
    uint32_t total;    /* entries the warm-up processes */
    uint32_t built;    /* ready entries (built ahead or by an earlier draw) */
    uint32_t failed;   /* entries skipped due to missing shader or build failure */
    int running;       /* 1 while running; 0 once complete or skipped */
} rsx_warmup_state;

/* 0 when there is no warm-up; else 1 with `out` filled. Stays 1 after
 * completion with `running` == 0. Safe from any thread. */
int rsx_warmup_progress(rsx_warmup_state* out);

/* Stops the warm-up: unstarted entries are built on first draw. In-flight
 * builds finish, after which `running` transitions to 0. Safe from any thread. */
void rsx_warmup_skip(void);

/* Backend registration (pass NULL, NULL on shutdown). */
typedef int (*rsx_warmup_progress_fn)(rsx_warmup_state* out);
typedef void (*rsx_warmup_skip_fn)(void);
void rsx_warmup_register(rsx_warmup_progress_fn progress, rsx_warmup_skip_fn skip);

#ifdef __cplusplus
}
#endif

#endif /* PS3RECOMP_RSX_WARMUP_H */
