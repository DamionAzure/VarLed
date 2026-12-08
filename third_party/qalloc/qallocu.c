#include "qallocu.h"
#include "qalloc_os.h"

// A single chunk in the Qalloc-U linked list
typedef struct QallocU_Chunk QallocU_Chunk;
struct QallocU_Chunk {
    QRegion* region;                  
    size_t active_ref_count;          
    QallocU_Chunk* next;              // <-- Now we can use the typedef here!
};

// Hidden header placed immediately before every pointer qallocu_alloc()
// hands back. Exists so qallocu_loan/qallocu_return can track how many
// live references THIS SPECIFIC allocation has, instead of only being
// able to touch the chunk's shared active_ref_count (which is what the
// use-after-free below came from). 8 bytes, keeps the user-visible
// pointer's alignment unchanged.
typedef struct {
    uint32_t magic;
    uint32_t refcount;
} QallocU_AllocHeader;

#define QALLOCU_ALLOC_MAGIC 0x51414C55u   /* "QALU" */

// The master Qalloc-U struct
struct QallocU {
    QallocU_Chunk* head;              // <-- Using the typedef for the chunk
    QRegion* meta_arena;              
    size_t default_chunk_size;        
};

QallocU* qallocu_create(size_t default_chunk_size) {
    // 1. Allocate the master struct directly from the OS (cross-platform)
    QallocU* u = (QallocU*)qalloc_os_reserve(sizeof(QallocU));
    if (!u) return NULL;

    // 2. Create a small Qalloc arena just for storing our linked list metadata (QallocU_Chunk structs)
    // 64KB is plenty for metadata
    u->meta_arena = qregion_create(64 * 1024); 
    u->default_chunk_size = default_chunk_size;
    u->head = NULL;

    return u;
}

void qallocu_destroy(QallocU* u) {
    if (!u) return;
    
    // 1. Walk the linked list and destroy all data regions
    struct QallocU_Chunk* current = u->head;
    while (current) {
        struct QallocU_Chunk* next = current->next;
        qregion_destroy(current->region); // Destroy the data arena
        // Note: We don't free the QallocU_Chunk struct itself, because it lives in meta_arena, 
        // which we are about to destroy entirely.
        current = next;
    }

    // 2. Destroy the meta arena (frees all the chunk structs at once)
    qregion_destroy(u->meta_arena);

    // 3. Free the master struct
    qalloc_os_release(u, sizeof(QallocU));
}

void* qallocu_alloc(QallocU* u, size_t size) {
    if (!u) return NULL;
    if (size > SIZE_MAX - sizeof(QallocU_AllocHeader)) return NULL; // overflow guard
    size_t total = size + sizeof(QallocU_AllocHeader);

    // Try to allocate in the head chunk first
    if (u->head) {
        void* raw = qalloc(u->head->region, total);
        if (raw) {
            QallocU_AllocHeader* h = (QallocU_AllocHeader*)raw;
            h->magic = QALLOCU_ALLOC_MAGIC;
            h->refcount = 1;   // qallocu_alloc's own implicit reference
            u->head->active_ref_count++; // Track that this chunk holds active data
            return (void*)(h + 1);
        }
    }

    // If we get here, the current chunk is full (or doesn't exist). We need to GROW.
    // 1. Allocate a new data region using base Qalloc
    QRegion* new_region = qregion_create(u->default_chunk_size);
    if (!new_region) return NULL; // OS out of memory

    // 2. Allocate a new metadata node using our meta_arena
    struct QallocU_Chunk* new_chunk = (struct QallocU_Chunk*)qalloc(u->meta_arena, sizeof(struct QallocU_Chunk));
    if (!new_chunk) {
        qregion_destroy(new_region); // Cleanup if meta arena is somehow full
        return NULL;
    }

    // 3. Setup the new chunk and link it to the front of the list
    new_chunk->region = new_region;
    new_chunk->active_ref_count = 0;
    new_chunk->next = u->head;
    u->head = new_chunk;

    // 4. Allocate the memory in the new chunk
    void* raw = qalloc(new_chunk->region, total);
    if (!raw) return NULL;
    QallocU_AllocHeader* h = (QallocU_AllocHeader*)raw;
    h->magic = QALLOCU_ALLOC_MAGIC;
    h->refcount = 1;
    new_chunk->active_ref_count++;
    return (void*)(h + 1);
}

// Helper function to find which chunk a pointer belongs to
static struct QallocU_Chunk* find_chunk(QallocU* u, void* ptr) {
    struct QallocU_Chunk* current = u->head;
    while (current) {
        uint8_t* start = current->region->buffer;
        uint8_t* end = start + current->region->capacity;
        
        // Check if pointer falls within this chunk's bounds
        if ((uint8_t*)ptr >= start && (uint8_t*)ptr < end) {
            return current;
        }
        current = current->next;
    }
    return NULL;
}

void qallocu_loan(QallocU* u, void* ptr) {
    if (!u || !ptr) return;

    // find_chunk first, before ever touching the header -- if the chunk
    // this pointer used to belong to has already been destroyed (fully
    // returned by someone else), the header's memory may be unmapped;
    // find_chunk correctly returns NULL for that case since destroying a
    // chunk unlinks it from the list first.
    struct QallocU_Chunk* chunk = find_chunk(u, ptr);
    if (!chunk) return;

    QallocU_AllocHeader* h = (QallocU_AllocHeader*)ptr - 1;
    if (h->magic != QALLOCU_ALLOC_MAGIC) return; // not a real allocation from this allocator

    h->refcount++;
    chunk->active_ref_count++; // Someone is borrowing data in this chunk
}

bool qallocu_return(QallocU* u, void* ptr) {
    if (!u || !ptr) return false;

    struct QallocU_Chunk* chunk = find_chunk(u, ptr);
    if (!chunk) return false; // Pointer doesn't belong to this Qalloc-U
                              // (or belonged to a chunk already fully
                              // returned and destroyed -- see qallocu_loan)

    QallocU_AllocHeader* h = (QallocU_AllocHeader*)ptr - 1;
    if (h->magic != QALLOCU_ALLOC_MAGIC) return false; // not a real allocation

    // Reject an over-return on THIS allocation instead of touching the
    // chunk's shared counter at all. This is the actual fix: previously
    // every qallocu_return() call decremented the chunk-wide
    // active_ref_count regardless of which pointer was passed, so
    // returning ONE allocation enough times could drop a chunk shared by
    // several allocations to 0 and qregion_destroy() the whole thing --
    // including memory still held by allocations that were never
    // returned by their own caller. Confirmed with a direct SIGSEGV
    // under AddressSanitizer before this fix.
    if (h->refcount == 0) return false;
    h->refcount--;

    if (chunk->active_ref_count > 0) {
        chunk->active_ref_count--;
    }

    // SHRINKING: If no one is using data in this chunk anymore, destroy it!
    if (chunk->active_ref_count == 0) {
        // We need to unlink it from the linked list
        if (u->head == chunk) {
            u->head = chunk->next;
        } else {
            // Walk to find the previous chunk
            struct QallocU_Chunk* prev = u->head;
            while (prev && prev->next != chunk) {
                prev = prev->next;
            }
            if (prev) {
                prev->next = chunk->next;
            }
        }

        // Destroy the data region
        qregion_destroy(chunk->region);
        // (We don't free the QallocU_Chunk struct, it lives in the meta_arena and will be cleaned up on exit)
    }

    return true;
}