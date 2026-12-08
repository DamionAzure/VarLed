#ifndef QALLOC_OS_H
#define QALLOC_OS_H

/*
 * Internal-only OS memory shim for the Qalloc family (qalloc, qallocp,
 * qallocr, qallocu). NOT part of the public API — none of qalloc*.h
 * include this; it exists purely so the four qalloc*.c files don't each
 * hardcode a Windows-only VirtualAlloc/VirtualFree call.
 *
 * Deliberately NOT the same split runtime.c's own pthread shim uses,
 * despite both starting from a _WIN32 check — that split (native Windows
 * vs. MinGW/Cygwin) tracks pthread.h availability, and MinGW-w64 genuinely
 * ships a real <pthread.h> via winpthreads. mmap is a different story:
 * MinGW-w64 does NOT bundle <sys/mman.h> the way it bundles pthreads —
 * only Cygwin's full POSIX layer provides a real mmap. So MinGW is routed
 * to the VirtualAlloc branch here, alongside native Windows, and only
 * Cygwin goes down the POSIX/mmap path. (First draft of this file copied
 * runtime.c's split verbatim without checking that distinction — that
 * would have compiled fine on Linux/macOS/Cygwin but failed outright on
 * plain MinGW-w64, since <sys/mman.h> simply isn't there.)
 *
 * qalloc_os_reserve/release are RESERVE+COMMIT semantics (the memory is
 * usable immediately, zero-initialized) on both platforms — matching
 * what every qalloc*.c call site already assumed VirtualAlloc gave it.
 *
 * NOT compiled or tested on an actual Windows OR MinGW toolchain in this
 * sandbox (same caveat runtime.c's own Windows shim states) — written
 * directly from documented VirtualAlloc/mmap behavior, not verified by
 * building it there. Please report back anything that doesn't compile or
 * behave as written here.
 */

#if defined(_WIN32) && !defined(__CYGWIN__)

#include <windows.h>

static inline void *qalloc_os_reserve(size_t size) {
    return VirtualAlloc(NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
}

/* VirtualFree(..., MEM_RELEASE) ignores the size argument entirely (it
 * must release the WHOLE region from the matching VirtualAlloc) — `size`
 * is accepted here only so both platforms share one call signature; it's
 * unused on this branch. */
static inline void qalloc_os_release(void *ptr, size_t size) {
    (void)size;
    if (ptr) VirtualFree(ptr, 0, MEM_RELEASE);
}

#else  /* POSIX */

#include <stddef.h>
#include <sys/mman.h>

static inline void *qalloc_os_reserve(size_t size) {
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return (p == MAP_FAILED) ? NULL : p;
}

/* Unlike VirtualFree, munmap DOES require the exact size of the mapping —
 * every call site below has it on hand (either stored directly, e.g.
 * QallocP's total_capacity, or trivially recomputable, e.g. QRegion's
 * original request size = usable capacity + sizeof(QRegion)). */
static inline void qalloc_os_release(void *ptr, size_t size) {
    if (ptr) munmap(ptr, size);
}

#endif

#endif /* QALLOC_OS_H */
