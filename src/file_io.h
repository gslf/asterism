#ifndef ASTERISM_FILE_IO_H
#define ASTERISM_FILE_IO_H
#include <fcntl.h>
#include <unistd.h>
#ifdef _WIN32
#include <windows.h>
#include <io.h>
#include <errno.h>
#include <stdint.h>
_Static_assert(sizeof(off_t) >= 8, "compile with _FILE_OFFSET_BITS=64");
static inline ssize_t asterism_pread(int fd, void *dst, size_t len, int64_t offset) {
    OVERLAPPED ov = {.Offset = (DWORD)offset, .OffsetHigh = (DWORD)((uint64_t)offset >> 32)};
    DWORD got = 0;
    if (!ReadFile((HANDLE)_get_osfhandle(fd), dst, (DWORD)(len > 0x40000000 ? 0x40000000 : len), &got, &ov)) {
        if (GetLastError() == ERROR_HANDLE_EOF) return 0;
        errno = EIO;
        return -1;
    }
    return got;
}
#define ASTERISM_BINARY O_BINARY
#else
#define asterism_pread pread
#define ASTERISM_BINARY 0
#endif
#endif
