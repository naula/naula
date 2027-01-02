#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#include <io.h>
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#include "cli.h"
#include "disk.h"
#include "naula/memory.h"
#include "wide_path.h"

static naula_status system_reason(unsigned long error, char **reason) {
    char text[300];
    disk_error_text(error, text, sizeof text);
    *reason = naula_memory_duplicate_text(text);
    return *reason == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

#if defined(_WIN32)
static char *narrow(const wchar_t *wide) {
    int needed = WideCharToMultiByte(CP_UTF8, 0, wide, -1, NULL, 0, NULL, NULL);
    char *text = needed <= 0 ? NULL : naula_memory_allocate((size_t)needed);
    if (text != NULL && WideCharToMultiByte(CP_UTF8, 0, wide, -1, text, needed, NULL, NULL) != needed) {
        naula_memory_release(text);
        return NULL;
    }
    return text;
}

static wchar_t *widen(const char *text) {
    int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, NULL, 0);
    wchar_t *wide = needed <= 0 ? NULL : naula_memory_allocate((size_t)needed * sizeof *wide);
    if (wide != NULL && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, wide, needed) != needed) {
        naula_memory_release(wide);
        return NULL;
    }
    return wide;
}

char *cli_environment(const char *name) {
    wchar_t *wide_name = widen(name);
    DWORD needed = wide_name == NULL ? 0 : GetEnvironmentVariableW(wide_name, NULL, 0);
    wchar_t *value = needed == 0 ? NULL : naula_memory_allocate(needed * sizeof *value);
    char *text = NULL;
    if (value != NULL && GetEnvironmentVariableW(wide_name, value, needed) == needed - 1) {
        text = narrow(value);
    }
    naula_memory_release(value);
    naula_memory_release(wide_name);
    if (text != NULL && text[0] == '\0') {
        naula_memory_release(text);
        return NULL;
    }
    return text;
}

static char *working_folder(void) {
    DWORD needed = GetCurrentDirectoryW(0, NULL);
    wchar_t *wide = needed == 0 ? NULL : naula_memory_allocate(needed * sizeof *wide);
    char *text = wide != NULL && GetCurrentDirectoryW(needed, wide) == needed - 1 ? narrow(wide) : NULL;
    naula_memory_release(wide);
    return text;
}

static int is_absolute(const char *path) {
    return ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) && path[1] == ':' &&
           (path[2] == '/' || path[2] == '\\');
}

