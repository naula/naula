#include <string.h>

#include "cli.h"
#include "layout_internal.h"
#include "naula/memory.h"
#include "sync_internal.h"

const char SYNC_NOT_MENDED[] = "worktree-not-mended";

void sync_put_back_release(sync_put_back *put_back) {
    cli_paths_release(&put_back->paths);
    cli_paths_release(&put_back->reasons);
    naula_layout_plan_release(&put_back->done);
    naula_memory_release(put_back->failed_move);
    put_back->failed_move = NULL;
}

const char *sync_put_back_reason(const sync_put_back *put_back, const char *path) {
    for (size_t index = 0; index < put_back->paths.count; index++) {
        if (layout_path_equal(put_back->paths.items[index], path)) {
            return put_back->reasons.items[index];
        }
    }
    return NULL;
}

naula_status sync_put_back_keep(sync_put_back *put_back, naula_refusal *why) {
    char *reason = cli_format("%s; %s", why->detail, why->fix == NULL ? "" : why->fix);
    naula_status status = reason == NULL ? NAULA_OUT_OF_MEMORY : cli_paths_add(&put_back->paths, put_back->failed_move);
    if (status == NAULA_OK) {
        status = cli_paths_add(&put_back->reasons, reason);
    }
    naula_memory_release(reason);
    *why = cli_fresh_refusal();
    return status;
}

static naula_status refuse_left_out(size_t left_out, naula_refusal *refusal) {
    if (left_out == 0) {
        return NAULA_OK;
    }
    naula_refuse(refusal, "category-invalid", "give each repo named so above another folder in .naula.json, then run naula sync",
                 "everything else is done; %zu repo%s cannot be linked where the folders say, so each keeps its clone, "
                 "and the link it has where nothing else goes there",
                 left_out, left_out == 1 ? "" : "s");
    return NAULA_REFUSED;
}

naula_status sync_refuse_unfinished(const sync_request *request, naula_refusal *refusal) {
    const sync_put_back *put_back = &request->put_back;
    if (put_back->paths.count == 0) {
        return refuse_left_out(request->left_out, refusal);
    }
    naula_refuse(refusal, SYNC_NOT_MENDED,
                 "do what is said of each clone left alone as worktree-in-the-way, then run again",
                 "everything else is done; git fails in %zu clone%s, or in a linked worktree of one, once moved, so each "
                 "was put back where it was, the first: %s",
                 put_back->paths.count, put_back->paths.count == 1 ? "" : "s", put_back->paths.items[0]);
    return NAULA_REFUSED;
}

/** Takes the step over; its place in the list it came from holds nothing any more. */
static naula_status take_step(naula_layout_plan *plan, naula_layout_step *step) {
    naula_layout_step *grown = naula_memory_reallocate(plan->steps, (plan->step_count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    plan->steps = grown;
    plan->steps[plan->step_count++] = *step;
    step->path = NULL;
    step->target = NULL;
    step->content = NULL;
    return NAULA_OK;
}

/** `path` follows a folder at or above it that a step moved. */
static naula_status follow_step(const naula_layout_step *step, char **path) {
    if (*path == NULL || !layout_path_encloses(step->path, *path)) {
        return NAULA_OK;
    }
    char *now = cli_format("%s%s", step->target, *path + strlen(step->path));
    if (now == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_memory_release(*path);
    *path = now;
    return NAULA_OK;
}

static naula_status follow_move(sync_model *model, const naula_layout_step *step) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < model->repo_count; index++) {
        status = follow_step(step, &model->repos[index].layout.current_path);
    }
    for (size_t index = 0; status == NAULA_OK && index < model->checkout_count; index++) {
        status = follow_step(step, &model->checkouts[index].path);
    }
    return status;
}

/** Reads the links again, keeping what this run ruled on those still there. */
static naula_status read_links_again(const char *root, sync_model *model, naula_refusal *refusal) {
    naula_layout_links now;
    memset(&now, 0, sizeof now);
    now.size = sizeof now;
    naula_status status = naula_layout_links_scan(root, &now, refusal);
    for (size_t index = 0; status == NAULA_OK && index < now.count; index++) {
        for (size_t before = 0; before < model->links.count; before++) {
            const naula_layout_link *link = &model->links.links[before];
            if (!link->made_by_naula && layout_path_equal(link->path, now.links[index].path)) {
                now.links[index].made_by_naula = 0;
                now.links[index].kept_for_hidden = link->kept_for_hidden;
            }
        }
    }
    if (status == NAULA_OK) {
        naula_layout_links_release(&model->links);
        model->links = now;
    }
    return status;
}

naula_status sync_follow_done(const char *root, sync_model *model, sync_put_back *put_back, naula_layout_plan *plan,
                              naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < plan->step_count; index++) {
        naula_layout_step *step = &plan->steps[index];
        if (step->kind == NAULA_MOVE_CHECKOUT && layout_path_equal(step->path, put_back->failed_move)) {
            break;
        }
        if (step->kind == NAULA_MOVE_CHECKOUT) {
            status = follow_move(model, step);
        }
        if (status == NAULA_OK && (step->kind == NAULA_MOVE_CHECKOUT || step->kind == NAULA_REMOVE_LINK ||
                                   step->kind == NAULA_REMOVE_FOLDER)) {
            status = take_step(&put_back->done, step);
        }
    }
    return status == NAULA_OK ? read_links_again(root, model, refusal) : status;
}

