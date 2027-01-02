#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "layout_apply_internal.h"
#include "layout_internal.h"
#include "naula/memory.h"

#define LOCK_NAME "lock"

static const char *const LOCKED_FIX = "wait for the other naula to finish; when no naula runs on this root, remove the "
                                      "lock file by hand";
static const char *const STALE_FIX = "check that no naula runs on this root, remove the lock file by hand, then run "
                                     "naula sync, which finishes what that one began";

static char *lock_path_of(const char *root) {
    char *folder = layout_join(root, APPLY_JOURNAL_FOLDER);
    char *path = folder == NULL ? NULL : layout_join(folder, LOCK_NAME);
    naula_memory_release(folder);
    return path;
}

/** NAULA_OK with `named` set when the lock names a process id; out of memory is never read as a lock naming none. */
static naula_status read_holder(const char *path, unsigned long *holder, int *named) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    unsigned long error = 0;
    *named = 0;
    naula_status status = disk_file_read(path, &bytes, &length, &error);
    if (status != NAULA_OK) {
        return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
    }
    char *end = NULL;
    unsigned long value = strtoul((const char *)bytes, &end, 10);
    *named = end != (char *)bytes && *end == '\n' && end[1] == '\0' && value != 0;
    naula_memory_release(bytes);
    *holder = value;
    return NAULA_OK;
}

static naula_status refuse_held(const char *path, naula_refusal *refusal) {
    unsigned long holder = 0;
    int named = 0;
    naula_status status = read_holder(path, &holder, &named);
    if (status != NAULA_OK) {
        return status;
    }
    if (!named) {
        naula_refuse(refusal, "root-locked", LOCKED_FIX, "the lock %s is held by a naula whose process id it does not "
                                                         "name",
                     path);
    } else if (disk_process_is_alive(holder)) {
        naula_refuse(refusal, "root-locked", LOCKED_FIX, "the naula with process id %lu holds the lock %s", holder,
                     path);
    } else {
        naula_refuse(refusal, "stale-lock", STALE_FIX,
                     "the lock %s names process id %lu, which no longer runs: a naula stopped without finishing",
                     path, holder);
    }
    return NAULA_REFUSED;
}

/**
 * Takes away the lock of a process that is gone where no journal is unfinished, so it stopped before it changed anything
 * or after it was done; `*removed` is 0 where a person has to look.
 *
 * @implNote Removed only while it still names that process: another naula may have taken it over just before.
 */
static naula_status remove_harmless(const char *root, const char *path, int *removed) {
    unsigned long holder = 0;
    int named = 0;
    *removed = 0;
    naula_status status = read_holder(path, &holder, &named);
    if (status != NAULA_OK || !named || disk_process_is_alive(holder)) {
        return status;
    }
    char *journal_file = NULL;
    naula_refusal unsaid = {0};
    unsaid.size = sizeof unsaid;
    status = naula_journal_unfinished(root, &journal_file, &unsaid);
    naula_memory_release(journal_file);
    if (status != NAULA_NOT_FOUND) {
        return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
    }
    char text[32];
    int holding = 0;
    unsigned long error = 0;
    snprintf(text, sizeof text, "%lu\n", holder);
    status = disk_file_remove_if_holding(root, APPLY_JOURNAL_FOLDER "/" LOCK_NAME, (const uint8_t *)text, strlen(text),
                                         DISK_FOR_NAULA_FILE, &holding, &error);
    *removed = status == NAULA_OK && holding;
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

static naula_status create_lock(const char *root, disk_owned_file **lock, int *exists, unsigned long *error) {
    char text[32];
    snprintf(text, sizeof text, "%lu\n", disk_process_id());
    *exists = 0;
    return disk_owned_file_create(root, APPLY_JOURNAL_FOLDER "/" LOCK_NAME, (const uint8_t *)text, strlen(text), exists,
                                  lock, error);
}

static disk_owned_file *held_lock;
static char *held_lock_path;

naula_status root_lock_take(const char *root, disk_owned_file **lock, naula_refusal *refusal) {
    *lock = NULL;
    char *lock_path = lock_path_of(root);
    if (lock_path == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    if (held_lock_path != NULL && strcmp(lock_path, held_lock_path) == 0) {
        naula_memory_release(lock_path);
        return NAULA_OK;
    }
    disk_kind kind = DISK_MISSING;
    unsigned long error = 0;
    naula_status status = disk_kind_of(lock_path, &kind, &error);
    if (status == NAULA_OK && kind != DISK_MISSING && kind != DISK_FILE) {
        naula_refuse(refusal, "record-is-link", "remove it; naula keeps its lock as a regular file",
                     "the lock %s is not a regular file", lock_path);
        status = NAULA_REFUSED;
    } else if (status == NAULA_REFUSED) {
        status = apply_refuse_disk(refusal, "root-unreadable", LOCKED_FIX, "cannot read", lock_path, error);
    }
    if (status == NAULA_OK) {
        int exists = 0;
        int removed = 0;
        status = create_lock(root, lock, &exists, &error);
        if (status == NAULA_REFUSED && exists) {
            naula_status looked = remove_harmless(root, lock_path, &removed);
            status = looked == NAULA_OK ? status : looked;
        }
        if (removed) {
            status = create_lock(root, lock, &exists, &error);
        }
        if (status == NAULA_REFUSED) {
            status = exists ? refuse_held(lock_path, refusal)
                            : apply_refuse_disk(refusal, "root-unwritable", LOCKED_FIX, "cannot create", lock_path,
                                                error);
        }
    }
    naula_memory_release(lock_path);
    return status;
}

void root_lock_release(disk_owned_file *lock) {
    disk_owned_file_remove(lock);
}

naula_status naula_root_hold(const char *root, naula_refusal *refusal) {
    if (held_lock_path != NULL) {
        naula_refuse(refusal, "root-already-held", "let go of the root this process holds first",
                     "this process already holds the root lock %s", held_lock_path);
        return NAULA_REFUSED;
    }
    naula_status status = apply_check_root(root, 1, refusal);
    disk_owned_file *lock = NULL;
    if (status == NAULA_OK) {
        status = root_lock_take(root, &lock, refusal);
    }
    char *path = status == NAULA_OK ? lock_path_of(root) : NULL;
    if (status == NAULA_OK && path == NULL) {
        root_lock_release(lock);
        return NAULA_OUT_OF_MEMORY;
    }
    held_lock = lock;
    held_lock_path = path;
    return status;
}

void naula_root_unhold(void) {
    disk_owned_file *lock = held_lock;
    char *path = held_lock_path;
    held_lock = NULL;
    held_lock_path = NULL;
    root_lock_release(lock);
    naula_memory_release(path);
}
