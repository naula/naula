#ifndef NAULA_FOLDER_SCAN_H
#define NAULA_FOLDER_SCAN_H

#include <stddef.h>
#include <stdint.h>

#include "disk.h"
#include "ignore_rules.h"
#include "naula/status.h"

/** What lies at a path: its kind, whether its owner may run it, and the hash of its bytes, or of where a link points. */
typedef struct folder_file {
    char *path;
    disk_kind kind;
    int is_executable;
    uint8_t digest[DISK_HASH_SIZE];
} folder_file;

/** The files of a folder in the order of their paths, `/` between the names. */
typedef struct folder_scan {
    folder_file *files;
    size_t count;
    size_t capacity;
} folder_scan;

/** The paths git tracks, in the order of folder_tracked_sort, and what it ignores: which files of a checkout count. */
typedef struct folder_tracked {
    const char **paths;
    size_t count;
    int ignores_case;
} folder_tracked;

void folder_tracked_sort(folder_tracked *tracked);

/**
 * Takes every file below `folder` git tracks or does not ignore, read whole: no size, time or index is asked. No link is
 * followed and the `.git` at the top is left out; one further down counts, and only what is in it does not. A listed name
 * that cannot be opened is refused, unless Windows takes it for another and git ignores it, and so is a folder more than
 * 1,000 levels down. Up to `workers` threads read the files, which the order of the scan does not show. With `learns` set
 * the .gitignore files found are added to `rules`; without, `rules` holds what an earlier scan learned and a file changed
 * since then says nothing.
 */
naula_status folder_scan_take(const char *folder, const folder_tracked *tracked, ignore_rules *rules, int learns,
                              size_t workers, folder_scan *scan, naula_refusal *refusal);

/** The file at `path`, NULL where the scan holds none. */
const folder_file *folder_scan_file(const folder_scan *scan, const char *path);

int folder_file_is_same(const folder_file *left, const folder_file *right);

void folder_scan_release(folder_scan *scan);

#endif