static int makes_link_at(const naula_layout_plan *plan, const char *path) {
    for (size_t index = 0; index < plan->step_count; index++) {
        const naula_layout_step *step = &plan->steps[index];
        if (step->kind == NAULA_MAKE_LINK && layout_path_equal(step->path, path)) {
            return 1;
        }
    }
    return 0;
}

naula_status sync_add_step(naula_layout_plan *plan, uint32_t kind, const char *path, const char *target,
                           const char *content) {
    naula_layout_step step;
    memset(&step, 0, sizeof step);
    step.size = sizeof step;
    step.kind = kind;
    step.path = naula_memory_duplicate_text(path);
    step.target = target == NULL ? NULL : naula_memory_duplicate_text(target);
    step.content = content == NULL ? NULL : naula_memory_duplicate_text(content);
    int is_whole = step.path != NULL && (target == NULL || step.target != NULL) &&
                   (content == NULL || step.content != NULL);
    naula_status status = is_whole ? take_step(plan, &step) : NAULA_OUT_OF_MEMORY;
    naula_memory_release(step.path);
    naula_memory_release(step.target);
    naula_memory_release(step.content);
    return status;
}

/** The folders a link lay in that went with it, the outer one first, since they were removed from the inner one out. */
static naula_status put_folders_back(const sync_put_back *put_back, const char *link, naula_layout_plan *next) {
    naula_status status = NAULA_OK;
    for (size_t index = put_back->done.step_count; status == NAULA_OK && index > 0; index--) {
        const naula_layout_step *removed = &put_back->done.steps[index - 1];
        if (removed->kind == NAULA_REMOVE_FOLDER && layout_path_strictly_encloses(removed->path, link)) {
            status = sync_add_step(next, NAULA_MAKE_FOLDER, removed->path, NULL, NULL);
        }
    }
    return status;
}

naula_status sync_put_links_back(const sync_put_back *put_back, naula_layout_plan *next) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < put_back->done.step_count; index++) {
        const naula_layout_step *removed = &put_back->done.steps[index];
        if (removed->kind != NAULA_REMOVE_LINK || sync_put_back_reason(put_back, removed->target) == NULL ||
            makes_link_at(next, removed->path)) {
            continue;
        }
        status = put_folders_back(put_back, removed->path, next);
        if (status == NAULA_OK) {
            status = sync_add_step(next, NAULA_MAKE_LINK, removed->path, removed->target, NULL);
        }
    }
    return status;
}

naula_status sync_join_moves(sync_put_back *put_back, naula_layout_plan *plan) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < put_back->done.step_count; index++) {
        naula_layout_step *step = &put_back->done.steps[index];
        status = step->kind == NAULA_MOVE_CHECKOUT ? take_step(plan, step) : NAULA_OK;
    }
    naula_layout_plan_release(&put_back->done);
    return status;
}
