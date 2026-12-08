#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

__attribute__((constructor))
static void mark_preload_loaded(void) {
    char pid[32];
    int length = snprintf(pid, sizeof(pid), "%ld", (long) getpid());

    if (length > 0 && (size_t) length < sizeof(pid)) {
        setenv("MEMSCOPE_TEST_PRELOAD_PID", pid, 1);
    }
}
