#ifndef QALLOC_SHM_H
#define QALLOC_SHM_H
/* Shared-mapping variant of qalloc_os.h, added by VarLed. The original
 * qalloc_os.h (private anonymous memory) is untouched. Sparse: no page is
 * committed until touched. The Windows branch is cross-compile-checked only. */
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32) && !defined(__CYGWIN__)
#include <windows.h>
#include <winioctl.h>
#include <errno.h>
/* Windows: the region is a sparse file in %TEMP% mapped with MapViewOfFile, so (like a POSIX
 * shm object) it outlives the process that created it. Destroy deletes the file; that fails
 * while any process still has it mapped. On a non-NTFS temp volume the file is not sparse. */
static inline int qalloc_shm_path(const char *name, char *out, size_t cap) {
    char tmp[MAX_PATH];
    DWORD n = GetTempPathA((DWORD)sizeof tmp, tmp);
    if (n == 0 || n >= sizeof tmp) return 0;
    return snprintf(out, cap, "%svarled-%s.shm", tmp, name) < (int)cap;
}
static inline void *qalloc_shm_open(const char *name, size_t size, int create, size_t *got) {
    char path[MAX_PATH + 64];
    if (!qalloc_shm_path(name, path, sizeof path)) { errno = EINVAL; return NULL; }
    HANDLE f = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           create ? CREATE_NEW : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        errno = (GetLastError() == ERROR_FILE_EXISTS || GetLastError() == ERROR_ALREADY_EXISTS) ? EEXIST : ENOENT;
        return NULL;
    }
    LARGE_INTEGER sz;
    if (create) {
        DWORD ret; sz.QuadPart = (LONGLONG)size;
        DeviceIoControl(f, FSCTL_SET_SPARSE, NULL, 0, NULL, 0, &ret, NULL);   /* best effort */
        if (!SetFilePointerEx(f, sz, NULL, FILE_BEGIN) || !SetEndOfFile(f)) goto fail;
    } else {
        if (!GetFileSizeEx(f, &sz) || sz.QuadPart == 0) { CloseHandle(f); errno = ENOENT; return NULL; }
        size = (size_t)sz.QuadPart;
    }
    HANDLE m = CreateFileMappingA(f, NULL, PAGE_READWRITE, (DWORD)((unsigned long long)size >> 32), (DWORD)size, NULL);
    if (!m) goto fail;
    void *p = MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    CloseHandle(m); CloseHandle(f);       /* the view keeps the file open until unmapped */
    if (!p) { if (create) DeleteFileA(path); errno = ENOMEM; return NULL; }
    if (got) *got = size;
    return p;
fail:
    CloseHandle(f);
    if (create) DeleteFileA(path);
    errno = ENOMEM;
    return NULL;
}
/* Identity of the object a name refers to (POSIX: st_dev/st_ino). Windows keeps 0/0 = "unknown":
 * DeleteFile already refuses to remove a file that is still mapped, so no check is needed there. */
static inline void *qalloc_shm_open_id(const char *name, size_t size, int create, size_t *got,
                                       unsigned long long *dev, unsigned long long *ino) {
    if (dev) *dev = 0; if (ino) *ino = 0;
    return qalloc_shm_open(name, size, create, got);
}
static inline int qalloc_shm_same(const char *name, unsigned long long dev, unsigned long long ino) {
    (void)name; (void)dev; (void)ino; return 1;
}
static inline int qalloc_shm_fd(const char *name) { (void)name; return -1; }   /* no janitor fd on Windows */
/* Age in ms since the file was created; -1 if it does not exist. */
static inline long long qalloc_shm_age_ms(const char *name) {
    char path[MAX_PATH + 64];
    DWORD n = GetTempPathA(MAX_PATH, path);
    if (!n || n >= MAX_PATH) return -1;
    snprintf(path + n, sizeof path - n, "varled-%s.shm", name);
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &d)) return -1;
    FILETIME now; GetSystemTimeAsFileTime(&now);
    unsigned long long a = ((unsigned long long)d.ftCreationTime.dwHighDateTime << 32) | d.ftCreationTime.dwLowDateTime;
    unsigned long long b = ((unsigned long long)now.dwHighDateTime << 32) | now.dwLowDateTime;
    return b > a ? (long long)((b - a) / 10000ULL) : 0;
}
static inline void qalloc_shm_close(void *p, size_t size) { (void)size; if (p) UnmapViewOfFile(p); }
static inline int qalloc_shm_remove(const char *name) {
    char path[MAX_PATH + 64];
    if (!qalloc_shm_path(name, path, sizeof path)) return -1;
    return DeleteFileA(path) ? 0 : -1;
}
#else
#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
/* create != 0: O_EXCL create + ftruncate(size). Else attach; *got = file size.
 * Returns NULL on failure with errno set (EEXIST when create collides).
   dev and ino (optional) receive the identity of the object that was actually mapped, taken from
 * the same fd, so a caller can later tell "my region" from "a new region with the same name". */
