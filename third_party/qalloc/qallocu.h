#ifndef QALLOCU_H
#define QALLOCU_H

#include "qalloc.h"
#include <stdint.h>
#include <stdbool.h>

// The compiler needs to see these internals to do pointer math in qallocu.c
struct QRegion {
    size_t capacity;
    size_t offset;
    uint8_t *buffer;
};

// Forward declarations
typedef struct QallocU QallocU;

QallocU* qallocu_create(size_t default_chunk_size);
void qallocu_destroy(QallocU* u);
void* qallocu_alloc(QallocU* u, size_t size);
void qallocu_loan(QallocU* u, void* ptr);
bool qallocu_return(QallocU* u, void* ptr);

#endif // QALLOCU_H