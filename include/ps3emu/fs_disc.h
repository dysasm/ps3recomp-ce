/* /dev_bdvd is read-only, whatever the host directory behind it allows.
 *
 * Without this a title that opens a disc file for writing, truncates it or
 * deletes it did that to the user's own copy of the game, and was told it had
 * worked. What each call answers was measured in RPCS3 with a probe program on
 * a disc made for it:
 *
 *   open      a directory, whatever the flags                     EISDIR
 *             a file, for writing or with O_TRUNC                 EPERM
 *             a file, O_RDONLY with O_CREAT, O_EXCL or O_APPEND   opened
 *             nothing there, with O_CREAT                         EPERM
 *             nothing there, without                              ENOENT
 *   unlink    a directory                                         EISDIR
 *             anything else, there or not                         EROFS
 *   truncate, mkdir, rmdir, chmod, utime, there or not            EROFS
 *   rename    both paths on the disc                              EROFS
 *             one of them                                         EXDEV
 */
#ifndef PS3EMU_FS_DISC_H
#define PS3EMU_FS_DISC_H

#include "ps3emu/error_codes.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/stat.h>

/* Whether a guest path is on the disc: "//", "." and ".." do not hide it. */
static inline int ps3_fs_on_disc(const char* path)
{
    int depth = 0, disc = 0;
    if (!path || (*path != '/' && *path != '\\')) return 0;
    while (*path) {
        const size_t sep = strspn(path, "/\\");
        path += sep;
        const size_t n = strcspn(path, "/\\");
        if (n == 0) break;
        if (n == 2 && path[0] == '.' && path[1] == '.') {
            if (depth > 0) depth--;
        } else if (!(n == 1 && path[0] == '.')) {
            if (depth++ == 0) disc = n == 8 && memcmp(path, "dev_bdvd", 8) == 0;
        }
        path += n;
    }
    return depth > 0 && disc;
}

/* 0: nothing there, 1: a file, 2: a directory. */
static inline int ps3_fs_host_kind(const char* host)
{
    char p[1200];
    snprintf(p, sizeof p, "%s", host);
    size_t n = strlen(p);
    /* Windows' stat finds no directory named with a separator at its end. */
    while (n > 1 && (p[n - 1] == '/' || p[n - 1] == '\\') && p[n - 2] != ':') p[--n] = '\0';
#ifdef _WIN32
    struct _stat64 st;
    if (_stat64(p, &st) != 0) return 0;
    return (st.st_mode & _S_IFMT) == _S_IFDIR ? 2 : 1;
#else
    struct stat st;
    if (stat(p, &st) != 0) return 0;
    return S_ISDIR(st.st_mode) ? 2 : 1;
#endif
}

/* An open of a disc path. CELL_OK: open it, for reading, with *flags, which has
 * lost the bits that would have made the host create or append. A plain read
 * is not looked at. */
static inline int32_t ps3_fs_disc_open(const char* host, int32_t* flags)
{
    enum { ACCMODE = 3, CREAT = 0100, EXCL = 0200, TRUNC = 01000, APPEND = 02000 };
    if (!(*flags & (ACCMODE | CREAT | EXCL | TRUNC | APPEND))) return CELL_OK;
    switch (ps3_fs_host_kind(host)) {
    case 0:  return (int32_t)((*flags & CREAT) ? CELL_EPERM : CELL_ENOENT);
    case 2:  return (int32_t)CELL_EISDIR;
    default: break;
    }
    if (*flags & (ACCMODE | TRUNC)) return (int32_t)CELL_EPERM;
    *flags &= ~(CREAT | EXCL | APPEND);
    return CELL_OK;
}

static inline int32_t ps3_fs_disc_unlink(const char* host)
{
    return (int32_t)(ps3_fs_host_kind(host) == 2 ? CELL_EISDIR : CELL_EROFS);
}

/* CELL_OK when neither path is on the disc. */
static inline int32_t ps3_fs_disc_rename(const char* from, const char* to)
{
    const int f = ps3_fs_on_disc(from), t = ps3_fs_on_disc(to);
    if (!f && !t) return CELL_OK;
    return (int32_t)(f && t ? CELL_EROFS : CELL_EXDEV);
}

#endif
