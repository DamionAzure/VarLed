#ifndef QALLOCP_H
#define QALLOCP_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>   /* size_t — previously relied on windows.h pulling
                        * this in transitively; now needed directly since
                        * qallocp.c is cross-platform (see qalloc_os.h) */

typedef struct QallocP QallocP;

// Create a pool for a specific fixed block size
QallocP* qallocp_create(size_t block_size, size_t total_blocks);

// Allocate one block from the pool
void* qallocp_alloc(QallocP* p);

// Free one block back to the pool (O(1), no fragmentation!)
bool qallocp_free(QallocP* p, void* ptr);

// Destroy the entire pool
void qallocp_destroy(QallocP* p);

#endif