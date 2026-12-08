#ifndef QALLOCR_H
#define QALLOCR_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>   /* size_t — see qallocp.h's identical note */

typedef struct QallocR QallocR;

QallocR* qallocr_create(size_t capacity);

// Push data into the ring buffer. Returns the pointer where it was stored.
// NULL only means data/size were invalid or size > the ring's total
// capacity -- it does NOT mean "buffer full". If the buffer is full,
// qallocr_push ALWAYS silently overwrites the oldest data and returns a
// valid (non-NULL) pointer to the new location; it never refuses a
// same-size write just because the ring has wrapped. A caller still
// holding an OLDER pointer returned by an earlier push has no way to
// know -- via this function's return value or otherwise -- that the
// data behind it may have just been overwritten. Confirmed by direct
// testing: this comment previously claimed a NULL return on wraparound,
// which the implementation has never actually done.
void* qallocr_push(QallocR* r, void* data, size_t size);

// Destroy the ring buffer
void qallocr_destroy(QallocR* r);

#endif