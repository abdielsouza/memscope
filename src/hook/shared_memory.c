#define _POSIX_C_SOURCE 200809L

#include "memscope/shared_memory.h"
#include "memscope/shared_report.h"
#include "memscope/tracker.h"

#include <fcntl.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static void report_initialization_error(const char *message, size_t length) {
    (void) write(STDERR_FILENO, message, length);
}

/* Mapping owned by this process; NULL means the launcher did not provide a usable report. */
static SharedReport *shared_report = NULL;
static atomic_flag snapshot_lock = ATOMIC_FLAG_INIT;

/* Tell the waiting CLI that a report cannot be completed. */
static void publish_failure(void) {
    if (shared_report != NULL) {
        memscope_report_store_state(shared_report, REPORT_STATE_FAILED);
    }
}

/*
 * Attach to the named region created by the launcher. Validate its size and ABI
 * header before retaining the mapping for finalization.
 */
void memscope_shared_initialize(void) {
    const char *name = getenv("MEMSCOPE_SHM_NAME");

    if (name == NULL || name[0] == '\0') {
        return;
    }

    int fd = shm_open(name, O_RDWR, 0);

    if (fd < 0) {
        report_initialization_error(
            "MemScope hook: unable to open shared report.\n",
            sizeof("MemScope hook: unable to open shared report.\n") - 1
        );
        return;
    }

    struct stat info;

    if (fstat(fd, &info) != 0) {
        close(fd);
        report_initialization_error(
            "MemScope hook: unable to inspect shared report.\n",
            sizeof("MemScope hook: unable to inspect shared report.\n") - 1
        );
        return;
    }

    if (info.st_size != sizeof(SharedReport)) {
        close(fd);
        report_initialization_error(
            "MemScope hook: shared report has an invalid size.\n",
            sizeof("MemScope hook: shared report has an invalid size.\n") - 1
        );
        return;
    }

    void *mapping = mmap(
        NULL,
        sizeof(SharedReport),
        PROT_READ | PROT_WRITE,
        MAP_SHARED,
        fd,
        0
    );

    if (mapping == MAP_FAILED) {
        close(fd);
        report_initialization_error(
            "MemScope hook: unable to map shared report.\n",
            sizeof("MemScope hook: unable to map shared report.\n") - 1
        );
        return;
    }

    close(fd);

    SharedReport *report = mapping;

    if (report->magic != MEMSCOPE_REPORT_MAGIC || report->version != MEMSCOPE_REPORT_VERSION) {
        munmap(mapping, sizeof(SharedReport));
        report_initialization_error(
            "MemScope hook: shared report version is incompatible.\n",
            sizeof("MemScope hook: shared report version is incompatible.\n") - 1
        );
        return;
    }

    shared_report = report;
    memscope_report_store_state(shared_report, REPORT_STATE_READY);
    memscope_shared_publish();
}

void memscope_shared_publish(void) {
    if (shared_report == NULL || shared_report->live_enabled == 0) {
        return;
    }

    while (atomic_flag_test_and_set_explicit(&snapshot_lock, memory_order_acquire)) {
    }

    TrackerStats snapshot = memscope_tracker_get_stats();
    uint64_t sequence = __atomic_load_n(&shared_report->snapshot_sequence, __ATOMIC_RELAXED);
    __atomic_store_n(&shared_report->snapshot_sequence, sequence + 1, __ATOMIC_SEQ_CST);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);

    const uint64_t values[MEMSCOPE_REPORT_STAT_COUNT] = {
        (uint64_t) snapshot.total_allocations,
        (uint64_t) snapshot.total_frees,
        (uint64_t) snapshot.total_reallocations,
        (uint64_t) snapshot.active_allocations,
        (uint64_t) snapshot.current_bytes,
        (uint64_t) snapshot.peak_bytes,
        (uint64_t) snapshot.dropped_allocations,
        (uint64_t) snapshot.unknown_frees
    };

    for (size_t i = 0; i < MEMSCOPE_REPORT_STAT_COUNT; ++i) {
        __atomic_store_n(&shared_report->snapshot_stats[i], values[i], __ATOMIC_RELAXED);
    }

    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_store_n(&shared_report->snapshot_sequence, sequence + 2, __ATOMIC_SEQ_CST);
    atomic_flag_clear_explicit(&snapshot_lock, memory_order_release);
}

/*
 * Snapshot after application teardown, publish COMPLETE with release ordering,
 * then unmap. The CLI's acquire-load makes the preceding stats write visible.
 */
void memscope_shared_finalize(void) {
    if (shared_report == NULL) {
        return;
    }

    memscope_shared_publish();
    TrackerStats snapshot = memscope_tracker_get_stats();

    shared_report->stats = snapshot;

    memscope_report_store_state(shared_report, REPORT_STATE_COMPLETE);
    munmap(shared_report, sizeof(SharedReport));

    shared_report = NULL;
}

void memscope_shared_fail(void) {
    if (shared_report == NULL) {
        return;
    }

    publish_failure();
    munmap(shared_report, sizeof(SharedReport));
    shared_report = NULL;
}