naula_status cli_folder_bytes(const char *folder, uint64_t *bytes) {
    *bytes = 0;
    char *pattern = cli_join(folder, "*");
    wchar_t *wide = pattern == NULL ? NULL : widen(pattern);
    naula_memory_release(pattern);
    if (wide == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    WIN32_FIND_DATAW found;
    HANDLE search = FindFirstFileW(wide, &found);
    naula_memory_release(wide);
    if (search == INVALID_HANDLE_VALUE) {
        return NAULA_OK;
    }
    do {
        if (!(found.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
            *bytes += ((uint64_t)found.nFileSizeHigh << 32) | found.nFileSizeLow;
        }
    } while (FindNextFileW(search, &found));
    FindClose(search);
    return NAULA_OK;
}
static char *narrow(const wchar_t *wide);

naula_status cli_modified_time(const char *path, int64_t *seconds) {
    *seconds = 0;
    wchar_t *wide = NULL;
    naula_status status = wide_path(path, &wide);
    WIN32_FILE_ATTRIBUTE_DATA facts = {0};
    int found = status == NAULA_OK && GetFileAttributesExW(wide, GetFileExInfoStandard, &facts);
    naula_memory_release(wide);
    if (!found) {
        return status == NAULA_OK ? NAULA_NOT_FOUND : status;
    }
    uint64_t ticks = ((uint64_t)facts.ftLastWriteTime.dwHighDateTime << 32) | facts.ftLastWriteTime.dwLowDateTime;
    *seconds = (int64_t)(ticks / 10000000u) - 11644473600;
    return NAULA_OK;
}

/** @implNote The `\\?\` form of wide_path reaches folders past MAX_PATH, which a plain path silently finds empty. */
naula_status cli_subfolders(const char *folder, char ***names, size_t *count, char **reason) {
    *names = NULL;
    *count = 0;
    *reason = NULL;
    char *pattern = cli_join(folder, "*");
    wchar_t *wide = NULL;
    naula_status prepared = pattern == NULL ? NAULA_OUT_OF_MEMORY : wide_path(pattern, &wide);
    naula_memory_release(pattern);
    if (prepared != NAULA_OK) {
        return prepared == NAULA_OUT_OF_MEMORY ? prepared : system_reason(GetLastError(), reason);
    }
    WIN32_FIND_DATAW found;
    HANDLE search = FindFirstFileExW(wide, FindExInfoBasic, &found, FindExSearchNameMatch, NULL, 0);
    naula_memory_release(wide);
    if (search == INVALID_HANDLE_VALUE) {
        return GetLastError() == ERROR_FILE_NOT_FOUND ? NAULA_OK : system_reason(GetLastError(), reason);
    }
    naula_status status = NAULA_OK;
    do {
        int is_folder = (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
                        (found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
        if (!is_folder || wcscmp(found.cFileName, L".") == 0 || wcscmp(found.cFileName, L"..") == 0) {
            continue;
        }
        char **grown = naula_memory_reallocate(*names, (*count + 1) * sizeof *grown);
        char *name = grown == NULL ? NULL : narrow(found.cFileName);
        if (grown != NULL) {
            *names = grown;
        }
        if (name == NULL) {
            status = NAULA_OUT_OF_MEMORY;
            break;
        }
        (*names)[(*count)++] = name;
    } while (FindNextFileW(search, &found));
    FindClose(search);
    disk_names_sort(*names, *count);
    return status;
}
#else
naula_status cli_modified_time(const char *path, int64_t *seconds) {
    struct stat facts;
    int found = stat(path, &facts) == 0;
    *seconds = found ? (int64_t)facts.st_mtime : 0;
    return found ? NAULA_OK : NAULA_NOT_FOUND;
}

naula_status cli_subfolders(const char *folder, char ***names, size_t *count, char **reason) {
    *names = NULL;
    *count = 0;
    *reason = NULL;
    DIR *listing = opendir(folder);
    if (listing == NULL) {
        return system_reason((unsigned long)errno, reason);
    }
    int descriptor = dirfd(listing);
    naula_status status = NAULA_OK;
    for (struct dirent *entry = readdir(listing); entry != NULL && status == NAULA_OK; entry = readdir(listing)) {
        struct stat facts;
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0 ||
            fstatat(descriptor, entry->d_name, &facts, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISDIR(facts.st_mode)) {
            continue;
        }
        char **grown = naula_memory_reallocate(*names, (*count + 1) * sizeof *grown);
        char *name = grown == NULL ? NULL : naula_memory_duplicate_text(entry->d_name);
        if (grown != NULL) {
            *names = grown;
        }
        status = name == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
        if (name != NULL) {
            (*names)[(*count)++] = name;
        }
    }
    closedir(listing);
    disk_names_sort(*names, *count);
    return status;
}

naula_status cli_folder_bytes(const char *folder, uint64_t *bytes) {
    *bytes = 0;
    DIR *listing = opendir(folder);
    if (listing == NULL) {
        return NAULA_OK;
    }
    int descriptor = dirfd(listing);
    for (struct dirent *entry = readdir(listing); entry != NULL; entry = readdir(listing)) {
        struct stat facts;
        if (fstatat(descriptor, entry->d_name, &facts, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(facts.st_mode)) {
            *bytes += (uint64_t)facts.st_size;
        }
    }
    closedir(listing);
    return NAULA_OK;
}

char *cli_environment(const char *name) {
    const char *value = getenv(name);
    return value == NULL || value[0] == '\0' ? NULL : naula_memory_duplicate_text(value);
}

static char *working_folder(void) {
    size_t capacity = 4096;
    char *text = naula_memory_allocate(capacity);
    if (text != NULL && getcwd(text, capacity) == NULL) {
        naula_memory_release(text);
        return NULL;
    }
    return text;
}

static int is_absolute(const char *path) {
    return path[0] == '/';
}
#endif

naula_status cli_folder_names(const char *folder, char ***names, size_t *count) {
    char *reason = NULL;
    naula_status status = cli_subfolders(folder, names, count, &reason);
    naula_memory_release(reason);
    return status;
}

/** Drops empty and `.` segments and resolves `..` against the segments before it, never above the first. */
static void normalise(char *path, size_t keep) {
    for (char *cursor = path; *cursor != '\0'; cursor++) {
        if (*cursor == '\\') {
            *cursor = '/';
        }
    }
    char *write = path + keep;
    const char *read = path + keep;
    while (*read != '\0') {
        while (*read == '/') {
            read++;
        }
        const char *end = strchr(read, '/');
        size_t length = end == NULL ? strlen(read) : (size_t)(end - read);
        if (length == 0 || (length == 1 && read[0] == '.')) {
            read += length;
            continue;
        }
        if (length == 2 && read[0] == '.' && read[1] == '.') {
            while (write > path + keep && *(write - 1) != '/') {
                write--;
            }
            if (write > path + keep) {
                write--;
            }
            read += length;
            continue;
        }
        if (write > path + keep) {
            *write++ = '/';
        }
        memmove(write, read, length);
        write += length;
        read += length;
    }
    *write = '\0';
}

char *cli_absolute_path(const char *path) {
    char *joined = NULL;
    if (is_absolute(path)) {
        joined = naula_memory_duplicate_text(path);
    } else {
        char *folder = working_folder();
        joined = folder == NULL ? NULL : cli_join(folder, path);
        naula_memory_release(folder);
    }
    if (joined == NULL) {
        return NULL;
    }
#if defined(_WIN32)
    joined[0] = (char)(joined[0] >= 'a' && joined[0] <= 'z' ? joined[0] - 'a' + 'A' : joined[0]);
    normalise(joined, 3);
    if (joined[3] == '\0') {
        joined[2] = '/';
    }
#else
    normalise(joined, 1);
#endif
    return joined;
}

int cli_is_watched(void) {
#if defined(_WIN32)
    return _isatty(_fileno(stderr));
#else
    return isatty(fileno(stderr));
#endif
}

int cli_is_at_a_terminal(void) {
#if defined(_WIN32)
    return _isatty(_fileno(stdin)) && _isatty(_fileno(stdout));
#else
    return isatty(fileno(stdin)) && isatty(fileno(stdout));
#endif
}

void cli_write_time(char text[CLI_TIME_SIZE]) {
    time_t now = time(NULL);
    struct tm parts;
#if defined(_WIN32)
    int is_known = gmtime_s(&parts, &now) == 0;
#else
    int is_known = gmtime_r(&now, &parts) != NULL;
#endif
    if (!is_known || strftime(text, CLI_TIME_SIZE, "%Y-%m-%dT%H:%M:%SZ", &parts) == 0) {
        snprintf(text, CLI_TIME_SIZE, "-");
    }
}

int64_t cli_steady_milliseconds(void) {
#if defined(_WIN32)
    return (int64_t)GetTickCount64();
#else
    struct timespec now = {0, 0};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
#endif
}

void cli_forbid_dialogs(void) {
#if defined(_WIN32)
    SetErrorMode(GetErrorMode() | SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#endif
}

void cli_pause_milliseconds(unsigned milliseconds) {
#if defined(_WIN32)
    Sleep(milliseconds);
#else
    struct timespec pause = {(time_t)(milliseconds / 1000u), (long)(milliseconds % 1000u) * 1000000L};
    while (nanosleep(&pause, &pause) != 0 && errno == EINTR) {
    }
#endif
}

int cli_is_folder(const char *path) {
    disk_kind kind = DISK_MISSING;
    unsigned long error = 0;
    return disk_kind_of(path, &kind, &error) == NAULA_OK && kind == DISK_FOLDER;
}

int cli_exists(const char *path) {
    disk_kind kind = DISK_MISSING;
    unsigned long error = 0;
    return disk_kind_of(path, &kind, &error) == NAULA_OK && kind != DISK_MISSING;
}

/** Makes the one folder `path` under its parent, the parent kept with its separator when it is a file system root. */
static naula_status make_one_folder(const char *path, unsigned long *error) {
    const char *slash = strrchr(path, '/');
    const char *backslash = strrchr(path, '\\');
    if (backslash != NULL && (slash == NULL || backslash > slash)) {
        slash = backslash;
    }
    if (slash == NULL) {
        return NAULA_REFUSED;
    }
    size_t parent_length = (size_t)(slash - path);
    int is_root = parent_length == 0 || (parent_length == 2 && path[1] == ':');
    char *parent = cli_format("%.*s", (int)(parent_length + (is_root ? 1 : 0)), path);
    if (parent == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = disk_folder_make(parent, slash + 1, DISK_FOR_NAULA_FILE, error);
    naula_memory_release(parent);
    return status;
}

/** @implNote A folder that is there once making it failed was made by another run meanwhile, and is as good. */
naula_status cli_make_folders(const char *path, naula_refusal *refusal) {
    char *copy = naula_memory_duplicate_text(path);
    if (copy == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = NAULA_OK;
    for (char *cursor = copy + 1; status == NAULA_OK; cursor++) {
        int at_end = *cursor == '\0';
        if (!at_end && *cursor != '/' && *cursor != '\\') {
            continue;
        }
        char saved = *cursor;
        *cursor = '\0';
        unsigned long error = 0;
        disk_kind kind = DISK_MISSING;
        int is_drive = strlen(copy) == 2 && copy[1] == ':';
        if (!is_drive && disk_kind_of(copy, &kind, &error) == NAULA_OK && kind == DISK_MISSING &&
            make_one_folder(copy, &error) != NAULA_OK && !cli_is_folder(copy)) {
            char text[256];
            disk_error_text(error, text, sizeof text);
            naula_refuse(refusal, "folder-not-made", "check the folder can be written", "cannot make %s: %s", copy,
                         text);
            status = NAULA_REFUSED;
        }
        *cursor = saved;
        if (at_end) {
            break;
        }
    }
    naula_memory_release(copy);
    return status;
}

static naula_status refuse_folder(const char *path, unsigned long error, naula_refusal *refusal) {
    char text[256];
    disk_error_text(error, text, sizeof text);
    naula_refuse(refusal, "folder-not-made", "check the folder can be written", "cannot make %s: %s", path, text);
    return NAULA_REFUSED;
}

naula_status cli_make_folders_below(const char *root, const char *below, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (const char *end = below; status == NAULA_OK && *end != '\0';) {
        while (*end != '\0' && *end != '/') {
            end++;
        }
        char *prefix = cli_format("%.*s", (int)(end - below), below);
        char *path = prefix == NULL ? NULL : cli_join(root, prefix);
        if (path == NULL) {
            naula_memory_release(prefix);
            return NAULA_OUT_OF_MEMORY;
        }
        unsigned long error = 0;
        if (!cli_is_folder(path)) {
            status = disk_folder_make(root, prefix, DISK_FOR_PLAN_STEP, &error);
            status = status == NAULA_OUT_OF_MEMORY ? status
                     : status == NAULA_OK || cli_is_folder(path) ? NAULA_OK
                                                                 : refuse_folder(path, error, refusal);
        }
        naula_memory_release(path);
        naula_memory_release(prefix);
        end += *end == '/';
    }
    return status;
}

naula_status cli_read_file(const char *path, uint8_t **bytes, size_t *length, naula_refusal *refusal) {
    uint8_t *read = NULL;
    size_t read_length = 0;
    unsigned long error = 0;
    *bytes = NULL;
    *length = 0;
    naula_status status = disk_file_read(path, &read, &read_length, &error);
    if (status == NAULA_NOT_FOUND || status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (status != NAULA_OK) {
        char text[256];
        disk_error_text(error, text, sizeof text);
        naula_refuse(refusal, "file-unreadable", "check the file can be read", "cannot read %s: %s", path, text);
        return status;
    }
    uint8_t *terminated = naula_memory_reallocate(read, read_length + 1);
    if (terminated == NULL) {
        naula_memory_release(read);
        return NAULA_OUT_OF_MEMORY;
    }
    terminated[read_length] = '\0';
    *bytes = terminated;
    *length = read_length;
    return NAULA_OK;
}

#define LONGEST_PROGRAM 32768

#if defined(_WIN32)
char *cli_own_program(void) {
    wchar_t *wide = naula_memory_allocate(LONGEST_PROGRAM * sizeof *wide);
    DWORD length = wide == NULL ? 0 : GetModuleFileNameW(NULL, wide, LONGEST_PROGRAM);
    char *path = length == 0 || length >= LONGEST_PROGRAM ? NULL : narrow(wide);
    naula_memory_release(wide);
    return path;
}

/** @implNote The system is asked for its folder, since PATH is anybody's to set and the tar of a Git for Windows reads no zip. */
char *cli_system_tar(void) {
    wchar_t wide[MAX_PATH];
    UINT length = GetSystemDirectoryW(wide, MAX_PATH);
    char *folder = length == 0 || length >= MAX_PATH ? NULL : narrow(wide);
    char *tar = folder == NULL ? NULL : cli_join(folder, "tar.exe");
    naula_memory_release(folder);
    return tar;
}
#else
static int read_own_program(char *path) {
#if defined(__APPLE__)
    uint32_t size = LONGEST_PROGRAM;
    return _NSGetExecutablePath(path, &size) == 0;
#else
    ssize_t length = readlink("/proc/self/exe", path, LONGEST_PROGRAM - 1);
    path[length > 0 ? length : 0] = '\0';
    return length > 0 && length < LONGEST_PROGRAM - 1;
#endif
}

char *cli_own_program(void) {
    char *path = naula_memory_allocate(LONGEST_PROGRAM);
    if (path != NULL && !read_own_program(path)) {
        naula_memory_release(path);
        return NULL;
    }
    return path;
}

char *cli_system_tar(void) {
    return naula_memory_duplicate_text("tar");
}
#endif
