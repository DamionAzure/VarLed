#ifndef QALLOC_H
#define QALLOC_H

#include <stddef.h>
#include <stdint.h>

// Forward declaration (Opaque pointer)
typedef struct QRegion QRegion;

// Create a new memory region backed by OS memory
QRegion* qregion_create(size_t capacity);

// Destroy the region and return memory to the OS
void qregion_destroy(QRegion *region);

// Quickly frees all allocations in the region without deallocating the memory
void qregion_reset(QRegion *region);

// Allocate aligned memory from the region
void* qalloc(QRegion *region, size_t size);

#endif // QALLOC_H