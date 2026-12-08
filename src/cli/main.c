#define _POSIX_C_SOURCE 200809L

#include "memscope/report.h"
#include "memscope/shared_memory.h"
#include "memscope/platform.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#include <sys/mman.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>

#include <unistd.h>

extern char **environ;

// --------------------------
// Hook discovery
// --------------------------

/* Resolve the hook beside the running CLI so invocation does not depend on cwd. */
static int find_hook_path(char *buffer, size_t capacity) {
    char executable[PATH_MAX];

    if (memscope_get_executable_path(executable, sizeof(executable)) != 0) {
        return -1;
    }

    char *separator = strrchr(executable, '/');

    if (separator == NULL) {
        return -1;
    }

    *(separator + 1) = '\0';

    int written = snprintf(buffer, capacity, "%s%s", executable, MEMSCOPE_HOOK_FILENAME);

    if (written < 0 || (size_t) written >= capacity) {
        return -1;
    }

    return access(buffer, R_OK) == 0 ? 0 : -1;
}

// --------------------------
// Shared memory
// --------------------------

/*
 * Create and initialize the report mapping that the child hook will attach to.
 * The caller owns the returned mapping, descriptor, and POSIX shm name.
 */
static SharedReport* create_report(char *name, size_t name_capacity, int *fd_out) {
    int name_length = snprintf(name, name_capacity, "/memscope_%ld", (long) getpid());

    if (name_length < 0 || (size_t) name_length >= name_capacity) {
        errno = ENAMETOOLONG;
        return NULL;
    }

    int fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);

    if (fd < 0) {
        return NULL;
    }

    if (ftruncate(fd, sizeof(SharedReport)) != 0) {
        close(fd);
        shm_unlink(name);

        return NULL;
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
        shm_unlink(name);

        return NULL;
    }

    SharedReport *report = mapping;

    memset(report, 0, sizeof(*report));

    report->magic = MEMSCOPE_REPORT_MAGIC;
    report->version = MEMSCOPE_REPORT_VERSION;

    memscope_report_store_state(report, REPORT_STATE_INITIALIZING);

    *fd_out = fd;

    return report;
}

static void free_child_environment(
    char **environment,
    char *shared_memory_entry,
    char *preload_entry
) {
    free(environment);
    free(shared_memory_entry);
    free(preload_entry);
}

static int build_child_environment(
    const char *hook_path,
    const char *shm_name,
    char ***environment_out,
    char **shared_memory_entry_out,
    char **preload_entry_out
) {
    static const char shared_memory_prefix[] = "MEMSCOPE_SHM_NAME=";
    char preload_prefix[64];
    int prefix_length = snprintf(preload_prefix, sizeof(preload_prefix), "%s=", MEMSCOPE_PRELOAD_ENV);

    if (prefix_length < 0 || (size_t)prefix_length >= sizeof(preload_prefix)) {
        errno = EOVERFLOW;
        return -1;
    }

    const char *existing_preload = getenv(MEMSCOPE_PRELOAD_ENV);
    size_t hook_length = strlen(hook_path);
    size_t existing_length = existing_preload != NULL ? strlen(existing_preload) : 0;
    bool has_existing_preload = existing_length > 0;

    size_t separator_length = has_existing_preload ? 1 : 0;

    if (hook_length > SIZE_MAX - separator_length - 1 ||
        existing_length > SIZE_MAX - hook_length - separator_length - 1) {
        errno = EOVERFLOW;
        return -1;
    }

    size_t preload_length = hook_length + separator_length + existing_length;
    size_t preload_prefix_length = (size_t)prefix_length;
    size_t shared_memory_prefix_length = sizeof(shared_memory_prefix) - 1;
    size_t shm_name_length = strlen(shm_name);

    if (preload_length > SIZE_MAX - preload_prefix_length - 1 ||
        shm_name_length > SIZE_MAX - shared_memory_prefix_length - 1) {
        errno = EOVERFLOW;
        return -1;
    }

    size_t environment_count = 0;

    while (environ[environment_count] != NULL) {
        environment_count++;
    }

    if (environment_count > SIZE_MAX / sizeof(char *) - 3) {
        errno = EOVERFLOW;
        return -1;
    }

    char **environment = malloc((environment_count + 3) * sizeof(*environment));
    char *preload_entry = malloc(preload_prefix_length + preload_length + 1);
    char *shared_memory_entry = malloc(shared_memory_prefix_length + shm_name_length + 1);

    if (environment == NULL || preload_entry == NULL || shared_memory_entry == NULL) {
        int saved_errno = errno;
        free_child_environment(environment, shared_memory_entry, preload_entry);
        errno = saved_errno;
        return -1;
    }

    memcpy(preload_entry, preload_prefix, preload_prefix_length);
    memcpy(preload_entry + preload_prefix_length, hook_path, hook_length);

    if (has_existing_preload) {
        preload_entry[preload_prefix_length + hook_length] =
#if defined(__APPLE__)
            ':';
#else
            ' ';
#endif
        memcpy(
            preload_entry + preload_prefix_length + hook_length + 1,
            existing_preload,
            existing_length
        );
    }

    preload_entry[preload_prefix_length + preload_length] = '\0';
    memcpy(shared_memory_entry, shared_memory_prefix, shared_memory_prefix_length);
    memcpy(
        shared_memory_entry + shared_memory_prefix_length,
        shm_name,
        shm_name_length
    );
    shared_memory_entry[shared_memory_prefix_length + shm_name_length] = '\0';

    size_t output_index = 0;

    for (size_t i = 0; i < environment_count; ++i) {
        if (strncmp(environ[i], shared_memory_prefix, shared_memory_prefix_length) != 0 &&
            strncmp(environ[i], preload_prefix, preload_prefix_length) != 0) {
            environment[output_index++] = environ[i];
        }
    }

    environment[output_index++] = shared_memory_entry;
    environment[output_index++] = preload_entry;
    environment[output_index] = NULL;

    *environment_out = environment;
    *shared_memory_entry_out = shared_memory_entry;
    *preload_entry_out = preload_entry;

    return 0;
}

