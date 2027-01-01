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

static naula_status remove_if_left(naula_layout_plan *plan, const char *old, const char *name, int *leaves) {
    char *folder = cli_join(old, name);
    naula_status status = folder == NULL ? NAULA_OUT_OF_MEMORY : sync_all_leaves(plan, folder, leaves);
    size_t at = plan->step_count;
    if (status == NAULA_OK && *leaves) {
        status = sync_remove_left(plan, folder, &at);
    }
    naula_memory_release(folder);
    return status;
}

static naula_status clear_left_folder(naula_layout_plan *plan, const char *old, const char *new_folder) {
    int is_without_repos = 0;
    int is_without_orgs = 0;
    naula_status status = remove_if_left(plan, old, "repos", &is_without_repos);
    if (status != NAULA_OK || !is_without_repos) {
        return status;
    }
    status = remove_if_left(plan, old, "orgs", &is_without_orgs);
    if (status == NAULA_OK) {
        status = remove_old_rules(plan, old, new_folder);
    }
    return status == NAULA_OK ? sync_add_step(plan, NAULA_REMOVE_FOLDER, old, NULL, NULL) : status;
}

static int is_listed(const cli_paths *paths, const char *path) {
    for (size_t index = 0; index < paths->count; index++) {
        if (layout_path_equal(paths->items[index], path)) {
            return 1;
        }
    }
    return 0;
}

/**
 * The step of `moves` leaving the org folder with the longest path that is not in `seen`, so a nested org's goes before
 * the one around it; NULL where none is left.
 */
static const naula_layout_step *next_left(const char *root, const naula_layout_plan *moves,
                                          const naula_layout_plan *plan, const cli_paths *seen) {
    const naula_layout_step *next = NULL;
    size_t longest = 0;
    for (size_t index = 0; index < moves->step_count; index++) {
        const naula_layout_step *step = &moves->steps[index];
        char *old = step->kind == NAULA_MOVE_CHECKOUT ? org_folder_of(step->path) : NULL;
        char *new_folder = old == NULL ? NULL : org_folder_of(step->target);
        if (new_folder != NULL && strlen(old) > longest && !is_listed(seen, old) &&
            !layout_path_equal(old, new_folder) && layout_path_strictly_encloses(root, old) &&
            step_at(plan, NAULA_REMOVE_FOLDER, old) == NULL && !plan_keeps(plan, old) && cli_is_folder(old)) {
            next = step;
            longest = strlen(old);
        }
        naula_memory_release(new_folder);
        naula_memory_release(old);
    }
    return next;
}

static naula_status clear_what_moves_leave(const char *root, const naula_layout_plan *moves, naula_layout_plan *plan) {
    cli_paths seen = {NULL, 0};
    naula_status status = NAULA_OK;
    const naula_layout_step *step = next_left(root, moves, plan, &seen);
    while (status == NAULA_OK && step != NULL) {
        char *old = org_folder_of(step->path);
        char *new_folder = org_folder_of(step->target);
        status = old == NULL || new_folder == NULL ? NAULA_OUT_OF_MEMORY : cli_paths_add(&seen, old);
        status = status == NAULA_OK ? clear_left_folder(plan, old, new_folder) : status;
        naula_memory_release(new_folder);
        naula_memory_release(old);
        step = next_left(root, moves, plan, &seen);
    }
    cli_paths_release(&seen);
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

/** Says where a released org's folder is once its name goes to another org, since nothing else leads there any more. */
static naula_status say_unnamed(naula_layout_plan *plan, const char *folder) {
    naula_status status = sync_add_step(plan, NAULA_REPORT, folder, NULL,
                                        "its org is held no more and another org takes its name, so no link leads to "
                                        "what is left here");
    if (status == NAULA_OK) {
        naula_layout_step *report = &plan->steps[plan->step_count - 1];
        snprintf(report->code, sizeof report->code, "org-folder-unnamed");
    }
    return status;
}

/** `index` is of the step that removes the link, and is moved on to the next one to look at. */
static naula_status settle_link(naula_layout_plan *plan, size_t *index) {
    int leaves = 0;
    const char *link = plan->steps[*index].path;
    char *folder = naula_memory_duplicate_text(plan->steps[*index].target);
    naula_status status = folder == NULL ? NAULA_OUT_OF_MEMORY : sync_all_leaves(plan, folder, &leaves);
    size_t at = plan->step_count;
    if (status == NAULA_OK && leaves) {
        status = sync_remove_left(plan, folder, &at);
        while (plan->steps[*index].path != link) {
            (*index)--;
        }
    } else if (status == NAULA_OK && plan_keeps(plan, link)) {
        status = say_unnamed(plan, folder);
    } else if (status == NAULA_OK) {
        sync_drop_step(plan, (*index)--);
    }
    (*index)++;
    naula_memory_release(folder);
    return status;
}

/**
 * The link of an org no longer laid out stays while its folder holds anything, since what stays there, a clone with work
 * in it above all, is found by that name alone.
 */
static naula_status keep_links_to_what_stays(naula_layout_plan *plan) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < plan->step_count;) {
        const naula_layout_step *step = &plan->steps[index];
        if (step->kind != NAULA_REMOVE_LINK || !is_org_folder(step->target) || is_linked_elsewhere(plan, step->target) ||
            step_at(plan, NAULA_REMOVE_FOLDER, step->target) != NULL) {
            index++;
            continue;
        }
        status = settle_link(plan, &index);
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
