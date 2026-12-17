#include "scratch_folder.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli.h"
#include "disk.h"
#include "naula/memory.h"

#define NAME_SIZE 96
#define NAME_ATTEMPTS 1000u

/** `<process>-<UTC stamp>`, with `-<attempt>` behind it from the second on. */
static void name_scratch(char name[NAME_SIZE], unsigned long process, const char *stamp, unsigned long attempt) {
    snprintf(name, NAME_SIZE, attempt == 0 ? "%lu-%s" : "%lu-%s-%lu", process, stamp, attempt);
}

/** Copies the `yyyymmddThhmmssZ` at `text`; 0 where none is there. */
static int read_stamp(const char *text, char stamp[17]) {
    static const char form[] = "00000000T000000Z";
    for (size_t index = 0; index < sizeof form - 1; index++) {
        int is_digit = text[index] >= '0' && text[index] <= '9';
        if (form[index] == '0' ? !is_digit : text[index] != form[index]) {
            return 0;
        }
        stamp[index] = text[index];
    }
    stamp[sizeof form - 1] = '\0';
    return 1;
}

/** The process a scratch folder belongs to; 0 for a name that is not, letter for letter, one name_scratch gives. */
static unsigned long owner_of(const char *name) {
    char stamp[17];
    char given[NAME_SIZE];
    char *end = NULL;
    unsigned long process = strtoul(name, &end, 10);
    if (end == name || *end != '-' || !read_stamp(end + 1, stamp)) {
        return 0;
    }
    const char *rest = end + sizeof stamp;
    unsigned long attempt = *rest == '-' ? strtoul(rest + 1, NULL, 10) : 0;
    name_scratch(given, process, stamp, attempt);
    return attempt < NAME_ATTEMPTS && strcmp(given, name) == 0 ? process : 0;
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
        if (owner != 0 && !disk_process_is_alive(owner)) {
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
    for (unsigned long attempt = 0; attempt < NAME_ATTEMPTS; attempt++) {
        char name[NAME_SIZE];
        name_scratch(name, disk_process_id(), stamp, attempt);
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
