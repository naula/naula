#include "scratch_folder.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli.h"
#include "disk.h"
#include "naula/memory.h"

#define NAME_ATTEMPTS 1000u

/** The process a folder `<process>-<UTC stamp>[-<n>]` belongs to; 0 for a name of another form. */
static unsigned long owner_of(const char *name) {
    char *end = NULL;
    unsigned long process = strtoul(name, &end, 10);
    return end != name && *end == '-' ? process : 0;
}

static void sweep(const char *parent) {
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    if (disk_names(parent, &names, &count, &error) != NAULA_OK) {
        return;
    }
    for (size_t index = 0; index < count; index++) {
        unsigned long owner = owner_of(names[index]);
        if (owner == 0 || !disk_process_is_alive(owner)) {
            disk_removal_refusal reason = DISK_REMOVAL_REFUSED;
            disk_tree_remove(parent, names[index], &reason, &error);
        }
    }
    disk_names_release(names, count);
}

static naula_status make_fresh_folder(const char *parent, char **folder, naula_refusal *refusal) {
    char stamp[17];
    unsigned long error = 0;
    disk_utc_stamp(stamp);
    for (unsigned attempt = 0; attempt < NAME_ATTEMPTS; attempt++) {
        char name[96];
        snprintf(name, sizeof name, attempt == 0 ? "%lu-%s" : "%lu-%s-%u", disk_process_id(), stamp, attempt);
        char *path = cli_join(parent, name);
        if (path == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        naula_status status = disk_folder_make(parent, name, DISK_FOR_NAULA_FILE, &error);
        if (status == NAULA_OK) {
            *folder = path;
            return NAULA_OK;
        }
        int is_taken = cli_exists(path);
        naula_memory_release(path);
        if (status == NAULA_OUT_OF_MEMORY) {
            return status;
        }
        if (!is_taken) {
            break;
        }
    }
    char text[256];
    disk_error_text(error, text, sizeof text);
    naula_refuse(refusal, "folder-not-made", "check the cache folder can be written", "cannot make a folder in %s: %s",
                 parent, text);
    return NAULA_REFUSED;
}

naula_status cli_scratch_open(const char *cache_directory, const char *kind, char **folder, naula_refusal *refusal) {
    *folder = NULL;
    char *parent = cli_join(cache_directory, kind);
    naula_status status = parent == NULL ? NAULA_OUT_OF_MEMORY : cli_make_folders(parent, refusal);
    if (status == NAULA_OK) {
        sweep(parent);
        status = make_fresh_folder(parent, folder, refusal);
    }
    naula_memory_release(parent);
    return status;
}

void cli_scratch_close(char *folder) {
    if (folder == NULL) {
        return;
    }
    char *name = strrchr(folder, '/');
    disk_removal_refusal reason = DISK_REMOVAL_REFUSED;
    unsigned long error = 0;
    *name = '\0';
    disk_tree_remove(folder, name + 1, &reason, &error);
    naula_memory_release(folder);
}
