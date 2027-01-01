#include <stdio.h>
#include <string.h>

#include "disk.h"
#include "layout_internal.h"
#include "naula/memory.h"
#include "sync_internal.h"

/** The org folder holding the checkout at `path`, `<org folder>/repos/<checkout>`; NULL where it is in no `repos`. */
static char *org_folder_of(const char *path) {
    const char *checkout = path == NULL ? NULL : strrchr(path, '/');
    size_t repos = checkout == NULL ? 0 : (size_t)(checkout - path);
    if (repos < 6 || strncmp(path + repos - 6, "/repos", 6) != 0) {
        return NULL;
    }
    return cli_format("%.*s", (int)(repos - 6), path);
}

/** Whether the plan still lays something out in `folder`, which is then still an org's own. */
static int plan_keeps(const naula_layout_plan *plan, const char *folder) {
    for (size_t index = 0; index < plan->step_count; index++) {
        const naula_layout_step *step = &plan->steps[index];
        int makes = step->kind == NAULA_MAKE_FOLDER || step->kind == NAULA_WRITE_FILE || step->kind == NAULA_MAKE_LINK;
        const char *place = step->kind == NAULA_MOVE_CHECKOUT ? step->target : makes ? step->path : NULL;
        if (place != NULL && layout_path_encloses(folder, place)) {
            return 1;
        }
    }
    return 0;
}

static const naula_layout_step *step_at(const naula_layout_plan *plan, uint32_t kind, const char *path) {
    for (size_t index = 0; index < plan->step_count; index++) {
        const naula_layout_step *step = &plan->steps[index];
        if (step->kind == kind && layout_path_equal(step->path, path)) {
            return step;
        }
    }
    return NULL;
}

/** Whether the plan moves everything out of the folder `repos`, which may be missing. */
static naula_status is_emptied(const naula_layout_plan *plan, const char *repos, int *emptied) {
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    *emptied = !cli_exists(repos);
    if (*emptied) {
        return NAULA_OK;
    }
    naula_status status = disk_names(repos, &names, &count, &error);
    *emptied = status == NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && *emptied && index < count; index++) {
        char *path = cli_join(repos, names[index]);
        status = path == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
        *emptied = path != NULL && step_at(plan, NAULA_MOVE_CHECKOUT, path) != NULL;
        naula_memory_release(path);
    }
    disk_names_release(names, count);
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

/** @implNote An import names its rules relative to its own org folder, so the old one held what the new one gets. */
static naula_status remove_old_rules(naula_layout_plan *plan, const char *old, const char *new_folder) {
    char *path = cli_join(old, "CLAUDE.md");
    char *written_at = cli_join(new_folder, "CLAUDE.md");
    naula_status status = path == NULL || written_at == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    const naula_layout_step *written = status == NAULA_OK ? step_at(plan, NAULA_WRITE_FILE, written_at) : NULL;
    if (written != NULL) {
        status = sync_add_step(plan, NAULA_REMOVE_FILE, path, NULL, written->content);
    }
    naula_memory_release(written_at);
    naula_memory_release(path);
    return status;
}

static naula_status clear_left_folder(naula_layout_plan *plan, const char *old, const char *new_folder) {
    int emptied = 0;
    char *repos = cli_join(old, "repos");
    naula_status status = repos == NULL ? NAULA_OUT_OF_MEMORY : is_emptied(plan, repos, &emptied);
    if (status == NAULA_OK && emptied) {
        status = remove_old_rules(plan, old, new_folder);
    }
    if (status == NAULA_OK && emptied) {
        status = sync_add_step(plan, NAULA_REMOVE_FOLDER, repos, NULL, NULL);
    }
    if (status == NAULA_OK && emptied) {
        status = sync_add_step(plan, NAULA_REMOVE_FOLDER, old, NULL, NULL);
    }
    naula_memory_release(repos);
    return status;
}

static naula_status clear_what_moves_leave(const char *root, const naula_layout_plan *moves, naula_layout_plan *plan) {
    naula_status status = NAULA_OK;
    size_t count = moves->step_count;
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        const naula_layout_step *step = &moves->steps[index];
        char *old = step->kind == NAULA_MOVE_CHECKOUT ? org_folder_of(step->path) : NULL;
        char *new_folder = old == NULL ? NULL : org_folder_of(step->target);
        if (new_folder != NULL && !layout_path_equal(old, new_folder) && layout_path_strictly_encloses(root, old) &&
            step_at(plan, NAULA_REMOVE_FOLDER, old) == NULL && !plan_keeps(plan, old) && cli_is_folder(old)) {
            status = clear_left_folder(plan, old, new_folder);
        }
        naula_memory_release(new_folder);
        naula_memory_release(old);
    }
    return status;
}

