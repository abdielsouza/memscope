#include "memscope/tracker.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define TRACKER_CAPACITY 16384
#define THREAD_COUNT 4
#define ALLOCS_PER_THREAD 1500

static uintptr_t fake_addresses[TRACKER_CAPACITY + 1];

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "tracker test failed at line %d: %s\n", __LINE__, #condition); \
        return 1; \
    } \
} while (0)

typedef struct {
    size_t start;
    size_t count;
} WorkerRange;

static void *record_allocations(void *argument) {
    const WorkerRange *range = argument;

    for (size_t i = range->start; i < range->start + range->count; ++i) {
        void *ptr = &fake_addresses[i];
        memscope_tracker_record_alloc(ptr, 8);
        memscope_tracker_record_free(ptr);
    }

    return NULL;
}

static int test_allocation_and_reallocation(void) {
    memscope_tracker_reset();

    void *first = &fake_addresses[0];
    void *resized = &fake_addresses[1];
    void *unknown = &fake_addresses[2];
    void *realloced = &fake_addresses[3];

    memscope_tracker_record_alloc(first, 32);
    TrackerStats stats = memscope_tracker_get_stats();
    CHECK(stats.total_allocations == 1);
    CHECK(stats.active_allocations == 1);
    CHECK(stats.current_bytes == 32);
    CHECK(stats.dropped_allocations == 0);

    memscope_tracker_record_realloc(first, resized, 64);
    stats = memscope_tracker_get_stats();
    CHECK(stats.total_reallocations == 1);
    CHECK(stats.active_allocations == 1);
    CHECK(stats.current_bytes == 64);
    CHECK(stats.peak_bytes == 64);

    memscope_tracker_record_realloc(resized, NULL, 128);
    stats = memscope_tracker_get_stats();
    CHECK(stats.active_allocations == 1);
    CHECK(stats.current_bytes == 64);

    memscope_tracker_record_free(resized);
    memscope_tracker_record_free(unknown);
    memscope_tracker_record_realloc(NULL, realloced, 11);

    stats = memscope_tracker_get_stats();
    CHECK(stats.total_frees == 2);
    CHECK(stats.unknown_frees == 1);
    CHECK(stats.total_allocations == 1);
    CHECK(stats.total_reallocations == 3);
    CHECK(stats.active_allocations == 1);
    CHECK(stats.current_bytes == 11);

    return 0;
}

static int test_capacity_and_dropped_allocations(void) {
    memscope_tracker_reset();

    for (size_t i = 0; i < TRACKER_CAPACITY + 1; ++i) {
        memscope_tracker_record_alloc(&fake_addresses[i], 1);
    }

    TrackerStats stats = memscope_tracker_get_stats();
    CHECK(stats.total_allocations == TRACKER_CAPACITY + 1);
    CHECK(stats.active_allocations == TRACKER_CAPACITY);
    CHECK(stats.current_bytes == TRACKER_CAPACITY);
    CHECK(stats.dropped_allocations == 1);

    memscope_tracker_record_realloc(NULL, &fake_addresses[TRACKER_CAPACITY], 1);
    stats = memscope_tracker_get_stats();
    CHECK(stats.active_allocations == TRACKER_CAPACITY);
    CHECK(stats.dropped_allocations == 2);

    memscope_tracker_record_free(&fake_addresses[0]);
    memscope_tracker_record_realloc(NULL, &fake_addresses[TRACKER_CAPACITY], 1);

    stats = memscope_tracker_get_stats();
    CHECK(stats.active_allocations == TRACKER_CAPACITY);
    CHECK(stats.current_bytes == TRACKER_CAPACITY);
    CHECK(stats.dropped_allocations == 2);
    CHECK(stats.total_reallocations == 2);

    return 0;
}

static int test_concurrent_updates(void) {
    memscope_tracker_reset();

    pthread_t threads[THREAD_COUNT];
    WorkerRange ranges[THREAD_COUNT];

    for (size_t i = 0; i < THREAD_COUNT; ++i) {
        ranges[i].start = i * ALLOCS_PER_THREAD;
        ranges[i].count = ALLOCS_PER_THREAD;

        if (pthread_create(&threads[i], NULL, record_allocations, &ranges[i]) != 0) {
            fprintf(stderr, "unable to create tracker test thread\n");
            return 1;
        }
    }

    for (size_t i = 0; i < THREAD_COUNT; ++i) {
        if (pthread_join(threads[i], NULL) != 0) {
            fprintf(stderr, "unable to join tracker test thread\n");
            return 1;
        }
    }

    TrackerStats stats = memscope_tracker_get_stats();
    size_t expected = THREAD_COUNT * ALLOCS_PER_THREAD;
    CHECK(stats.total_allocations == expected);
    CHECK(stats.total_frees == expected);
    CHECK(stats.active_allocations == 0);
    CHECK(stats.current_bytes == 0);
    CHECK(stats.unknown_frees == 0);
    CHECK(stats.dropped_allocations == 0);

    return 0;
}

int main(void) {
    if (test_allocation_and_reallocation() != 0 ||
        test_capacity_and_dropped_allocations() != 0 ||
        test_concurrent_updates() != 0) {
        return 1;
    }

    puts("tracker tests passed");
    return 0;
}