// --------------------------
// Process runner
// --------------------------

/*
 * Launch one instrumented child, wait for its status, emit the selected report,
 * and release all resources created for the shared-memory handoff.
 */
static int run_application(char **arguments, int json_output) {
    char hook_path[PATH_MAX];

    if (find_hook_path(hook_path, sizeof(hook_path)) != 0) {
        fprintf(stderr, "MemScope: unable to locate %s\n", MEMSCOPE_HOOK_FILENAME);
        return 1;
    }

    char shm_name[64];
    int shm_fd = -1;

    SharedReport *report = create_report(shm_name, sizeof(shm_name), &shm_fd);

    if (report == NULL) {
        perror("MemScope: shared memory creation failed");
        return 1;
    }

    char **child_environment = NULL;
    char *shared_memory_entry = NULL;
    char *preload_entry = NULL;

    if (build_child_environment(
            hook_path,
            shm_name,
            &child_environment,
            &shared_memory_entry,
            &preload_entry
        ) != 0) {
        perror("MemScope: unable to configure child environment");
        munmap(report, sizeof(*report));
        close(shm_fd);
        shm_unlink(shm_name);
        return 1;
    }

    posix_spawn_file_actions_t file_actions;
    int actions_error = posix_spawn_file_actions_init(&file_actions);
    bool actions_initialized = actions_error == 0;

    if (actions_error == 0 && json_output) {
        actions_error = posix_spawn_file_actions_adddup2(
            &file_actions,
            STDERR_FILENO,
            STDOUT_FILENO
        );
    }

    if (actions_error != 0) {
        errno = actions_error;
        perror("MemScope: unable to configure child process");
        if (actions_initialized) {
            posix_spawn_file_actions_destroy(&file_actions);
        }
        free_child_environment(child_environment, shared_memory_entry, preload_entry);
        memscope_report_store_state(report, REPORT_STATE_FAILED);
        munmap(report, sizeof(*report));
        close(shm_fd);
        shm_unlink(shm_name);
        return 1;
    }

    pid_t pid = -1;
    int spawn_error = posix_spawnp(
        &pid,
        arguments[0],
        &file_actions,
        NULL,
        arguments,
        child_environment
    );

    int actions_destroy_error = posix_spawn_file_actions_destroy(&file_actions);
    free_child_environment(child_environment, shared_memory_entry, preload_entry);

    if (actions_destroy_error != 0) {
        errno = actions_destroy_error;
        perror("MemScope: unable to release child process configuration");
    }

    if (spawn_error != 0) {
        errno = spawn_error;
        perror("MemScope: exec failed");
        memscope_report_store_state(report, REPORT_STATE_FAILED);
        munmap(report, sizeof(*report));
        close(shm_fd);
        shm_unlink(shm_name);
        return spawn_error == ENOENT || spawn_error == ENOTDIR ? 127 : 126;
    }

    int status = 0;
    pid_t wait_result;

    do {
        wait_result = waitpid(pid, &status, 0);
    } while (wait_result < 0 && errno == EINTR);

    if (wait_result < 0) {
        perror("MemScope: waitpid failed");
        memscope_report_store_state(report, REPORT_STATE_FAILED);
        munmap(report, sizeof(*report));
        close(shm_fd);
        shm_unlink(shm_name);
        return 1;
    }

    /* Acquire the child's final publication before reading its statistics. */
    uint32_t state = memscope_report_load_state(report);

    int exit_code = 1;

    if (WIFEXITED(status)) {
        exit_code = WEXITSTATUS(status);
    }
    else if (WIFSIGNALED(status)) {
        exit_code = 128 + WTERMSIG(status);
    }

    if (state == REPORT_STATE_COMPLETE) {
        if (json_output) {
            /* Keep stdout machine-readable in JSON mode; diagnostics stay on stderr. */
            if (report_write_json(report, exit_code, stdout) != 0 || fputc('\n', stdout) == EOF) {
                fprintf(stderr, "MemScope: unable to write report.\n");
                exit_code = 1;
            }
        }
        else {
            report_print(report, exit_code);
        }
    }
    else {
        if (state == REPORT_STATE_FAILED) {
            fprintf(stderr, "MemScope: instrumentation failed to initialize.\n");
        }
        else if (state == REPORT_STATE_INITIALIZING) {
            fprintf(stderr, "MemScope: instrumentation did not attach to the shared report.\n");
        }
        else {
            fprintf(stderr, "MemScope: unable to retrieve process statistics.\n");
        }

        memscope_report_store_state(report, REPORT_STATE_FAILED);

        if (exit_code == 0) {
            exit_code = 1;
        }
    }

    munmap(report, sizeof(*report));
    close(shm_fd);
    shm_unlink(shm_name);

    return exit_code;
}

// --------------------------
// CLI
// --------------------------

/* Parse the run command and the optional JSON output switch. */
int main(int argc, char **argv) {
    if (argc < 3 || strcmp(argv[1], "run") != 0) {
        fprintf(stderr, "Usage: memscope run [--json] <program> [arguments...]\n");
        return 1;
    }

    int json_output = strcmp(argv[2], "--json") == 0;
    char **arguments = &argv[2];

    if (json_output) {
        arguments++;

        if (argc < 4) {
            fprintf(stderr, "Usage: memscope run [--json] <program> [arguments...]\n");
            return 1;
        }
    }

    return run_application(arguments, json_output);
}