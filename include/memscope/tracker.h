#ifndef MEMSCOPE_TRACKER_H
#define MEMSCOPE_TRACKER_H

#include <stddef.h>
#include <stdint.h>

/**
 * Snapshot of allocation activity observed by the tracker.
 *
 * Byte and active-allocation values describe allocations currently present
 * in the tracking table; peak_bytes is the largest current_bytes value seen
 * since the last reset. The counters are cumulative until reset.
 *
 * Tracking is aggregate-only: call sites and stack traces are not recorded.
 * The table has a fixed capacity, and events that cannot be inserted are
 * counted in dropped_allocations.
 */
typedef struct {
    size_t total_allocations;
    size_t total_frees;
    size_t total_reallocations;

    size_t active_allocations;
    size_t current_bytes;
    size_t peak_bytes;

    size_t dropped_allocations;
    size_t unknown_frees;
} TrackerStats;

/** Clear the tracking table and all accumulated statistics. */
void memscope_tracker_reset(void);

/**
 * Record a successful allocation.
 *
 * A NULL pointer is ignored. The tracker stores the pointer and requested
 * size in its fixed-capacity table; it does not allocate memory itself.
 */
void memscope_tracker_record_alloc(
    void *ptr,
    size_t size
);

/**
 * Record a deallocation and remove its pointer from the tracking table.
 *
 * A NULL pointer is ignored. Pointers that are not in the table are counted
 * as unknown frees.
 */
void memscope_tracker_record_free(
    void *ptr
);

/**
 * Record a realloc operation.
 *
 * A NULL old_ptr is treated as an allocation. If new_ptr is NULL for a
 * non-NULL old_ptr, the original allocation remains tracked, matching the
 * standard realloc failure behavior.
 */
void memscope_tracker_record_realloc(
    void *old_ptr,
    void *new_ptr,
    size_t size
);

/** Return a consistent copy of the current statistics. */
TrackerStats memscope_tracker_get_stats(void);

#endif