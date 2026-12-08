#include "qallocr.h"
#include "qalloc_os.h"
#include <string.h>

struct QallocR {
    uint8_t* buffer;
    size_t capacity;
    size_t head; // Where the next write goes
};

QallocR* qallocr_create(size_t capacity) {
    uint8_t* buffer = (uint8_t*)qalloc_os_reserve(capacity);
    if (!buffer) return NULL;

    QallocR* r = (QallocR*)qalloc_os_reserve(sizeof(QallocR));
    if (!r) {
        qalloc_os_release(buffer, capacity);
        return NULL;
    }

    r->buffer = buffer;
    r->capacity = capacity;
    r->head = 0;

    return r;
}

void* qallocr_push(QallocR* r, void* data, size_t size) {
    if (!r || !data || size == 0) return NULL;

    // Same overflow guard as qalloc(): reject sizes that would wrap when
    // rounded up to 8 bytes, before they can be compared against capacity.
    if (size > SIZE_MAX - 7) return NULL;
    size_t aligned_size = (size + 7) & ~(size_t)7;

    // If the data is bigger than the entire buffer, we can't store it.
    if (aligned_size > r->capacity) return NULL;

    // Check if we are about to wrap around (subtraction form avoids
    // overflowing r->head + aligned_size when head is near SIZE_MAX).
    if (aligned_size > r->capacity - r->head) {
        // Wrap around to the beginning
        r->head = 0; 
    }

    // Copy the data into the ring buffer
    void* dest = &r->buffer[r->head];
    memcpy(dest, data, size);

    // Advance the head
    r->head += aligned_size;

    return dest;
}

void qallocr_destroy(QallocR* r) {
    if (!r) return;
    qalloc_os_release(r->buffer, r->capacity);
    qalloc_os_release(r, sizeof(QallocR));
}