#include <stdio.h>
#include <string.h>

#include "layout_internal.h"
#include "naula/memory.h"
#include "sync_internal.h"
#include "worktrees.h"

naula_status sync_leave(sync_repo *repo, const char *code, char *why) {
    if (why == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_memory_release(repo->left_why);
    repo->left_why = why;
    repo->layout.left_code = code;
    repo->layout.left_why = why;
    return NAULA_OK;
}

naula_status sync_leave_unsettled(sync_repo *repo) {
    return sync_leave(repo, "repo-unsettled",
                      cli_format("custody settles no home for it, so its checkout and its link stay as they are: %s",
                                 repo->unsettled));
}

static int carries(const sync_repo *repo, const naula_id *id) {
    return naula_id_compare(&repo->layout.id, id) == 0;
}

static naula_status take_checkout(sync_repo *repo, const sync_checkout *checkout) {
    repo->layout.current_path = naula_memory_duplicate_text(checkout->path);
    repo->layout.clean_and_pushed = checkout->clean_and_pushed;
    return repo->layout.current_path == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static char *name_the_clones(const sync_model *model, const naula_id *id) {
    char *named = naula_memory_duplicate_text("");
    for (size_t index = 0; named != NULL && index < model->checkout_count; index++) {
        if (naula_id_compare(&model->checkouts[index].id, id) == 0) {
            char *longer = cli_format("%s%s%s", named, named[0] == '\0' ? "" : ", ", model->checkouts[index].path);
            naula_memory_release(named);
            named = longer;
        }
    }
    return named;
}

static naula_status leave_several(const sync_model *model, sync_repo *repo) {
    char *named = name_the_clones(model, &repo->layout.id);
    if (named == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    char *why = cli_format("the root holds more than one clone of it and none where naula keeps it, so all stay as they "
                           "are: %s; move all but one out of the root, then run again",
                           named);
    naula_memory_release(named);
    return sync_leave(repo, "several-clones", why);
}

/** The checkout of the repo: the one where naula keeps it, else the only one there is. */
static naula_status place_checkout(const sync_model *model, sync_repo *repo) {
    const sync_checkout *chosen = NULL;
    size_t count = 0;
    int is_in_place = 0;
    for (size_t index = 0; index < model->checkout_count; index++) {
        const sync_checkout *checkout = &model->checkouts[index];
        if (!carries(repo, &checkout->id)) {
            continue;
        }
        int is_kept_here = sync_is_checkout_of(checkout->path, &checkout->id);
        chosen = chosen == NULL || (is_kept_here && !is_in_place) ? checkout : chosen;
        is_in_place |= is_kept_here;
        count++;
    }
    if (count > 1 && !is_in_place) {
        return leave_several(model, repo);
    }
    return chosen == NULL ? NAULA_OK : take_checkout(repo, chosen);
}

naula_status sync_place_checkouts(sync_model *model) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < model->repo_count; index++) {
        sync_repo *repo = &model->repos[index];
        if (repo->layout.current_path == NULL && repo->layout.left_code == NULL) {
            status = place_checkout(model, repo);
        }
    }
    return status;
}

static naula_status add_passed(sync_model *model, const char *path, char *why) {
    sync_passed *grown = why == NULL ? NULL
                                     : naula_memory_reallocate(model->passed, (model->passed_count + 1) * sizeof *grown);
    model->passed = grown == NULL ? model->passed : grown;
    char *copy = grown == NULL ? NULL : naula_memory_duplicate_text(path);
    if (copy == NULL) {
        naula_memory_release(why);
        return NAULA_OUT_OF_MEMORY;
    }
    model->passed[model->passed_count].path = copy;
    model->passed[model->passed_count++].why = why;
    return NAULA_OK;
}

/** What a folder is whose `.git` names `git_folder`, with the clone it belongs to. */
static char *describe_passed(const char *git_folder) {
    const char *records = git_folder == NULL ? NULL : strstr(git_folder, "/.git/worktrees/");
    const char *modules = git_folder == NULL ? NULL : strstr(git_folder, "/.git/modules/");
    if (modules != NULL) {
        return cli_format("a submodule's folder of %.*s", (int)(modules - git_folder), git_folder);
    }
    if (records == NULL) {
        return cli_format("a folder whose .git leads to %s", git_folder == NULL ? "no git folder" : git_folder);
    }
    return cli_format(strstr(records, "/modules/") == NULL ? "a linked worktree of %.*s"
                                                           : "a submodule's folder in a linked worktree of %.*s",
                      (int)(records - git_folder), git_folder);
}

naula_status sync_pass_over(sync_model *model, const char *path) {
    char *git_folder = NULL;
    naula_status status = cli_git_folder_named_by(path, &git_folder);
    if (status == NAULA_OK) {
        status = add_passed(model, path, describe_passed(git_folder));
    }
    naula_memory_release(git_folder);
    return status;
}

static void say_second_clone(const sync_model *model, const sync_checkout *checkout) {
    for (size_t index = 0; index < model->repo_count; index++) {
        const naula_layout_repo *repo = &model->repos[index].layout;
        if (repo->left_code == NULL && repo->current_path != NULL && carries(&model->repos[index], &checkout->id)) {
            if (!layout_path_equal(repo->current_path, checkout->path)) {
                printf("note second-clone: %s: another clone of %s, whose checkout is %s, so it stays as it is\n",
                       checkout->path, repo->name == NULL ? repo->id.commit : repo->name, repo->current_path);
            }
            return;
        }
    }
}

void sync_say_passed_over(const sync_model *model) {
    for (size_t index = 0; index < model->passed_count; index++) {
        printf("note passed-over: %s: %s, so it is no checkout of naula's and stays as it is\n",
               model->passed[index].path, model->passed[index].why);
    }
    for (size_t index = 0; index < model->checkout_count; index++) {
        say_second_clone(model, &model->checkouts[index]);
    }
}

/** Names a living worktree of another clone inside `folder`, which a move of `folder` would carry away. */
static naula_status find_carried_worktree(const sync_model *model, const char *folder, char **why) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && *why == NULL && index < model->checkout_count; index++) {
        const char *clone = model->checkouts[index].path;
        cli_worktrees living;
        if (layout_path_equal(clone, folder)) {
            continue;
        }
        status = cli_worktrees_of(clone, &living);
        for (size_t each = 0; status == NAULA_OK && *why == NULL && each < living.count; each++) {
            if (layout_path_encloses(folder, living.paths[each])) {
                *why = cli_format("the linked worktree %s of %s lies inside it; move it out with git worktree move",
                                  living.paths[each], clone);
                status = *why == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
            }
        }
        cli_worktrees_release(&living);
    }
    return status;
}

static sync_repo *repo_at(sync_model *model, const char *path) {
    for (size_t index = 0; index < model->repo_count; index++) {
        const char *current = model->repos[index].layout.current_path;
        if (current != NULL && layout_path_equal(current, path)) {
            return &model->repos[index];
        }
    }
    return NULL;
}

naula_status sync_leave_unmovable(sync_model *model, const naula_layout_plan *plan, size_t *left) {
    *left = 0;
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < plan->step_count; index++) {
        const naula_layout_step *step = &plan->steps[index];
        sync_repo *repo = step->kind == NAULA_MOVE_CHECKOUT ? repo_at(model, step->path) : NULL;
        char *why = NULL;
        if (repo == NULL) {
            continue;
        }
        status = cli_worktrees_block_move(step->path, &why);
        if (status == NAULA_OK && why == NULL) {
            status = find_carried_worktree(model, step->path, &why);
        }
        if (status == NAULA_OK && why != NULL) {
            status = sync_leave(repo, "worktree-in-the-way",
                                cli_format("it is not moved to %s: %s", step->target, why));
            (*left)++;
        }
        naula_memory_release(why);
    }
    return status;
}
