#if !defined(_WIN32) && !defined(__APPLE__)
#define _POSIX_C_SOURCE 200809L
#endif

#include "program_folder.h"

#include <stdint.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#else
#include <unistd.h>
#endif

#include "disk.h"
#include "naula/memory.h"
#include "wide_path.h"

#define FIRST_CAPACITY 1024u
#define LARGEST_CAPACITY (1024u * 1024u)

#if defined(_WIN32)
static naula_status started_path(char **path) {
    for (DWORD capacity = FIRST_CAPACITY; capacity <= LARGEST_CAPACITY; capacity *= 2) {
        wchar_t *wide = naula_memory_allocate(capacity * sizeof *wide);
        if (wide == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        DWORD length = GetModuleFileNameW(NULL, wide, capacity);
        naula_status status = length > 0 && length < capacity ? narrow_text(wide, path) : NAULA_REFUSED;
        naula_memory_release(wide);
        if (length < capacity) {
            return status;
        }
    }
    return NAULA_REFUSED;
}
#elif defined(__APPLE__)
static naula_status started_path(char **path) {
    uint32_t capacity = 0;
    _NSGetExecutablePath(NULL, &capacity);
    *path = naula_memory_allocate((size_t)capacity + 1);
    if (*path == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    if (_NSGetExecutablePath(*path, &capacity) != 0) {
        naula_memory_release(*path);
        *path = NULL;
        return NAULA_REFUSED;
    }
    return NAULA_OK;
}
#else
static naula_status started_path(char **path) {
    for (size_t capacity = FIRST_CAPACITY; capacity <= LARGEST_CAPACITY; capacity *= 2) {
        char *text = naula_memory_allocate(capacity);
        if (text == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        ssize_t length = readlink("/proc/self/exe", text, capacity);
        if (length > 0 && (size_t)length < capacity) {
            text[length] = '\0';
            *path = text;
            return NAULA_OK;
        }
        naula_memory_release(text);
        if (length <= 0) {
            break;
        }
    }
    return NAULA_REFUSED;
}
#endif

/** @implNote A program replaced while it runs is gone from its path, yet its folder is still the one that was asked for. */
static naula_status real_path(char *path, char **real) {
    unsigned long error = 0;
    naula_status status = disk_real_path(path, real, &error);
    if (status == NAULA_OK || status == NAULA_OUT_OF_MEMORY) {
        naula_memory_release(path);
        return status;
    }
    *real = path;
    return NAULA_OK;
}

static void cut_last_part(char *path) {
    char *last = path;
    for (char *cursor = path; *cursor != '\0'; cursor++) {
#if defined(_WIN32)
        if (*cursor == '\\') {
            *cursor = '/';
        }
#endif
        if (*cursor == '/') {
            last = cursor;
        }
    }
    *last = '\0';
}

naula_status cli_program_folder(char **folder, naula_refusal *refusal) {
    *folder = NULL;
    char *started = NULL;
    naula_status status = started_path(&started);
    if (status == NAULA_OK) {
        status = real_path(started, folder);
    }
    if (status == NAULA_OK) {
        cut_last_part(*folder);
    } else if (status != NAULA_OUT_OF_MEMORY) {
        naula_refuse(refusal, "program-folder-unknown", "run naula on Windows, macOS or a Linux with /proc mounted",
                     "the system does not say which folder this program lies in");
        status = NAULA_REFUSED;
    }
    return status;
}
