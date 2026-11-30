#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <windows.h>
#else
#include <dirent.h>
#endif

#include "cache_internal.h"
#include "fake_cache.h"
#include "naula/home.h"
#include "naula/memory.h"

#ifndef NAULA_TEST_SCRATCH
#error "NAULA_TEST_SCRATCH names the folder a test may write into"
#endif

#if defined(_WIN32)
/** The long path form, since a record named for a 64 hex id under the build tree passes 260 characters. */
static void long_path(const char *path, wchar_t *out, size_t size) {
    wchar_t plain[4096];
    wchar_t full[4096];
    MultiByteToWideChar(CP_UTF8, 0, path, -1, plain, 4096);
    for (wchar_t *at = plain; *at != L'\0'; at++) {
        *at = *at == L'/' ? L'\\' : *at;
    }
    GetFullPathNameW(plain, 4096, full, NULL);
    swprintf(out, size, L"\\\\?\\%ls", full);
}

FILE *fake_open_file(const char *path, const char *mode) {
    wchar_t wide[4200];
    wchar_t wide_mode[8];
    long_path(path, wide, sizeof wide / sizeof wide[0]);
    MultiByteToWideChar(CP_UTF8, 0, mode, -1, wide_mode, 8);
    return _wfopen(wide, wide_mode);
}

void fake_remove_file(const char *path) {
    wchar_t wide[4200];
    long_path(path, wide, sizeof wide / sizeof wide[0]);
    DeleteFileW(wide);
}

void fake_forget_cache(const char *directory) {
    char folder[1024];
    char path[2048];
    char pattern[1100];
    WIN32_FIND_DATAA found;
    snprintf(folder, sizeof folder, "%s/identities", directory);
    snprintf(pattern, sizeof pattern, "%s/*", folder);
    HANDLE search = FindFirstFileA(pattern, &found);
    if (search == INVALID_HANDLE_VALUE) {
        return;
    }
    do {
        if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            snprintf(path, sizeof path, "%s/%s", folder, found.cFileName);
            fake_remove_file(path);
        }
    } while (FindNextFileA(search, &found));
    FindClose(search);
}
#else
FILE *fake_open_file(const char *path, const char *mode) {
    return fopen(path, mode);
}

void fake_remove_file(const char *path) {
    remove(path);
}

void fake_forget_cache(const char *directory) {
    char folder[1024];
    char path[2048];
    snprintf(folder, sizeof folder, "%s/identities", directory);
    DIR *opened = opendir(folder);
    if (opened == NULL) {
        return;
    }
    for (struct dirent *entry = readdir(opened); entry != NULL; entry = readdir(opened)) {
        if (entry->d_name[0] != '.') {
            snprintf(path, sizeof path, "%s/%s", folder, entry->d_name);
            fake_remove_file(path);
        }
    }
    closedir(opened);
}
#endif

void fake_cache_folder(const char *name, char *out, size_t size) {
    snprintf(out, size, "%s/resolve-cache-%s", NAULA_TEST_SCRATCH, name);
    fake_forget_cache(out);
}

void fake_record_path(const char *directory, const char *hex, const char *at, char *out, size_t size) {
    naula_place place;
    char anchor[NAULA_CACHE_ANCHOR_SIZE];
    memset(&place, 0, sizeof place);
    place.size = sizeof place;
    if (naula_place_parse(at, &place, NULL) != NAULA_OK || naula_cache_anchor(&place, 1, anchor) != NAULA_OK) {
        fprintf(stderr, "the record path of %s cannot be made\n", at);
        abort();
    }
    naula_place_release(&place);
    snprintf(out, size, "%s/identities/%s-%s.json", directory, hex, anchor);
}

char *fake_read_text_file(const char *path) {
    FILE *file = fake_open_file(path, "rb");
    if (file == NULL) {
        return NULL;
    }
    char *text = naula_memory_allocate(65536);
    size_t length = text == NULL ? 0 : fread(text, 1, 65535, file);
    if (text != NULL) {
        text[length] = '\0';
    }
    fclose(file);
    return text;
}

void fake_write_text_file(const char *path, const char *text) {
    FILE *file = fake_open_file(path, "wb");
    if (file == NULL) {
        fprintf(stderr, "%s cannot be written\n", path);
        abort();
    }
    fwrite(text, 1, strlen(text), file);
    fclose(file);
}
