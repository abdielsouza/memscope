#include "memscope/tracker.h"

#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#define TRACKER_CAPACITY 16384

/* Empty slots terminate lookup; deleted slots preserve probe chains. */
typedef enum {
    SLOT_EMPTY,
    SLOT_OCCUPIED,
    SLOT_DELETED
} SlotState;

/* One open-addressed hash-table slot; no heap allocation is needed to track. */
typedef struct {
    void*       address;
    size_t      size;
    SlotState   state;
} AllocationEntry;

static AllocationEntry  entries[TRACKER_CAPACITY];
static TrackerStats     stats;
static atomic_flag      tracker_lock = ATOMIC_FLAG_INIT;

// ----------------------------------
// Synchronization
// ----------------------------------

/* Keep table and counters consistent across allocator calls from many threads. */
static void lock_tracker(void) {
    while (atomic_flag_test_and_set_explicit(&tracker_lock, memory_order_acquire)) {
        // Spin
    }
}

static void unlock_tracker(void) {
    atomic_flag_clear_explicit(&tracker_lock, memory_order_release);
}

// ----------------------------------
// Hashing
// ----------------------------------

/* Mix aligned pointer bits before masking into the power-of-two table. */
static size_t hash_pointer(const void *ptr) {
    uintptr_t value = (uintptr_t) ptr;

    value ^= value >> 4;
    value *= (uintptr_t) 0x9e3779b1u;
    value ^= value >> 16;

    return (size_t) (value & (TRACKER_CAPACITY - 1));
}

// ----------------------------------
// Table operations
// ----------------------------------

/*
 * Find ptr or the first reusable slot. Remembering a deleted slot is
 * necessary because stopping at a tombstone could hide a later matching key.
 */
static size_t find_entry(const void *ptr, bool *found) {
    size_t index = hash_pointer(ptr);
    size_t first_deleted = TRACKER_CAPACITY;

    for (size_t i = 0; i < TRACKER_CAPACITY; ++i) {
        AllocationEntry *entry = &entries[index];

        if (entry->state == SLOT_EMPTY) {
            *found = false;

            return first_deleted != TRACKER_CAPACITY ? first_deleted : index;
        }

        if (entry->state == SLOT_DELETED) {
            if (first_deleted == TRACKER_CAPACITY) {
                first_deleted = index;
            }
        }
        else if (entry->address == ptr) {
            *found = true;
            return index;
        }

        index  = (index + 1) & (TRACKER_CAPACITY - 1);
    }

    *found = false;
    return first_deleted;
}

/* Remove a match but leave a tombstone so colliding entries remain reachable. */
static bool remove_entry(void *ptr, size_t *removed_size) {
    size_t index = hash_pointer(ptr);

    for (size_t i = 0; i < TRACKER_CAPACITY; ++i) {
        AllocationEntry *entry = &entries[index];

        if (entry->state == SLOT_EMPTY) {
            return false;
        }

        if (entry->state == SLOT_OCCUPIED && entry->address == ptr) {
            *removed_size = entry->size;

            entry->address = NULL;
            entry->size = 0;
            entry->state = SLOT_DELETED;

            return true;
        }

        index = (index + 1) & (TRACKER_CAPACITY - 1);
    }

    return false;
}

/*
 * Insert or update a pointer and keep live-byte, active-count, and peak
 * statistics in sync. The return value indicates whether a table slot was
 * available for the pointer.
 */
static bool insert_entry(void *ptr, size_t size) {
    bool found = false;
    size_t index = find_entry(ptr, &found);

    if (index == TRACKER_CAPACITY) {
        return false;
    }

    AllocationEntry *entry = &entries[index];

    if (found) {
        stats.current_bytes -= entry->size;
        entry->size = size;
    }
    else {
        entry->address = ptr;
        entry->size = size;
        entry->state = SLOT_OCCUPIED;

        stats.active_allocations++;
    }

    stats.current_bytes += size;

    if (stats.current_bytes > stats.peak_bytes) {
        stats.peak_bytes = stats.current_bytes;
    }

    return true;
}

// ----------------------------------
// Public API
// ----------------------------------

/* Reset under the same lock used by updates so snapshots cannot see a partial reset. */
void memscope_tracker_reset(void) {
    lock_tracker();

    memset(entries, 0, sizeof(entries));
    memset(&stats, 0, sizeof(stats));

    unlock_tracker();
}

/* NULL denotes allocation failure and therefore contributes no live entry. */
void memscope_tracker_record_alloc(void *ptr, size_t size) {
    if (ptr == NULL) {
        return;
    }

    lock_tracker();

    stats.total_allocations++;

    if (!insert_entry(ptr, size)) {
        stats.dropped_allocations++;
    }

    unlock_tracker();
}

/* Remove known pointers and distinguish frees absent from the tracking table. */
void memscope_tracker_record_free(void *ptr) {
    if (ptr == NULL) {
        return;
    }

    lock_tracker();

    stats.total_frees++;

    size_t removed_size = 0;

    if (remove_entry(ptr, &removed_size)) {
        stats.current_bytes -= removed_size;
        stats.active_allocations--;
    }
    else {
        stats.unknown_frees++;
    }

    unlock_tracker();
}

/* Apply realloc's success/failure cases while holding one lock for the update. */
void memscope_tracker_record_realloc(void *old_ptr, void *new_ptr, size_t size) {
    lock_tracker();

    stats.total_reallocations++;

    if (old_ptr == NULL) {
        if (new_ptr != NULL && !insert_entry(new_ptr, size)) {
            stats.dropped_allocations++;
        }

        unlock_tracker();
        return;
    }

    if (new_ptr == NULL) {
        unlock_tracker();
        return;
    }

    size_t removed_size = 0;

    if (remove_entry(old_ptr, &removed_size)) {
        stats.current_bytes -= removed_size;
        stats.active_allocations--;
    }

    if (!insert_entry(new_ptr, size)) {
        stats.dropped_allocations++;
    }

    unlock_tracker();
}

/* Copy under lock so callers never observe counters midway through an update. */
TrackerStats memscope_tracker_get_stats(void) {
    lock_tracker();

    TrackerStats snapshot = stats;

    unlock_tracker();
    return snapshot;
}