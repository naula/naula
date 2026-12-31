#include "ci_disk.h"

#include <stdlib.h>
#include <string.h>

#include "cli.h"
#include "disk.h"
#include "naula/memory.h"

naula_status ci_disk_refuse(const char *path, unsigned long error, naula_refusal *refusal) {
    char why[256];
    disk_error_text(error, why, sizeof why);
    naula_refuse_on_one_line(refusal, "ci-file-failed", "check it can be read and written",
                             "cannot read or write %s: %s", path, why);
    return NAULA_REFUSED;
}

static naula_status make_parent(const char *root, const char *below, naula_refusal *refusal) {
    const char *slash = strrchr(below, '/');
    if (slash == NULL) {
        return NAULA_OK;
    }
    char *parent = cli_format("%.*s", (int)(slash - below), below);
    naula_status status = parent == NULL ? NAULA_OUT_OF_MEMORY : cli_make_folders_below(root, parent, refusal);
    naula_memory_release(parent);
    return status;
}

naula_status ci_disk_write(const char *root, const char *below, const char *bytes, size_t length, naula_refusal *refusal) {
    unsigned long error = 0;
    naula_status status = make_parent(root, below, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    status = disk_file_replace(root, below, (const uint8_t *)bytes, length, DISK_FOR_PLAN_STEP, &error);
    return status == NAULA_REFUSED ? ci_disk_refuse(below, error, refusal) : status;
}

static int compare_names(const void *left, const void *right) {
    return strcmp(*(char *const *)left, *(char *const *)right);
}

/** @implNote Windows lists nothing for a path that ends with a slash, so the folder is asked for itself. */
naula_status ci_disk_names(const char *folder, char ***names, size_t *count, naula_refusal *refusal) {
    disk_kind kind = DISK_MISSING;
    unsigned long error = 0;
    char *itself = cli_format("%s/.", folder);
    naula_status status = itself == NULL ? NAULA_OUT_OF_MEMORY : disk_kind_of(itself, &kind, &error);
    *names = NULL;
    *count = 0;
    if (status == NAULA_OK && kind == DISK_FOLDER) {
        status = disk_names(itself, names, count, &error);
    }
    if (*count > 1) {
        qsort(*names, *count, sizeof **names, compare_names);
    }
    naula_memory_release(itself);
    return status == NAULA_OK || status == NAULA_OUT_OF_MEMORY ? status : ci_disk_refuse(folder, error, refusal);
}
