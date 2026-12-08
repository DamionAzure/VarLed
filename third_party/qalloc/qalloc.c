#include "qalloc.h"
#include "qalloc_os.h"
#include <string.h>

struct QRegion {
    size_t capacity;
    size_t offset;
    uint8_t *buffer;
};

QRegion* qregion_create(size_t capacity) {
    /* 1. Ask the OS directly for raw memory (no malloc!) — cross-platform
     * via qalloc_os_reserve (VirtualAlloc on Windows, mmap on POSIX; see
     * qalloc_os.h). */
    uint8_t *raw_buffer = (uint8_t*)qalloc_os_reserve(capacity);

    if (!raw_buffer) {
        return NULL; // OS refused to give memory
    }

    // 2. Put the QRegion struct at the very start of this raw memory
    QRegion *region = (QRegion*)raw_buffer;

    // 3. The usable buffer starts right after the struct
    region->capacity = capacity - sizeof(QRegion);
    region->offset = 0;
    region->buffer = raw_buffer + sizeof(QRegion);

    return region;
}

void qregion_destroy(QRegion *region) {
    if (!region) return;
    /* Original raw allocation size = usable capacity + the QRegion header
     * that lives at the front of that same block (see qregion_create) —
     * recomputed here rather than stored separately, since it's exactly
     * what qalloc_os_release's POSIX (munmap) branch needs and Windows'
     * VirtualFree branch simply ignores. */
    size_t raw_size = region->capacity + sizeof(QRegion);
    qalloc_os_release(region, raw_size);
}

void qregion_reset(QRegion *region) {
    if (!region) return;
    // O(1) wipe: just move the offset back to 0. 
    // No need to actually zero the memory unless security requires it.
    region->offset = 0;
}

void* qalloc(QRegion *region, size_t size) {
    if (!region || size == 0) {
        return NULL; 
    }

    // Round size up to an 8-byte multiple. Guard against overflow first:
    // if `size` is within 7 of SIZE_MAX, `size + 7` wraps around to a tiny
    // number, which would then sail past the capacity check below and hand
    // back a pointer with far less room behind it than the caller asked
    // for (a classic integer-overflow-to-buffer-overflow bug).
    if (size > SIZE_MAX - 7) {
        return NULL; // requested size unrepresentable once aligned
    }
    size_t aligned_size = (size + 7) & ~(size_t)7;

    // offset + aligned_size can itself overflow if offset is already huge;
    // check it as a subtraction instead of an addition so it can't wrap.
    if (aligned_size > region->capacity - region->offset) {
        return NULL; // Not enough space
    }
    
    void *ptr = (void*)&region->buffer[region->offset];
    region->offset += aligned_size;

    return ptr;
}

// Note: I removed qalloc_grow and qalloc_realloc. 
// In an arena/bump allocator, reallocating individual pointers breaks 
// pointers held by other parts of your VM. If you need long-lived, 
// growable memory, you should implement Qalloc-U (linked list of regions).