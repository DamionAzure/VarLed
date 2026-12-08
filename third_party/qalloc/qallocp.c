#include "qallocp.h"
#include "qalloc_os.h"

// Each block has a hidden header pointing to the next free block
typedef struct QallocP_Node {
    struct QallocP_Node* next;
} QallocP_Node;

struct QallocP {
    size_t block_size;       // Size of the usable data per block
    uint8_t* raw_memory;     // The giant OS-level buffer
    size_t total_capacity;   // Total size of raw_memory
    size_t total_blocks;     // raw_memory's block count (total_capacity / block_size)
    QallocP_Node* free_list; // Pointer to the first available block
    uint8_t* allocated;      // One byte per block: 1 = currently handed out
                              // to a caller, 0 = free. Lets qallocp_free
                              // reject a double-free instead of silently
                              // corrupting the free list into a self-loop
                              // (see qallocp_free below).
};

QallocP* qallocp_create(size_t block_size, size_t total_blocks) {
    // total_blocks == 0 would make the free-list-linking loop below compute
    // `total_blocks - 1` on an unsigned type, wrapping to SIZE_MAX and
    // writing node->next pointers far outside the allocated buffer.
    if (total_blocks == 0) return NULL;

    // Ensure block size is at least big enough to hold our hidden node pointer, and align to 8
    if (block_size < sizeof(QallocP_Node)) block_size = sizeof(QallocP_Node);
    if (block_size > SIZE_MAX - 7) return NULL; // would overflow on align
    block_size = (block_size + 7) & ~(size_t)7;

    if (total_blocks != 0 && block_size > SIZE_MAX / total_blocks) {
        return NULL; // block_size * total_blocks would overflow size_t
    }
    size_t total_capacity = block_size * total_blocks;

    // 1. Ask the OS for the memory (cross-platform — see qalloc_os.h)
    uint8_t* raw_memory = (uint8_t*)qalloc_os_reserve(total_capacity);
    if (!raw_memory) return NULL;

    // Allocate the pool struct separately (or use base Qalloc, but keeping it simple here)
    QallocP* p = (QallocP*)qalloc_os_reserve(sizeof(QallocP));
    if (!p) {
        qalloc_os_release(raw_memory, total_capacity);
        return NULL;
    }

    uint8_t* allocated = (uint8_t*)qalloc_os_reserve(total_blocks);
    if (!allocated) {
        qalloc_os_release(raw_memory, total_capacity);
        qalloc_os_release(p, sizeof(QallocP));
        return NULL;
    }

    p->block_size = block_size;
    p->raw_memory = raw_memory;
    p->total_capacity = total_capacity;
    p->total_blocks = total_blocks;
    p->allocated = allocated;   // zero-initialized by qalloc_os_reserve —
                                 // matches every block starting out free

    // 2. Link all the blocks together into the free list
    p->free_list = (QallocP_Node*)raw_memory;
    QallocP_Node* current = p->free_list;
    for (size_t i = 0; i < total_blocks - 1; i++) {
        current->next = (QallocP_Node*)(raw_memory + (i + 1) * block_size);
        current = current->next;
    }
    current->next = NULL; // Last block points to NULL

    return p;
}

void* qallocp_alloc(QallocP* p) {
    if (!p || !p->free_list) return NULL; // Pool is empty

    // Pop the first block off the free list
    QallocP_Node* node = p->free_list;
    p->free_list = node->next;

    size_t idx = ((uint8_t*)node - p->raw_memory) / p->block_size;
    p->allocated[idx] = 1;

    // Return the memory address of the node (the user doesn't know about the hidden header)
    return (void*)node;
}

bool qallocp_free(QallocP* p, void* ptr) {
    if (!p || !ptr) return false;

    // Check if pointer is within our pool's bounds
    if ((uint8_t*)ptr < p->raw_memory || (uint8_t*)ptr >= p->raw_memory + p->total_capacity) {
        return false; // Pointer doesn't belong to this pool
    }

    // Must land exactly on a block boundary -- a pointer that's merely
    // WITHIN range but not block-aligned (e.g. `ptr + 1`) would otherwise
    // be pushed onto the free list as if it were a real block, corrupting
    // later allocations just as surely as a double-free would.
    size_t offset = (uint8_t*)ptr - p->raw_memory;
    if (offset % p->block_size != 0) return false;
    size_t idx = offset / p->block_size;

    // Reject a double-free instead of silently corrupting the free list.
    // Without this, freeing the same block twice pushes the same node
    // onto the list twice; the second push overwrites its ->next to
    // point at the list's current head (itself, the first time this
    // happens), and a subsequent qallocp_alloc() can then hand out the
    // same memory as two logically-distinct "different" allocations.
    // Confirmed by direct testing before this fix.
    if (!p->allocated[idx]) return false;
    p->allocated[idx] = 0;

    // Push the block back onto the free list
    QallocP_Node* node = (QallocP_Node*)ptr;
    node->next = p->free_list;
    p->free_list = node;

    return true;
}

void qallocp_destroy(QallocP* p) {
    if (!p) return;
    qalloc_os_release(p->raw_memory, p->total_capacity);
    qalloc_os_release(p->allocated, p->total_blocks);
    qalloc_os_release(p, sizeof(QallocP));
}