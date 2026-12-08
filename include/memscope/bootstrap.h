#ifndef MEMSCOPE_BOOTSTRAP_H
#define MEMSCOPE_BOOTSTRAP_H

#include <stddef.h>
#include <stdbool.h>

/**
 * Allocate from the fixed bootstrap arena without calling the system allocator.
 *
 * This allocator is intended only for allocations made recursively while
 * resolving the real allocator symbols; returned memory is not individually
 * reclaimable.
 */
void*   memscope_bootstrap_alloc(size_t size);

/** Return whether ptr points to a currently recognizable bootstrap allocation. */
bool    memscope_bootstrap_owns(const void *ptr);

/** Return the requested size of a bootstrap allocation, or zero if not owned. */
size_t  memscope_bootstrap_size(const void *ptr);

/**
 * Grow or shrink a bootstrap allocation by allocating and copying in the arena.
 *
 * The old allocation remains reserved because the arena is monotonic.
 */
void*   memscope_bootstrap_realloc(void *ptr, size_t new_size);

#endif