/** Whether `path` is where naula keeps an org's folder, directly in an `orgs`. */
static int is_org_folder(const char *path) {
    char *holding = naula_memory_duplicate_text(path);
    char *slash = holding == NULL ? NULL : strrchr(holding, '/');
    if (slash != NULL) {
        *slash = '\0';
    }
    int is_one = slash != NULL && strcmp(layout_basename(holding), "orgs") == 0;
    naula_memory_release(holding);
    return is_one;
}

static int is_linked_elsewhere(const naula_layout_plan *plan, const char *folder) {
    for (size_t index = 0; index < plan->step_count; index++) {
        const naula_layout_step *step = &plan->steps[index];
        if (step->kind == NAULA_MAKE_LINK && layout_path_equal(step->target, folder)) {
            return 1;
        }
    }
    return 0;
}

/** Whether the org folder holds nothing but a `repos` the plan empties, or is not there. */
static naula_status is_left_bare(const naula_layout_plan *plan, const char *folder, int *bare) {
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    *bare = !cli_exists(folder);
    if (*bare) {
        return NAULA_OK;
    }
    naula_status status = disk_names(folder, &names, &count, &error);
    *bare = status == NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && *bare && index < count; index++) {
        char *path = cli_join(folder, names[index]);
        status = path == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
        *bare = path != NULL && strcmp(names[index], "repos") == 0;
        if (*bare) {
            status = is_emptied(plan, path, bare);
        }
        naula_memory_release(path);
    }
    disk_names_release(names, count);
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

static naula_status remove_bare_folder(naula_layout_plan *plan, const char *folder) {
    char *repos = cli_join(folder, "repos");
    naula_status status = repos == NULL ? NAULA_OUT_OF_MEMORY : sync_add_step(plan, NAULA_REMOVE_FOLDER, repos, NULL, NULL);
    naula_memory_release(repos);
    return status == NAULA_OK ? sync_add_step(plan, NAULA_REMOVE_FOLDER, folder, NULL, NULL) : status;
}

/**
 * The link of an org no longer laid out stays while its folder holds anything, since what stays there, a clone with work
 * in it above all, is found by that name alone.
 */
static naula_status keep_links_to_what_stays(naula_layout_plan *plan) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < plan->step_count;) {
        const naula_layout_step *step = &plan->steps[index];
        int bare = 0;
        if (step->kind != NAULA_REMOVE_LINK || !is_org_folder(step->target) || is_linked_elsewhere(plan, step->target) ||
            plan_keeps(plan, step->path) || step_at(plan, NAULA_REMOVE_FOLDER, step->target) != NULL) {
            index++;
            continue;
        }
        status = is_left_bare(plan, step->target, &bare);
        if (status == NAULA_OK && bare) {
            status = remove_bare_folder(plan, plan->steps[index].target);
            index++;
        } else if (status == NAULA_OK) {
            sync_drop_step(plan, index);
        }
    }
    return status;
}

naula_status sync_plan_left_org_folders(const sync_request *request, naula_layout_plan *plan) {
    naula_status status = clear_what_moves_leave(request->root, plan, plan);
    if (status == NAULA_OK) {
        status = clear_what_moves_leave(request->root, &request->put_back.done, plan);
    }
    return status == NAULA_OK ? keep_links_to_what_stays(plan) : status;
}

/** Where the org whose folder was `folder` moved, by a checkout of it; NULL where `folder` was no org's. */
static char *moved_to(const naula_layout_plan *plan, const char *folder) {
    char *found = NULL;
    for (size_t index = 0; found == NULL && index < plan->step_count; index++) {
        const naula_layout_step *step = &plan->steps[index];
        char *old = step->kind == NAULA_MOVE_CHECKOUT ? org_folder_of(step->path) : NULL;
        found = old != NULL && layout_path_equal(old, folder) ? org_folder_of(step->target) : NULL;
        naula_memory_release(old);
    }
    return found;
}

void sync_say_kept_org_folders(const naula_layout_plan *plan) {
    for (size_t index = 0; index < plan->step_count; index++) {
        const naula_layout_step *step = &plan->steps[index];
        int is_kept = step->kind == NAULA_REMOVE_FOLDER && cli_is_folder(step->path);
        char *new_folder = is_kept ? moved_to(plan, step->path) : NULL;
        if (new_folder != NULL) {
            cli_print_plain_lines_format(stdout, "left-alone org-folder-kept: %s: the org moved to %s, and what naula "
                                         "did not make here stays\n", step->path, new_folder);
        }
        naula_memory_release(new_folder);
    }
}
