#include "memscope/bootstrap.h"

#include <stdint.h>
#include <stdalign.h>
#include <stdatomic.h>

#define BOOTSTRAP_CAPACITY (1024 * 1024)
#define BOOTSTRAP_MAGIC UINT64_C(0x4d454d53434f5045)

/* Header is max_align_t-sized/aligned so header + 1 remains properly aligned. */
typedef union {
    struct {
        size_t      size;
        uint64_t    magic;
    } data;

    max_align_t alignment;
} BootstrapHeader;

/* Monotonic emergency arena used before the real allocator is available. */
static union {
    max_align_t     alignment;
    unsigned char   bytes[BOOTSTRAP_CAPACITY];
} arena;

static atomic_size_t arena_offset = 0;

/* Round arena offsets to the alignment required by any C object type. */
static size_t align_up(size_t value) {
    const size_t alignment = alignof(max_align_t);

    return (value + alignment - 1) & ~(alignment - 1);
}

/*
 * Reserve a disjoint range with an atomic compare/exchange loop; allocations
 * are never returned to the arena, including after bootstrap reallocations.
 */
void* memscope_bootstrap_alloc(size_t size) {
    if (size == 0) {
        size = 1;
    }

    if (size > BOOTSTRAP_CAPACITY - sizeof(BootstrapHeader)) {
        return NULL;
    }

    size_t required = align_up(sizeof(BootstrapHeader) + size);
    size_t offset = atomic_load_explicit(&arena_offset, memory_order_relaxed);

    for (;;) {
        if (offset > BOOTSTRAP_CAPACITY || required > BOOTSTRAP_CAPACITY - offset) {
            return NULL;
        }

        if (atomic_compare_exchange_weak_explicit(
            &arena_offset,
            &offset,
            offset + required,
            memory_order_relaxed,
            memory_order_relaxed
        )) {
            break;
        }
    }

    BootstrapHeader *header = (BootstrapHeader*)(arena.bytes + offset);
    header->data.size = size;
    header->data.magic = BOOTSTRAP_MAGIC;

    return header + 1;
}

/* Validate the address range before reading the private header immediately before ptr. */
bool memscope_bootstrap_owns(const void *ptr) {
    if (ptr == NULL) {
        return false;
    }

    uintptr_t address = (uintptr_t) ptr;
    uintptr_t start = (uintptr_t) arena.bytes;
    uintptr_t end = start + BOOTSTRAP_CAPACITY;

    if (address < start + sizeof(BootstrapHeader) || address >= end) {
        return false;
    }

    const BootstrapHeader *header = (const BootstrapHeader*)ptr - 1;

    return header->data.magic == BOOTSTRAP_MAGIC;
}

/* Read a size only after ownership validation, avoiding arbitrary header reads. */
size_t memscope_bootstrap_size(const void *ptr) {
    if (!memscope_bootstrap_owns(ptr)) {
        return 0;
    }

    const BootstrapHeader *header = (const BootstrapHeader*)ptr - 1;

    return header->data.size;
}

/*
 * The arena cannot reclaim the old range, so realloc allocates a new range
 * and copies only the portion that fits in both allocations.
 */
void* memscope_bootstrap_realloc(void *ptr, size_t new_size) {
    if (ptr == NULL) {
        return memscope_bootstrap_alloc(new_size);
    }

    if (new_size == 0) {
        return NULL;
    }

    size_t old_size = memscope_bootstrap_size(ptr);

    if (old_size == 0) {
        return NULL;
    }

    void *new_ptr = memscope_bootstrap_alloc(new_size);

    if (new_ptr == NULL) {
        return NULL;
    }

    size_t copy_size = old_size < new_size ? old_size : new_size;

    unsigned char *source = ptr;
    unsigned char *destination = new_ptr;

    for (size_t i = 0; i < copy_size; ++i) {
        destination[i] = source[i];
    }

    return new_ptr;
}