static inline void *qalloc_shm_open_id(const char *name, size_t size, int create, size_t *got,
                                       unsigned long long *dev, unsigned long long *ino) {
    char full[128]; snprintf(full, sizeof full, "/varled-%s", name);
    int fd = shm_open(full, create ? (O_CREAT | O_EXCL | O_RDWR) : O_RDWR, 0600);
    if (fd < 0) return NULL;
    struct stat st;
    if (create) {
        if (ftruncate(fd, (off_t)size) != 0) { int e = errno; close(fd); shm_unlink(full); errno = e; return NULL; }
        if (fstat(fd, &st) != 0) memset(&st, 0, sizeof st);
    } else {
        if (fstat(fd, &st) != 0 || st.st_size == 0) { close(fd); errno = ENOENT; return NULL; }
        size = (size_t)st.st_size;
    }
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    int e = errno; close(fd);
    if (p == MAP_FAILED) { if (create) shm_unlink(full); errno = e; return NULL; }
    if (got) *got = size;
    if (dev) *dev = (unsigned long long)st.st_dev;
    if (ino) *ino = (unsigned long long)st.st_ino;
    return p;
}
static inline void *qalloc_shm_open(const char *name, size_t size, int create, size_t *got) {
    return qalloc_shm_open_id(name, size, create, got, NULL, NULL);
}
/* 1 if `name` currently refers to the object with this identity, else 0 (gone or replaced). */
static inline int qalloc_shm_same(const char *name, unsigned long long dev, unsigned long long ino) {
    char full[128]; snprintf(full, sizeof full, "/varled-%s", name);
    int fd = shm_open(full, O_RDONLY, 0);
    if (fd < 0) return 0;
    struct stat st; int same = fstat(fd, &st) == 0 && (unsigned long long)st.st_dev == dev && (unsigned long long)st.st_ino == ino;
    close(fd);
    return same;
}
/* A read-write fd on the object `name` currently refers to (caller closes), or -1. */
static inline int qalloc_shm_fd(const char *name) {
    char full[128]; snprintf(full, sizeof full, "/varled-%s", name);
    return shm_open(full, O_RDWR, 0);
}
/* Age in ms since the object's status last changed (= when it was created and sized); -1 if gone. */
static inline long long qalloc_shm_age_ms(const char *name) {
    char full[128]; snprintf(full, sizeof full, "/varled-%s", name);
    int fd = shm_open(full, O_RDONLY, 0);
    if (fd < 0) return -1;
    struct stat st; int ok = fstat(fd, &st) == 0; close(fd);
    if (!ok) return -1;
    struct timespec now; clock_gettime(CLOCK_REALTIME, &now);
    long long ms = ((long long)now.tv_sec - (long long)st.st_ctim.tv_sec) * 1000LL + ((long long)now.tv_nsec - (long long)st.st_ctim.tv_nsec) / 1000000LL;
    return ms < 0 ? 0 : ms;
}
static inline void qalloc_shm_close(void *p, size_t size) { if (p) munmap(p, size); }
static inline int qalloc_shm_remove(const char *name) {
    char full[128]; snprintf(full, sizeof full, "/varled-%s", name);
    return shm_unlink(full);
}
#endif
/* Remove `name` only if it still refers to the object with this identity. Returns 0 if removed,
 * -1 if it was gone or had been replaced by a different object (then nothing is touched). There is
 * an unavoidable few-microsecond window between the check and the unlink (POSIX has no unlink-by-
 * inode); it is far smaller than the grace periods this guards. */
static inline int qalloc_shm_remove_if(const char *name, unsigned long long dev, unsigned long long ino) {
    if (!qalloc_shm_same(name, dev, ino)) return -1;
    return qalloc_shm_remove(name);
}
#endif
