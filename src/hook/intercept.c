#define _GNU_SOURCE

#include "memscope/bootstrap.h"
#include "memscope/tracker.h"
#include "memscope/shared_memory.h"

#include <dlfcn.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef void *(*MallocFn)(size_t);
typedef void *(*CallocFn)(size_t, size_t);
typedef void *(*ReallocFn)(void*, size_t);
typedef void (*FreeFn)(void*);

#if defined(__APPLE__)
#define MEMSCOPE_MALLOC memscope_malloc
#define MEMSCOPE_CALLOC memscope_calloc
#define MEMSCOPE_REALLOC memscope_realloc
#define MEMSCOPE_FREE memscope_free
#else
#define MEMSCOPE_MALLOC malloc
#define MEMSCOPE_CALLOC calloc
#define MEMSCOPE_REALLOC realloc
#define MEMSCOPE_FREE free
#endif

/* Resolved lazily so the interposer can bootstrap its own initialization. */
static MallocFn real_malloc = NULL;
static CallocFn real_calloc = NULL;
static ReallocFn real_realloc = NULL;
static FreeFn real_free = NULL;

/*
 * 0 = uninitialized, 1 = one thread is resolving symbols,
 * 2 = all real allocator symbols are ready, 3 = resolution failed.
 */
static atomic_int init_state = 0;

/* Per-thread recursion guard; a process-wide guard would block other threads. */
static _Thread_local bool resolving = false;

/*
 * Only the thread that changes state 0 -> 1 performs dlsym. Other callers do
 * not wait here: symbol resolution may itself trigger allocator calls.
 */
static void resolve_symbols(void) {
    int expected = 0;

    if (atomic_compare_exchange_strong(&init_state, &expected, 1)) {
        resolving = true;

        real_malloc = (MallocFn) dlsym(RTLD_NEXT, "malloc");
        real_calloc = (CallocFn) dlsym(RTLD_NEXT, "calloc");
        real_realloc = (ReallocFn) dlsym(RTLD_NEXT, "realloc");
        real_free = (FreeFn) dlsym(RTLD_NEXT, "free");

        resolving = false;

        bool success = real_malloc && real_calloc && real_realloc && real_free;

        atomic_store_explicit(&init_state, success ? 2 : 3, memory_order_release);

        return;
    }

    /**
     * Another thread is resolving symbols.
     * We must not wait here: it could be waiting
     * for an allocation performed by this thread.
     */
}

/* Acquire pairs with the resolver's release-store before function pointers are used. */
static bool symbols_ready(void) {
    return atomic_load_explicit(&init_state, memory_order_acquire) == 2;
}

/* Start resolution on demand unless this thread is already inside dlsym. */
static void ensure_symbols(void) {
    if (!symbols_ready() && !resolving) {
        resolve_symbols();
    }
}

/*
 * Interpose malloc and count only successful allocations made by the real
 * allocator. Recursive startup allocations use the fixed bootstrap arena.
 */
void* MEMSCOPE_MALLOC(size_t size) {
    if (resolving) {
        return memscope_bootstrap_alloc(size);
    }

    ensure_symbols();

    if (!symbols_ready()) {
        return memscope_bootstrap_alloc(size);
    }

    void *ptr = real_malloc(size);

    if (ptr != NULL) {
        memscope_tracker_record_alloc(ptr, size);
        memscope_shared_publish();
    }

    return ptr;
}

/*
 * Interpose calloc and reject multiplication overflow. During recursive
 * startup, explicitly zero the memory returned by the bootstrap allocator.
 */
void* MEMSCOPE_CALLOC(size_t count, size_t size) {
    if (count != 0 && size > SIZE_MAX / count) {
        return NULL;
    }

    size_t total = count * size;

    if (resolving) {
        void *ptr = memscope_bootstrap_alloc(total);

        if (ptr != NULL) {
            memset(ptr, 0, total);
        }

        return ptr;
    }

    ensure_symbols();

    if (!symbols_ready()) {
        void *ptr = memscope_bootstrap_alloc(total);

        if (ptr != NULL) {
            memset(ptr, 0, total);
        }

        return ptr;
    }

    void *ptr = real_calloc(count, size);

    if (ptr != NULL) {
        memscope_tracker_record_alloc(ptr, total);
        memscope_shared_publish();
    }

    return ptr;
}

/*
 * Keep bootstrap pointers within the bootstrap allocator; normal realloc
 * updates tracker state only after the system allocator succeeds.
 */
void* MEMSCOPE_REALLOC(void *ptr, size_t size) {
    if (ptr == NULL) {
        return MEMSCOPE_MALLOC(size);
    }

    if (size == 0) {
        MEMSCOPE_FREE(ptr);
        return NULL;
    }

    if (memscope_bootstrap_owns(ptr)) {
        return memscope_bootstrap_realloc(ptr, size);
    }

    if (resolving) {
        return NULL;
    }

    ensure_symbols();

    if (!symbols_ready()) {
        return NULL;
    }

    uintptr_t old_address = (uintptr_t) ptr;

    void *new_ptr = real_realloc(ptr, size);

    if (new_ptr != NULL) {
        memscope_tracker_record_realloc((void*) old_address, new_ptr, size);
        memscope_shared_publish();
    }

    return new_ptr;
}

/* Bootstrap storage is arena-owned; normal pointers are recorded before release. */
void MEMSCOPE_FREE(void *ptr) {
    if (ptr == NULL) {
        return;
    }

    if (memscope_bootstrap_owns(ptr)) {
        return;
    }

    if (resolving) {
        return;
    }

    ensure_symbols();

    if (!symbols_ready()) {
        return;
    }

    memscope_tracker_record_free(ptr);
    memscope_shared_publish();
    real_free(ptr);
}

#if defined(__APPLE__)
#define MEMSCOPE_DYLD_INTERPOSE(replacement, replacee) \
    __attribute__((used)) static struct { \
        const void *replacement; \
        const void *replacee; \
    } memscope_interpose_##replacee \
        __attribute__((section("__DATA,__interpose"))) = { \
            (const void *)(uintptr_t)&replacement, \
            (const void *)(uintptr_t)&replacee \
        }

MEMSCOPE_DYLD_INTERPOSE(MEMSCOPE_MALLOC, malloc);
MEMSCOPE_DYLD_INTERPOSE(MEMSCOPE_CALLOC, calloc);
MEMSCOPE_DYLD_INTERPOSE(MEMSCOPE_REALLOC, realloc);
MEMSCOPE_DYLD_INTERPOSE(MEMSCOPE_FREE, free);
#endif

/* Attach to the CLI-created shared report before application allocations begin. */
__attribute__((constructor))
static void memscope_initialize(void) {
    resolving = true;
    memscope_shared_initialize();
    resolving = false;

    ensure_symbols();

    if (!symbols_ready()) {
        memscope_shared_fail();
    }
}

/* Publish the final tracker snapshot while the hook is being unloaded. */
__attribute__((destructor))
static void memscope_finalize(void) {
    memscope_shared_finalize();
}