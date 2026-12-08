#define _POSIX_C_SOURCE 200809L

#include "memscope/shared_report.h"
#include "memscope/platform.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <spawn.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

static int has_prefix(const char *entry, const char *prefix) {
    return strncmp(entry, prefix, strlen(prefix)) == 0;
}

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: live_snapshot_test <hook.so> <target>\n");
        return 2;
    }

    char shm_name[64];
    int name_length = snprintf(shm_name, sizeof(shm_name), "/memscope_live_%ld", (long)getpid());

    if (name_length < 0 || (size_t)name_length >= sizeof(shm_name)) {
        fprintf(stderr, "unable to create shared-memory name\n");
        return 1;
    }

    int shm_fd = shm_open(shm_name, O_CREAT | O_EXCL | O_RDWR, 0600);

    if (shm_fd < 0) {
        perror("shm_open");
        return 1;
    }

    int result = 1;
    SharedReport *report = NULL;
    pid_t child_pid = -1;

    if (ftruncate(shm_fd, sizeof(SharedReport)) != 0) {
        perror("ftruncate");
        goto cleanup;
    }

    report = mmap(NULL, sizeof(*report), PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);

    if (report == MAP_FAILED) {
        report = NULL;
        perror("mmap");
        goto cleanup;
    }

    memset(report, 0, sizeof(*report));
    report->magic = MEMSCOPE_REPORT_MAGIC;
    report->version = MEMSCOPE_REPORT_VERSION;
    report->live_enabled = 1;
    memscope_report_store_state(report, REPORT_STATE_INITIALIZING);

    const char *existing_preload = getenv(MEMSCOPE_PRELOAD_ENV);
    char preload_prefix[64];
    int prefix_length = snprintf(
        preload_prefix,
        sizeof(preload_prefix),
        "%s=",
        MEMSCOPE_PRELOAD_ENV
    );
    if (prefix_length < 0 || (size_t)prefix_length >= sizeof(preload_prefix)) {
        fprintf(stderr, "unable to format preload environment name\n");
        goto cleanup;
    }

    size_t preload_capacity = strlen(argv[1]) +
        (existing_preload != NULL ? strlen(existing_preload) : 0) + 2;
    char *preload_entry = malloc(preload_capacity + (size_t)prefix_length + 1);
    char *shm_entry = malloc(strlen(shm_name) + sizeof("MEMSCOPE_SHM_NAME="));

    if (preload_entry == NULL || shm_entry == NULL) {
        fprintf(stderr, "unable to allocate child environment\n");
        free(preload_entry);
        free(shm_entry);
        goto cleanup;
    }

    int preload_length = snprintf(
        preload_entry,
        preload_capacity + (size_t)prefix_length + 1,
        "%s%s%s%s",
        preload_prefix,
        argv[1],
#if defined(__APPLE__)
        existing_preload != NULL && existing_preload[0] != '\0' ? ":" : "",
#else
        existing_preload != NULL && existing_preload[0] != '\0' ? " " : "",
#endif
        existing_preload != NULL ? existing_preload : ""
    );
    int shm_length = snprintf(
        shm_entry,
        strlen(shm_name) + sizeof("MEMSCOPE_SHM_NAME="),
        "MEMSCOPE_SHM_NAME=%s",
        shm_name
    );

    if (preload_length < 0 || shm_length < 0) {
        fprintf(stderr, "unable to format child environment\n");
        free(preload_entry);
        free(shm_entry);
        goto cleanup;
    }

    size_t environment_count = 0;

    while (environ[environment_count] != NULL) {
        ++environment_count;
    }

    char **child_environment = calloc(environment_count + 3, sizeof(*child_environment));

    if (child_environment == NULL) {
        fprintf(stderr, "unable to allocate child environment\n");
        free(preload_entry);
        free(shm_entry);
        goto cleanup;
    }

    size_t output_index = 0;

    for (size_t i = 0; i < environment_count; ++i) {
        if (!has_prefix(environ[i], preload_prefix) &&
            !has_prefix(environ[i], "MEMSCOPE_SHM_NAME=")) {
            child_environment[output_index++] = environ[i];
        }
    }

    child_environment[output_index++] = shm_entry;
    child_environment[output_index++] = preload_entry;
    child_environment[output_index] = NULL;

    char *child_arguments[] = {argv[2], "live", NULL};
    int spawn_error = posix_spawnp(
        &child_pid,
        child_arguments[0],
        NULL,
        NULL,
        child_arguments,
        child_environment
    );

    free(child_environment);

    if (spawn_error != 0) {
        errno = spawn_error;
        perror("posix_spawnp");
        free(preload_entry);
        free(shm_entry);
        goto cleanup;
    }

    free(preload_entry);
    free(shm_entry);

    int saw_live_update = 0;
    int child_status = 0;
    int child_finished = 0;
    const struct timespec poll_delay = {0, 1000000};

    for (unsigned attempt = 0; attempt < 5000; ++attempt) {
        TrackerStats snapshot;
        uint32_t state = memscope_report_load_state(report);

        if (state == REPORT_STATE_READY &&
            memscope_report_read_snapshot(report, &snapshot) &&
            snapshot.total_allocations > 0) {
            saw_live_update = 1;
        }

        pid_t wait_result = waitpid(child_pid, &child_status, WNOHANG);

        if (wait_result == child_pid) {
            child_finished = 1;
            break;
        }

        if (wait_result < 0 && errno != EINTR) {
            perror("waitpid");
            goto cleanup;
        }

        nanosleep(&poll_delay, NULL);
    }

    if (!child_finished) {
        fprintf(stderr, "target timed out during live snapshot test\n");
        goto cleanup;
    }

    if (!WIFEXITED(child_status) || WEXITSTATUS(child_status) != 0) {
        fprintf(stderr, "target did not exit successfully\n");
        goto cleanup;
    }

    if (memscope_report_load_state(report) != REPORT_STATE_COMPLETE) {
        fprintf(stderr, "hook did not publish final statistics\n");
        goto cleanup;
    }

    if (!saw_live_update || report->snapshot_sequence == 0 ||
        report->stats.total_allocations == 0) {
        fprintf(stderr, "no live allocation snapshot was observed\n");
        goto cleanup;
    }

    printf("live snapshot integration test passed\n");
    result = 0;

cleanup:
    if (child_pid > 0 && waitpid(child_pid, NULL, WNOHANG) == 0) {
        kill(child_pid, SIGKILL);
        while (waitpid(child_pid, NULL, 0) < 0 && errno == EINTR) {
        }
    }

    if (report != NULL) {
        munmap(report, sizeof(*report));
    }

    close(shm_fd);
    shm_unlink(shm_name);
    return result;
}
