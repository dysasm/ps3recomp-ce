/* The player's unlocks survive a read that fails. trophy_unlocks_load answered "nothing yet" for a file it could not
 * open (a virus scanner or a backup holding it), and the next unlock then wrote the file with that one trophy alone.
 * Now such a read is an error, and a save keeps what the file has. Manufactured unlocks in the working directory. */
#include "../trophy_pack.c"
#ifndef _WIN32
#include <unistd.h>
#endif
#define FILE_NAME "test_trophy_unlocks.json"
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)

#ifdef _WIN32
static HANDLE held;
static int hold(void)
{
    held = CreateFileA(FILE_NAME, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    return held != INVALID_HANDLE_VALUE;
}
static void let_go(void) { CloseHandle(held); }
#else
static int hold(void) { return geteuid() != 0 && chmod(FILE_NAME, 0) == 0; }
static void let_go(void) { chmod(FILE_NAME, 0600); }
#endif

int main(void)
{
    TrophyUnlocks u, r;
    remove(FILE_NAME);
    CHECK(trophy_unlocks_load(FILE_NAME, &r) == 0);          /* no file: nothing yet, no error */
    memset(&u, 0, sizeof u);
    u.unlocked[1] = u.unlocked[7] = 1;
    u.at[1] = 111; u.at[7] = 777;
    CHECK(trophy_unlocks_save(FILE_NAME, &u, "NPWR99999_00") == 0);
    CHECK(trophy_unlocks_load(FILE_NAME, &r) == 0);
    CHECK(r.unlocked[1] && r.at[1] == 111 && r.unlocked[7] && r.at[7] == 777 && !r.unlocked[2]);

    if (hold()) {
        CHECK(trophy_unlocks_load(FILE_NAME, &r) != 0);      /* unreadable is not empty */
        CHECK(!r.unlocked[1] && !r.unlocked[7]);
        r.unlocked[3] = 1; r.at[3] = 333;
        CHECK(trophy_unlocks_save(FILE_NAME, &r, "NPWR99999_00") != 0);   /* and is not written over */
        let_go();
    } else {                                                 /* root reads any file: the failed read by hand */
        memset(&r, 0, sizeof r);
        r.unlocked[3] = 1; r.at[3] = 333;
    }
    /* Readable again: the new unlock joins the earlier ones, which keep their times. */
    r.unlocked[7] = 1; r.at[7] = 999;
    CHECK(trophy_unlocks_save(FILE_NAME, &r, "NPWR99999_00") == 0);
    CHECK(trophy_unlocks_load(FILE_NAME, &u) == 0);
    CHECK(u.unlocked[1] && u.at[1] == 111 && u.unlocked[3] && u.at[3] == 333 && u.unlocked[7] && u.at[7] == 777);
    remove(FILE_NAME);
    puts("Trophy unlocks across a failed read: PASS");
    return 0;
}
