#ifndef MEMSCOPE_SHARED_REPORT_H
#define MEMSCOPE_SHARED_REPORT_H

#include <stdint.h>

#include "memscope/tracker.h"

/** Identifies a shared-memory region as a MemScope report. */
#define MEMSCOPE_REPORT_MAGIC 0x4D534350
/** Increment when the shared-memory report layout changes incompatibly. */
#define MEMSCOPE_REPORT_VERSION 3

#define MEMSCOPE_REPORT_STAT_COUNT 8

/**
 * Data exchanged between the launcher and the preloaded hook.
 *
 * The launcher initializes the header before launching the target. The hook
 * publishes atomic snapshots while it runs and a final, stable report at exit.
 */
typedef struct {
    uint32_t magic;
    uint32_t version;

    uint32_t state;
    uint32_t live_enabled;

    uint64_t snapshot_sequence;
    uint64_t snapshot_stats[MEMSCOPE_REPORT_STAT_COUNT];
    TrackerStats stats;
} SharedReport;

/** Lifecycle states published through SharedReport.state. */
enum {
    /** Region created by a launcher; the target hook has not attached yet. */
    REPORT_STATE_INITIALIZING = 0,
    /** Hook validated and attached to the shared report. */
    REPORT_STATE_READY = 1,
    /** Final statistics are available in SharedReport.stats. */
    REPORT_STATE_COMPLETE = 2,
    /** The hook or CLI could not complete report publication. */
    REPORT_STATE_FAILED = 3
};

static inline uint32_t memscope_report_load_state(const SharedReport *report) {
    return __atomic_load_n(&report->state, __ATOMIC_ACQUIRE);
}

static inline void memscope_report_store_state(SharedReport *report, uint32_t state) {
    __atomic_store_n(&report->state, state, __ATOMIC_RELEASE);
}

/** Read one consistent live snapshot; returns false while a writer is active. */
static inline int memscope_report_read_snapshot(
    const SharedReport *report,
    TrackerStats *stats
) {
    uint64_t values[MEMSCOPE_REPORT_STAT_COUNT];

    for (unsigned attempt = 0; attempt < 100; ++attempt) {
        uint64_t before = __atomic_load_n(&report->snapshot_sequence, __ATOMIC_SEQ_CST);

        if ((before & 1u) != 0) {
            continue;
        }

        __atomic_thread_fence(__ATOMIC_ACQUIRE);

        for (size_t i = 0; i < MEMSCOPE_REPORT_STAT_COUNT; ++i) {
            values[i] = __atomic_load_n(&report->snapshot_stats[i], __ATOMIC_RELAXED);
        }

        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint64_t after = __atomic_load_n(&report->snapshot_sequence, __ATOMIC_SEQ_CST);

        if (before == after) {
            stats->total_allocations = (size_t) values[0];
            stats->total_frees = (size_t) values[1];
            stats->total_reallocations = (size_t) values[2];
            stats->active_allocations = (size_t) values[3];
            stats->current_bytes = (size_t) values[4];
            stats->peak_bytes = (size_t) values[5];
            stats->dropped_allocations = (size_t) values[6];
            stats->unknown_frees = (size_t) values[7];
            return 1;
        }
    }

    return 0;
}

#endif