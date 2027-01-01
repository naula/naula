#include "run_git_windows.h"

#include <string.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "naula/memory.h"

static const wchar_t *const SYSTEMS[] = {L"mingw64", L"clangarm64", L"ucrt64", L"mingw32", NULL};

static int is_slash(wchar_t character) {
    return character == L'\\' || character == L'/';
}

/** Takes the last part off `path` where it is `name`, in any case of letters. */
static int cut_last(wchar_t *path, const wchar_t *name) {
    size_t length = wcslen(path);
    size_t cut = wcslen(name);
    if (length <= cut + 1 || !is_slash(path[length - cut - 1]) || _wcsicmp(path + length - cut, name) != 0) {
        return 0;
    }
    path[length - cut - 1] = L'\0';
    return 1;
}

static int is_there(const wchar_t *path, int is_folder) {
    DWORD attributes = GetFileAttributesW(path);
    return attributes != INVALID_FILE_ATTRIBUTES && ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == is_folder;
}

/** Cuts `path`, a git.exe, down to the folder of the installation it would belong to. */
static int cut_to_installation(wchar_t *path) {
    if (!cut_last(path, L"git.exe")) {
        return 0;
    }
    if (cut_last(path, L"cmd")) {
        return 1;
    }
    if (!cut_last(path, L"bin")) {
        return 0;
    }
    for (const wchar_t *const *system = SYSTEMS; *system != NULL; system++) {
        if (cut_last(path, *system)) {
            return 1;
        }
    }
    return 1;
}

static int write_path(wchar_t path[MAX_PATH], const wchar_t *folder, const wchar_t *system, const wchar_t *rest) {
    return _snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%ls\\%ls%ls", folder, system, rest) >= 0;
}

static wchar_t *make_path_entry(const wchar_t *programs, const wchar_t *tools) {
    DWORD own = GetEnvironmentVariableW(L"PATH", NULL, 0);
    size_t capacity = wcslen(programs) + wcslen(tools) + own + 8;
    wchar_t *entry = naula_memory_allocate(capacity * sizeof *entry);
    if (entry == NULL) {
        return NULL;
    }
    int written = _snwprintf_s(entry, capacity, _TRUNCATE, L"PATH=%ls;%ls;", programs, tools);
    if (own == 0 || GetEnvironmentVariableW(L"PATH", entry + written, own) >= own) {
        entry[written - 1] = L'\0';
    }
    return entry;
}

static int fill(const wchar_t *folder, const wchar_t *system, run_git *git, int *out_of_memory) {
    wchar_t program[MAX_PATH];
    wchar_t programs[MAX_PATH];
    wchar_t tools[MAX_PATH];
    if (!write_path(program, folder, system, L"\\bin\\git.exe") || !write_path(programs, folder, system, L"\\bin") ||
        !write_path(tools, folder, L"usr", L"\\bin") || !is_there(program, 0) || !is_there(tools, 1)) {
        return 0;
    }
    git->program = naula_memory_allocate((wcslen(program) + 1) * sizeof *git->program);
    git->path_entry = make_path_entry(programs, tools);
    if (git->program == NULL || git->path_entry == NULL) {
        *out_of_memory = 1;
        run_git_release(git);
        return 0;
    }
    wcscpy(git->program, program);
    return 1;
}

int run_find_git(const wchar_t *application, run_git *git, int *out_of_memory) {
    wchar_t folder[MAX_PATH];
    memset(git, 0, sizeof *git);
    if (wcslen(application) >= MAX_PATH) {
        return 0;
    }
    wcscpy(folder, application);
    if (!cut_to_installation(folder)) {
        return 0;
    }
    for (const wchar_t *const *system = SYSTEMS; *system != NULL; system++) {
        if (fill(folder, *system, git, out_of_memory)) {
            return 1;
        }
        if (*out_of_memory) {
            return 0;
        }
    }
    return 0;
}

void run_git_release(run_git *git) {
    naula_memory_release(git->program);
    naula_memory_release(git->path_entry);
    memset(git, 0, sizeof *git);
}
