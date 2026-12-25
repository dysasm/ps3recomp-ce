/* libs/filesystem/cellFs.c under names of its own: test_fs_disc.cpp has
 * runtime/ppu/ppu_fs.cpp's handlers of the same names beside it. */
#include "../libs/filesystem/cellFs.c"

int32_t lib_open(uint32_t path, int32_t flags, uint32_t fd)
{ return cellFsOpen((const char*)(uintptr_t)path, flags, (CellFsFd*)(uintptr_t)fd, NULL, 0); }
int32_t lib_close(int32_t fd)                      { return cellFsClose(fd); }
int32_t lib_truncate(uint32_t path)                { return cellFsTruncate((const char*)(uintptr_t)path, 5); }
int32_t lib_chmod(uint32_t path)                   { return cellFsChmod((const char*)(uintptr_t)path, 0666); }
int32_t lib_mkdir(uint32_t path)                   { return cellFsMkdir((const char*)(uintptr_t)path, 0777); }
int32_t lib_unlink(uint32_t path)                  { return cellFsUnlink((const char*)(uintptr_t)path); }
int32_t lib_rename(uint32_t from, uint32_t to)
{ return cellFsRename((const char*)(uintptr_t)from, (const char*)(uintptr_t)to); }
