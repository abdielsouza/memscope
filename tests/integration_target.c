#define _POSIX_C_SOURCE 200809L

#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <sys/types.h>
#include <unistd.h>

#define WORKER_COUNT 4
#define ALLOCATIONS_PER_WORKER 256

static void *allocate_concurrently(void *unused) {
    (void) unused;

    for (size_t i = 0; i < ALLOCATIONS_PER_WORKER; ++i) {
        unsigned char *block = malloc(24);

        if (block == NULL) {
            return (void *) (uintptr_t) 1;
        }

        memset(block, (int) i, 24);

        unsigned char *resized = realloc(block, 48);

        if (resized == NULL) {
            free(block);
            return (void *) (uintptr_t) 1;
        }

        free(resized);
    }

    return NULL;
}

static int exercise_allocators(void) {
    unsigned char *block = malloc(32);

    if (block == NULL) {
        return 1;
    }

    memset(block, 0xA5, 32);

    uint32_t *zeroed = calloc(16, sizeof(*zeroed));

    if (zeroed == NULL) {
        free(block);
        return 2;
    }

    for (size_t i = 0; i < 16; ++i) {
        if (zeroed[i] != 0) {
            free(block);
            free(zeroed);
            return 3;
        }
    }

    unsigned char *resized = realloc(block, 64);

    if (resized == NULL) {
        free(block);
        free(zeroed);
        return 4;
    }

    for (size_t i = 0; i < 32; ++i) {
        if (resized[i] != 0xA5) {
            free(resized);
            free(zeroed);
            return 5;
        }
    }

    free(resized);
    free(zeroed);
    return 0;
}

static int exercise_concurrent_allocators(void) {
    pthread_t workers[WORKER_COUNT];
    size_t created = 0;

    for (; created < WORKER_COUNT; ++created) {
        if (pthread_create(&workers[created], NULL, allocate_concurrently, NULL) != 0) {
            break;
        }
    }

    int result = created == WORKER_COUNT ? 0 : 1;

    for (size_t i = 0; i < created; ++i) {
        void *worker_result = NULL;

        if (pthread_join(workers[i], &worker_result) != 0 || worker_result != NULL) {
            result = 1;
        }
    }

    return result;
}

int main(int argc, char **argv) {
    int result = exercise_allocators();

    if (result != 0) {
        return result;
    }

    result = exercise_concurrent_allocators();

    if (result != 0) {
        return 6;
    }

    if (argc > 1 && strcmp(argv[1], "live") == 0) {
        const struct timespec delay = {0, 5000000};

        for (size_t i = 0; i < 100; ++i) {
            unsigned char *block = malloc(64 + i);

            if (block == NULL) {
                return 7;
            }

            memset(block, (int) i, 64 + i);
            nanosleep(&delay, NULL);
            free(block);
        }
    }

    if (argc > 1 && strcmp(argv[1], "noisy") == 0) {
        puts("target output belongs on stderr in JSON mode");
    }
    else if (argc > 1 && strcmp(argv[1], "preload") == 0) {
        const char *loaded_pid = getenv("MEMSCOPE_TEST_PRELOAD_PID");

        if (loaded_pid == NULL || (pid_t) strtol(loaded_pid, NULL, 10) != getpid()) {
            return 41;
        }
    }
    else if (argc > 1 && strcmp(argv[1], "exit") == 0) {
        return 23;
    }
    else if (argc > 1 && strcmp(argv[1], "signal") == 0) {
        raise(SIGTERM);
        return 42;
    }

    return 0;
}
