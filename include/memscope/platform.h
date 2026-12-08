#ifndef MEMSCOPE_PLATFORM_H
#define MEMSCOPE_PLATFORM_H

#include <limits.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#include <stdlib.h>
#include <unistd.h>
#define MEMSCOPE_PRELOAD_ENV "DYLD_INSERT_LIBRARIES"
#define MEMSCOPE_HOOK_FILENAME "libmemscope_hook.dylib"
#elif defined(_WIN32)
#include <windows.h>
#define MEMSCOPE_PRELOAD_ENV "MEMSCOPE_DLL_PATH"
#define MEMSCOPE_HOOK_FILENAME "memscope_hook.dll"
#else
#include <unistd.h>
#define MEMSCOPE_PRELOAD_ENV "LD_PRELOAD"
#define MEMSCOPE_HOOK_FILENAME "libmemscope_hook.so"
#endif

static inline int memscope_get_executable_path(char *buffer, size_t capacity) {
    if (buffer == NULL || capacity == 0) {
        return -1;
    }

#if defined(__APPLE__)
    uint32_t length = (uint32_t)capacity;
    if (_NSGetExecutablePath(buffer, &length) != 0) {
        return -1;
    }
    char resolved[PATH_MAX];
    if (realpath(buffer, resolved) == NULL || strlen(resolved) >= capacity) {
        return -1;
    }
    memcpy(buffer, resolved, strlen(resolved) + 1);
    return 0;
#elif defined(_WIN32)
    DWORD length = GetModuleFileNameA(NULL, buffer, (DWORD)capacity);
    return length > 0 && length < capacity ? 0 : -1;
#else
    ssize_t length = readlink("/proc/self/exe", buffer, capacity - 1);
    if (length < 0 || (size_t)length >= capacity - 1) {
        return -1;
    }
    buffer[length] = '\0';
    return 0;
#endif
}

#endif
