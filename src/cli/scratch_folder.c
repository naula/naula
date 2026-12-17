#include "scratch_folder.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli.h"
#include "disk.h"
#include "disk_private.h"
#include "naula/memory.h"

#define NAME_SIZE 96
#define NAME_ATTEMPTS 1000u

struct cli_scratch {
    char *parent;
    char *path;
    disk_private_folder *folder;
};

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

static naula_status refuse_system(const char *what, const char *path, unsigned long error, naula_refusal *refusal) {
    char text[256];
    disk_error_text(error, text, sizeof text);
    naula_refuse(refusal, "cache-unwritable", "check the cache folder can be read and written", "cannot %s %s: %s", what,
                 path, text);
    return NAULA_REFUSED;
}

static naula_status refuse_folder(const char *path, disk_private_refusal why, unsigned long error,
                                  naula_refusal *refusal) {
    if (why == DISK_PRIVATE_REFUSED) {
        return refuse_system("use", path, error, refusal);
    }
    naula_refuse(refusal, "cache-unsafe",
                 "make the cache folder yours and writable by you alone (chmod go-w), or name another with NAULA_CACHE",
                 "%s %s, who could change what naula keeps there for itself", path,
                 why == DISK_PRIVATE_NOT_OWN ? "belongs to another user" : "can be written by other users");
    return NAULA_REFUSED;
}

static naula_status make_fresh_folder(const disk_private_folder *parent, cli_scratch *scratch,
                                      naula_refusal *refusal) {
    char stamp[17];
    unsigned long error = 0;
    int exists = 1;
    disk_utc_stamp(stamp);
    for (unsigned long attempt = 0; attempt < NAME_ATTEMPTS && exists; attempt++) {
        char name[NAME_SIZE];
        name_scratch(name, disk_process_id(), stamp, attempt);
        char *path = cli_join(scratch->parent, name);
        if (path == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        naula_status status = disk_private_folder_make(parent, name, &exists, &scratch->folder, &error);
        if (status != NAULA_REFUSED) {
            scratch->path = path;
            return status;
        }
        naula_memory_release(path);
    }
    return refuse_system("make a folder in", scratch->parent, error, refusal);
}

static naula_status open_in_cache(const char *cache_directory, const char *kind, cli_scratch *scratch,
                                  naula_refusal *refusal) {
    disk_private_folder *cache = NULL;
    disk_private_folder *parent = NULL;
    disk_private_refusal why = DISK_PRIVATE_REFUSED;
    unsigned long error = 0;
    naula_status status = disk_private_base_open(cache_directory, &cache, &why, &error);
    if (status == NAULA_REFUSED) {
        return refuse_folder(cache_directory, why, error, refusal);
    }
    if (status == NAULA_OK) {
        status = disk_private_folder_enter(cache, kind, &parent, &why, &error);
        status = status == NAULA_REFUSED ? refuse_folder(scratch->parent, why, error, refusal) : status;
    }
    if (status == NAULA_OK) {
        sweep(scratch->parent);
        status = make_fresh_folder(parent, scratch, refusal);
    }
    disk_private_folder_close(parent);
    disk_private_folder_close(cache);
    return status;
}

naula_status cli_scratch_open(const char *cache_directory, const char *kind, cli_scratch **scratch,
                              naula_refusal *refusal) {
    *scratch = NULL;
    cli_scratch *made = naula_memory_allocate(sizeof *made);
    if (made == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(made, 0, sizeof *made);
    made->parent = cli_join(cache_directory, kind);
    naula_status status =
        made->parent == NULL ? NAULA_OUT_OF_MEMORY : open_in_cache(cache_directory, kind, made, refusal);
    if (status != NAULA_OK) {
        cli_scratch_close(made);
        return status;
    }
    *scratch = made;
    return NAULA_OK;
}

const char *cli_scratch_path(const cli_scratch *scratch) {
    return scratch->path;
}

naula_status cli_scratch_write(const cli_scratch *scratch, const char *name, const uint8_t *bytes, size_t length,
                               naula_refusal *refusal) {
    unsigned long error = 0;
    naula_status status = disk_private_file_write(scratch->folder, name, bytes, length, &error);
    return status == NAULA_REFUSED ? refuse_system("write into", scratch->path, error, refusal) : status;
}

naula_status cli_scratch_read(const cli_scratch *scratch, const char *name, uint8_t **bytes, size_t *length,
                              naula_refusal *refusal) {
    unsigned long error = 0;
    naula_status status = disk_private_file_read(scratch->folder, name, bytes, length, &error);
    return status == NAULA_REFUSED ? refuse_system("read what was written into", scratch->path, error, refusal) : status;
}

void cli_scratch_close(cli_scratch *scratch) {
    if (scratch == NULL) {
        return;
    }
    disk_private_folder_close(scratch->folder);
    if (scratch->path != NULL) {
        disk_removal_refusal reason = DISK_REMOVAL_REFUSED;
        unsigned long error = 0;
        disk_tree_remove(scratch->parent, strrchr(scratch->path, '/') + 1, &reason, &error);
    }
    naula_memory_release(scratch->path);
    naula_memory_release(scratch->parent);
    naula_memory_release(scratch);
}
