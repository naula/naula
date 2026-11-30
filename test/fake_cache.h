#ifndef NAULA_FAKE_CACHE_H
#define NAULA_FAKE_CACHE_H

#include <stddef.h>
#include <stdio.h>

/** The cache folder `<scratch>/resolve-cache-<name>` with every record in it removed. */
void fake_cache_folder(const char *name, char *out, size_t size);

/** Removes every record in a cache folder, whichever anchor wrote it. */
void fake_forget_cache(const char *directory);

/** The record a consumer whose `at` is the one place `at` writes for `hex`. */
void fake_record_path(const char *directory, const char *hex, const char *at, char *out, size_t size);

FILE *fake_open_file(const char *path, const char *mode);

void fake_remove_file(const char *path);

/** The whole file at `path`, released with naula_memory_release; NULL when it cannot be read. */
char *fake_read_text_file(const char *path);

void fake_write_text_file(const char *path, const char *text);

#endif
