#include <stdio.h>
#include <string.h>

#include "disk.h"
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

static const char *below_root(const sync_request *request, const char *path) {
    size_t length = strlen(request->root);
    return strncmp(path, request->root, length) == 0 && path[length] == '/' ? path + length + 1 : NULL;
}

/** What this run wrote as the CLAUDE.md of the org folder `folder`; NULL where it wrote none. */
static const char *rules_written_in(const sync_request *request, const char *folder) {
    size_t length = strlen(folder);
    for (size_t index = 0; index < request->rules_file_count; index++) {
        const char *path = request->rules_files[index];
        if (strncmp(path, folder, length) == 0 && strcmp(path + length, "/CLAUDE.md") == 0) {
            return request->rules_contents[index];
        }
    }
    return NULL;
}

static int is_empty_folder(const char *path) {
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    if (disk_names(path, &names, &count, &error) != NAULA_OK) {
        return 0;
    }
    disk_names_release(names, count);
    return count == 0;
}

static naula_status remove_empty_folder(const sync_request *request, const char *path, naula_refusal *refusal) {
    unsigned long error = 0;
    naula_status status = disk_folder_remove(request->root, below_root(request, path), DISK_FOR_PLAN_STEP, &error);
    if (status != NAULA_OK) {
        char text[256];
        disk_error_text(error, text, sizeof text);
        naula_refuse(refusal, "folder-not-removed", "look into it, then run naula sync again",
                     "cannot remove %s, which was empty a moment ago: %s", path, text);
        return status;
    }
    cli_print_plain_lines_format(stdout, "remove %s\n", path);
    return NAULA_OK;
}

/**
 * The CLAUDE.md naula wrote in the org folder `old` the org left for `new`: removed only while it holds exactly what
 * this run wrote in `new`, which is what it held, since an import names its rules relative to its own org folder.
 */
static naula_status remove_old_rules(const sync_request *request, const char *old, const char *new_folder,
                                     naula_refusal *refusal) {
    char *path = cli_join(old, "CLAUDE.md");
    if (path == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    const char *content = rules_written_in(request, new_folder);
    int holding = 0;
    unsigned long error = 0;
    naula_status status = !cli_exists(path) || content == NULL
                              ? NAULA_OK
                              : disk_file_remove_if_holding(request->root, below_root(request, path),
                                                            (const uint8_t *)content, strlen(content),
                                                            DISK_FOR_PLAN_STEP, &holding, &error);
    if (status == NAULA_OK && holding) {
        cli_print_plain_lines_format(stdout, "remove %s\n", path);
    } else if (status == NAULA_REFUSED) {
        char text[256];
        disk_error_text(error, text, sizeof text);
        naula_refuse(refusal, "file-not-removed", "remove it by hand", "cannot remove %s: %s", path, text);
    }
    naula_memory_release(path);
    return status == NAULA_NOT_FOUND ? NAULA_OK : status;
}

/**
 * Clears the org folder `old` once every checkout has left it for `new`: its generated CLAUDE.md, so a session started
 * there loads no stale import, its empty `repos` folder, and the folder itself once empty. Anything else is left and
 * named.
 */
static naula_status clear_left_folder(const sync_request *request, const char *old, const char *new_folder,
                                      naula_refusal *refusal) {
    char *repos = cli_join(old, "repos");
    if (repos == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = NAULA_OK;
    if (!cli_exists(repos) || is_empty_folder(repos)) {
        status = remove_old_rules(request, old, new_folder, refusal);
        if (status == NAULA_OK && cli_exists(repos)) {
            status = remove_empty_folder(request, repos, refusal);
        }
        if (status == NAULA_OK && is_empty_folder(old)) {
            status = remove_empty_folder(request, old, refusal);
        } else if (status == NAULA_OK) {
            cli_print_plain_lines_format(stdout, "left-alone org-folder-kept: %s: the org moved to %s, and what naula "
                                         "did not make here stays\n", old, new_folder);
        }
    }
    naula_memory_release(repos);
    return status;
}

static int is_at_or_below(const char *path, const char *folder) {
    size_t length = strlen(folder);
    return path != NULL && strncmp(path, folder, length) == 0 && (path[length] == '\0' || path[length] == '/');
}

/** Whether the plan still lays something out in `folder`, which is then still an org's own. */
static int plan_keeps(const naula_layout_plan *plan, const char *folder) {
    for (size_t index = 0; index < plan->step_count; index++) {
        const naula_layout_step *step = &plan->steps[index];
        int makes = step->kind == NAULA_MAKE_FOLDER || step->kind == NAULA_WRITE_FILE || step->kind == NAULA_MAKE_LINK;
        if ((makes && is_at_or_below(step->path, folder)) ||
            (step->kind == NAULA_MOVE_CHECKOUT && is_at_or_below(step->target, folder))) {
            return 1;
        }
    }
    return 0;
}

naula_status sync_clear_left_org_folders(const sync_request *request, const naula_layout_plan *plan,
                                         naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < plan->step_count; index++) {
        const naula_layout_step *step = &plan->steps[index];
        char *old = step->kind == NAULA_MOVE_CHECKOUT ? org_folder_of(step->path) : NULL;
        char *new_folder = old == NULL ? NULL : org_folder_of(step->target);
        int first = old != NULL;
        for (size_t earlier = 0; first && earlier < index; earlier++) {
            const naula_layout_step *before = &plan->steps[earlier];
            char *seen = before->kind == NAULA_MOVE_CHECKOUT ? org_folder_of(before->path) : NULL;
            first = seen == NULL || strcmp(seen, old) != 0;
            naula_memory_release(seen);
        }
        if (first && new_folder != NULL && strcmp(old, new_folder) != 0 && below_root(request, old) != NULL &&
            !plan_keeps(plan, old) && cli_is_folder(old)) {
            status = clear_left_folder(request, old, new_folder, refusal);
        }
        naula_memory_release(new_folder);
        naula_memory_release(old);
    }
    return status;
}
