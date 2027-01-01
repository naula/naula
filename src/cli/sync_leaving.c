#include <string.h>

#include "disk.h"
#include "layout_internal.h"
#include "naula/memory.h"
#include "sync_internal.h"

static int takes_from(const naula_layout_step *step) {
    return step->kind == NAULA_MOVE_CHECKOUT || step->kind == NAULA_REMOVE_LINK || step->kind == NAULA_REMOVE_FILE;
}

static int is_taken(const naula_layout_plan *plan, const char *path) {
    for (size_t index = 0; index < plan->step_count; index++) {
        if (takes_from(&plan->steps[index]) && layout_path_equal(plan->steps[index].path, path)) {
            return 1;
        }
    }
    return 0;
}

int sync_is_taken_from(const naula_layout_plan *plan, const char *folder) {
    for (size_t index = 0; index < plan->step_count; index++) {
        if (takes_from(&plan->steps[index]) && layout_path_strictly_encloses(folder, plan->steps[index].path)) {
            return 1;
        }
    }
    return 0;
}

/** Whether naula makes folders of this name: `repos` and `orgs` in an org's folder, and each org's in an `orgs`. */
static int is_made_by_naula(const char *folder, const char *name) {
    return strcmp(name, "repos") == 0 || strcmp(name, "orgs") == 0 || strcmp(layout_basename(folder), "orgs") == 0;
}

static naula_status entry_leaves(const naula_layout_plan *plan, const char *folder, const char *name, int *leaves) {
    char *path = cli_join(folder, name);
    disk_kind kind = DISK_MISSING;
    unsigned long error = 0;
    naula_status status = path == NULL ? NAULA_OUT_OF_MEMORY : disk_kind_of(path, &kind, &error);
    *leaves = status == NAULA_OK && is_taken(plan, path);
    if (status == NAULA_OK && !*leaves && kind == DISK_FOLDER &&
        (is_made_by_naula(folder, name) || sync_is_taken_from(plan, path))) {
        status = sync_all_leaves(plan, path, leaves);
    }
    naula_memory_release(path);
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

naula_status sync_all_leaves(const naula_layout_plan *plan, const char *folder, int *leaves) {
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    *leaves = !cli_exists(folder);
    if (*leaves) {
        return NAULA_OK;
    }
    naula_status status = disk_names(folder, &names, &count, &error);
    *leaves = status == NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && *leaves && index < count; index++) {
        status = entry_leaves(plan, folder, names[index], leaves);
    }
    disk_names_release(names, count);
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

static void forget_removal(naula_layout_plan *plan, const char *folder, size_t *at) {
    for (size_t index = 0; index < plan->step_count; index++) {
        if (plan->steps[index].kind == NAULA_REMOVE_FOLDER && layout_path_equal(plan->steps[index].path, folder)) {
            sync_drop_step(plan, index);
            *at -= index < *at;
            return;
        }
    }
}

static naula_status insert_removal(naula_layout_plan *plan, const char *folder, size_t *at) {
    naula_status status = sync_add_step(plan, NAULA_REMOVE_FOLDER, folder, NULL, NULL);
    if (status == NAULA_OK) {
        naula_layout_step added = plan->steps[plan->step_count - 1];
        memmove(plan->steps + *at + 1, plan->steps + *at, (plan->step_count - 1 - *at) * sizeof added);
        plan->steps[(*at)++] = added;
    }
    return status;
}

naula_status sync_remove_left(naula_layout_plan *plan, const char *folder, size_t *at) {
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    if (!cli_is_folder(folder)) {
        return NAULA_OK;
    }
    naula_status status = disk_names(folder, &names, &count, &error);
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        char *path = cli_join(folder, names[index]);
        disk_kind kind = DISK_MISSING;
        status = path == NULL ? NAULA_OUT_OF_MEMORY : disk_kind_of(path, &kind, &error);
        if (status == NAULA_OK && kind == DISK_FOLDER && !is_taken(plan, path)) {
            status = sync_remove_left(plan, path, at);
        }
        naula_memory_release(path);
    }
    disk_names_release(names, count);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    forget_removal(plan, folder, at);
    return insert_removal(plan, folder, at);
}
