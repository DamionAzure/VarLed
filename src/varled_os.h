#ifndef VARLED_OS_H
#define VARLED_OS_H
/* Tiny OS shim: every platform-specific call VarLed makes outside the shared-mapping layer
 * (qalloc_shm.h). Native Windows (MinGW) uses the _WIN32 branch; Linux, macOS and
 * Cygwin/MSYS2 use POSIX. The Windows branch is cross-compile-checked only, never run. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#if defined(_WIN32) && !defined(__CYGWIN__)
#include <windows.h>
#include <process.h>
static inline void     vl_yield(void)            { SwitchToThread(); }
static inline void     vl_sleep_us(uint64_t us)  { Sleep((DWORD)((us + 999) / 1000)); }
static inline uint64_t vl_now_ms(void)           { return (uint64_t)GetTickCount64(); }
static inline uint32_t vl_pid(void)              { return (uint32_t)GetCurrentProcessId(); }
static inline int      vl_pid_alive(uint32_t pid) {
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h) return GetLastError() == ERROR_ACCESS_DENIED;   /* exists but not ours; gone otherwise */
    int alive = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    CloseHandle(h);
    return alive;
}
static inline uint32_t vl_pidns(void) { return 0; }   /* no PID namespaces on native Windows */
static inline int vl_rename_replace(const char *from, const char *to) {
    return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING) ? 0 : -1;
}
static inline void vl_unlink_file(const char *p) { DeleteFileA(p); }

/* threads: C-style start routine, joined once */
typedef HANDLE vl_thread_t;
typedef struct { void *(*fn)(void *); void *arg; } vl_thread_start_t;
static inline DWORD WINAPI vl_thread_tramp(LPVOID p) {
    vl_thread_start_t st = *(vl_thread_start_t *)p; free(p); st.fn(st.arg); return 0;
}
static inline int vl_thread_create(vl_thread_t *t, void *(*fn)(void *), void *arg) {
    vl_thread_start_t *st = malloc(sizeof *st);
    if (!st) return -1;
    st->fn = fn; st->arg = arg;
    *t = CreateThread(NULL, 0, vl_thread_tramp, st, 0, NULL);
    if (!*t) { free(st); return -1; }
    return 0;
}
static inline void vl_thread_join(vl_thread_t t) { WaitForSingleObject(t, INFINITE); CloseHandle(t); }
/* index of the lowest set bit; x != 0 */
static inline int vl_ctz64(uint64_t x) {
#if defined(_MSC_VER)
    unsigned long i; _BitScanForward64(&i, x); return (int)i;
#else
    return __builtin_ctzll(x);
#endif
}
#else
#include <errno.h>
#include <sched.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
static inline void     vl_yield(void)            { sched_yield(); }
static inline void     vl_sleep_us(uint64_t us)  { struct timespec t = {(time_t)(us / 1000000u), (long)(us % 1000000u) * 1000}; nanosleep(&t, NULL); }
static inline uint64_t vl_now_ms(void)           { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u; }
static inline uint32_t vl_pid(void)              { return (uint32_t)getpid(); }
static inline int      vl_pid_alive(uint32_t pid) { return kill((pid_t)pid, 0) == 0 || errno != ESRCH; }
/* PID namespace id (Linux: inode of /proc/self/ns/pid; 0 where unavailable). */
static inline uint32_t vl_pidns(void) {
    static uint32_t ns; static int known;
    if (!known) { struct stat st; ns = stat("/proc/self/ns/pid", &st) == 0 ? (uint32_t)st.st_ino : 0; known = 1; }
    return ns;
}
static inline int      vl_rename_replace(const char *from, const char *to) { return rename(from, to); }
static inline void     vl_unlink_file(const char *p) { unlink(p); }

#include <pthread.h>
typedef pthread_t vl_thread_t;
static inline int  vl_thread_create(vl_thread_t *t, void *(*fn)(void *), void *arg) { return pthread_create(t, NULL, fn, arg); }
static inline void vl_thread_join(vl_thread_t t) { pthread_join(t, NULL); }
static inline int  vl_ctz64(uint64_t x) { return __builtin_ctzll(x); }
#endif

/* Process token = (pid namespace id << 32) | pid. Liveness by pid alone is wrong across PID
 * namespaces (containers sharing /dev/shm see each other's pids as unknown or as other processes),
 * so a token from another namespace is presumed ALIVE: we never free a region, steal a lock or take
 * over a snapshot from a holder we cannot see. The cost is that such a holder, if it crashes, is
 * not noticed from outside its namespace. */
static inline uint64_t vl_token_of_pid(uint32_t pid) { return ((uint64_t)vl_pidns() << 32) | pid; }
static inline uint64_t vl_my_token(void)             { return vl_token_of_pid(vl_pid()); }
static inline int      vl_token_alive(uint64_t t)    { return (uint32_t)(t >> 32) != vl_pidns() || vl_pid_alive((uint32_t)t); }
#endif

