/* sys_cond_signal_to wakes the thread it names and no other, and says why when
 * it wakes nobody; a mutex with a condition variable on it is not destroyed.
 * The answers are the ones RPCS3 gave a probe program making the same calls.
 * signal_to used to wake every waiter and return CELL_OK whatever it was given. */
#include "runtime/platform/win32_compat.h"
#include "runtime/syscalls/sys_cond.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint8_t* vm_base;
static uint32_t mid, cid, cid2;
static int failures;
static volatile int woke[3];
static volatile int32_t wait_rc[3];
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); failures++; } } while (0)
static int32_t call(int64_t (*f)(ppu_context*), uint64_t self, uint64_t a, uint64_t b) {
    ppu_context c={0}; c.thread_id=self;
    c.gpr[3]=a; c.gpr[4]=b;
    return (int32_t)f(&c);
}
static uint32_t be_read(unsigned off) {
    uint8_t* p=vm_base+off;
    return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3];
}
/* Threads 10, 11 and 12. The timeout only ends a run that went wrong. */
static DWORD WINAPI waiter(void* raw) {
    const int i=(int)(uintptr_t)raw; const uint64_t self=10+(uint64_t)i;
    call(sys_mutex_lock,self,mid,0);
    wait_rc[i]=call(sys_cond_wait,self,cid,5000000);
    __atomic_store_n(&woke[i],1,__ATOMIC_SEQ_CST);
    call(sys_mutex_unlock,self,mid,0);
    return 0;
}
static int is_awake(int i) { return __atomic_load_n(&woke[i],__ATOMIC_SEQ_CST); }
static int awake(int a, int b, int c) {
    for (int i=0;i<2000 && !(is_awake(0)>=a && is_awake(1)>=b && is_awake(2)>=c);i++) Sleep(1);
    Sleep(50);                              /* time for one that should not wake */
    return is_awake(0)==a && is_awake(1)==b && is_awake(2)==c;
}
int main(void) {
    const uint64_t ME=1, IDLE=20;           /* threads that exist (test_shims.c) */
    vm_base=calloc(1,65536);
    vm_base[0x103]=2; vm_base[0x107]=0x20;
    CHECK(call(sys_mutex_create,ME,0x200,0x100)==CELL_OK); mid=be_read(0x200);
    CHECK(call(sys_cond_create,ME,0x204,mid)==CELL_OK); cid=be_read(0x204);
    CHECK(call(sys_cond_create,ME,0x208,mid)==CELL_OK); cid2=be_read(0x208);

    CHECK(call(sys_mutex_destroy,ME,mid,0)==(int32_t)CELL_EPERM);
    CHECK(call(sys_mutex_lock,ME,mid,0)==CELL_OK);
    CHECK(call(sys_mutex_destroy,ME,mid,0)==(int32_t)CELL_EBUSY);
    CHECK(call(sys_mutex_unlock,ME,mid,0)==CELL_OK);

    /* Nobody waits, then three do: the same refusals, and nobody wakes. */
    HANDLE h[3];
    for (int waiting=0;waiting<2;waiting++) {
        if (waiting) {
            for (int i=0;i<3;i++) h[i]=CreateThread(NULL,0,waiter,(void*)(uintptr_t)i,0,NULL);
            Sleep(100);
            CHECK(call(sys_mutex_destroy,ME,mid,0)==(int32_t)CELL_EPERM);
        }
        CHECK(call(sys_cond_signal_to,ME,cid,IDLE)==(int32_t)CELL_EPERM);
        CHECK(call(sys_cond_signal_to,ME,cid,0)==(int32_t)CELL_ESRCH);
        CHECK(call(sys_cond_signal_to,ME,cid,999)==(int32_t)CELL_ESRCH);
        CHECK(call(sys_cond_signal_to,ME,cid,0xFFFFFFFFu)==(int32_t)CELL_ESRCH);
        CHECK(call(sys_cond_signal_to,ME,0,IDLE)==(int32_t)CELL_ESRCH);
    }
    CHECK(call(sys_cond_signal_to,ME,cid2,11)==(int32_t)CELL_EPERM);   /* waits on the other one */
    CHECK(awake(0,0,0));

    CHECK(call(sys_cond_signal_to,ME,cid,11)==CELL_OK);
    CHECK(awake(0,1,0));
    CHECK(call(sys_cond_signal_to,ME,cid,11)==(int32_t)CELL_EPERM);

    /* Signalled twice before it can take the mutex again. */
    CHECK(call(sys_mutex_lock,ME,mid,0)==CELL_OK);
    CHECK(call(sys_cond_signal_to,ME,cid,12)==CELL_OK);
    CHECK(call(sys_cond_signal_to,ME,cid,12)==(int32_t)CELL_EPERM);
    CHECK(call(sys_mutex_unlock,ME,mid,0)==CELL_OK);
    CHECK(awake(0,1,1));
    CHECK(call(sys_cond_signal_to,ME,cid,10)==CELL_OK);
    CHECK(awake(1,1,1));
    for (int i=0;i<3;i++) { WaitForSingleObject(h[i],6000); CloseHandle(h[i]); CHECK(wait_rc[i]==CELL_OK); }

    CHECK(call(sys_cond_destroy,ME,cid,0)==CELL_OK);
    CHECK(call(sys_mutex_destroy,ME,mid,0)==(int32_t)CELL_EPERM);      /* cid2 is still there */
    CHECK(call(sys_cond_destroy,ME,cid2,0)==CELL_OK);
    CHECK(call(sys_mutex_destroy,ME,mid,0)==CELL_OK);
    CHECK(call(sys_cond_create,ME,0x204,mid)==(int32_t)CELL_ESRCH);

    printf("cond signal_to: %s\n",failures?"FAIL":"PASS");
    return failures?1:0;
}
