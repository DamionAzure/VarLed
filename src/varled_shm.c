#include "varled_internal.h"
#include "qalloc_shm.h"
#include <errno.h>
#if !(defined(_WIN32) && !defined(__CYGWIN__))
#include <fcntl.h>
#include <unistd.h>
#include <sys/file.h>
#include <sys/stat.h>
#endif

void *vl_shm_create(const char *name, size_t reserve, int *err) {
    void *p = qalloc_shm_open(name, reserve, 1, NULL);
    if (!p && err) *err = (errno == EEXIST) ? VL_ERR_EXISTS : VL_ERR_MAP;
    return p;
}
void *vl_shm_attach(const char *name, size_t *size_out) {
    return qalloc_shm_open(name, 0, 0, size_out);
}
void vl_shm_unmap(void *p, size_t size) { qalloc_shm_close(p, size); }
int vl_shm_unlink(const char *name) { return qalloc_shm_remove(name); }

void *vl_shm_create_id(const char *name, size_t reserve, int *err, VLShmId *id) {
    unsigned long long d = 0, i = 0;
    void *p = qalloc_shm_open_id(name, reserve, 1, NULL, &d, &i);
    if (!p && err) *err = (errno == EEXIST) ? VL_ERR_EXISTS : VL_ERR_MAP;
    if (p && id) { id->dev = d; id->ino = i; }
    return p;
}
void *vl_shm_attach_id(const char *name, size_t *size_out, VLShmId *id) {
    unsigned long long d = 0, i = 0;
    void *p = qalloc_shm_open_id(name, 0, 0, size_out, &d, &i);
    if (p && id) { id->dev = d; id->ino = i; }
    return p;
}
int vl_shm_same(const char *name, const VLShmId *id) { return qalloc_shm_same(name, id->dev, id->ino); }
int vl_shm_unlink_if(const char *name, const VLShmId *id) { return qalloc_shm_remove_if(name, id->dev, id->ino); }
long long vl_shm_age_ms(const char *name) { return qalloc_shm_age_ms(name); }

#if !(defined(_WIN32) && !defined(__CYGWIN__))
/* Janitor singleton + watch fd. Opens the region object, checks it is the one with identity `id`, and
 * takes an exclusive non-blocking flock on it. The lock belongs to the open file description, so it
 * survives fork() into the janitor and is released by the kernel when the janitor dies, however it
 * dies (SIGKILL included). Returns the fd (>= 0) on success, -2 if another janitor already holds the
 * lock, -1 on any other failure. A filesystem without flock support still yields the fd (no
 * singleton, but the watch still works). */
int vl_shm_janitor_open(const char *name, const VLShmId *id) {
    int fd = qalloc_shm_fd(name);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || (id->ino && ((unsigned long long)st.st_ino != id->ino || (unsigned long long)st.st_dev != id->dev))) { close(fd); return -1; }
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    if (flock(fd, LOCK_EX | LOCK_NB) != 0 && (errno == EWOULDBLOCK || errno == EAGAIN)) { close(fd); return -2; }
    return fd;
}
/* Is the region this fd refers to still linked under a name? (Linux: st_nlink; elsewhere, compare the
 * name's identity.) Uses only fstat on the hot path, so it is safe in a fork child. */
int vl_shm_fd_alive(int fd, const char *name, const VLShmId *id) {
#ifdef __linux__
    struct stat st; (void)name; (void)id;
    return fstat(fd, &st) == 0 && st.st_nlink > 0;
#else
    (void)fd; return vl_shm_same(name, id);
#endif
}
#else
int vl_shm_janitor_open(const char *name, const VLShmId *id) { (void)name; (void)id; return -1; }
int vl_shm_fd_alive(int fd, const char *name, const VLShmId *id) { (void)fd; (void)name; (void)id; return 1; }
#endif
