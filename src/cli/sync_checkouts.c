#include <stdio.h>
#include <string.h>

#include "disk.h"
#include "layout_internal.h"
#include "naula/memory.h"
#include "resolve_internal.h"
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

static int is_at_place(const sync_repo *repo, const naula_place *place) {
    int same = naula_resolver_same_place(&repo->place, NULL, place, NULL);
    for (size_t index = 0; !same && repo->resolved && index < repo->resolution.home_count; index++) {
        same = naula_resolver_same_place(&repo->resolution.homes[index], NULL, place, NULL);
    }
    return same;
}

static int carries(const sync_repo *repo, const naula_id *id) {
    return naula_id_compare(&repo->layout.id, id) == 0;
}

/** The repo of this run the checkout is of, by its own words alone: the places or the remote it keeps. */
static naula_status owner_by_remote(const sync_model *model, const sync_checkout *checkout, size_t *owner) {
    naula_home home;
    char *name = NULL;
    *owner = model->repo_count;
    for (size_t index = 0; index < model->repo_count; index++) {
        if (carries(&model->repos[index], &checkout->id) && sync_is_cloned_from(checkout, &model->repos[index])) {
            *owner = index;
            return NAULA_OK;
        }
    }
    naula_status status = sync_remote_home(checkout->path, &home, &name, NULL);
    for (size_t index = 0; status == NAULA_OK && *owner == model->repo_count && index < model->repo_count; index++) {
        const sync_repo *repo = &model->repos[index];
        naula_home listed = {sizeof listed, NAULA_HOME_PROVIDER, repo->place.provider, repo->place.host,
                             repo->listed_account, NULL, NULL};
        if (repo->listed_name != NULL && carries(repo, &checkout->id) && cli_same_account(&listed, &home) &&
            naula_resolver_equals_ignoring_case(repo->listed_name, name)) {
            *owner = index;
        }
    }
    if (status == NAULA_OK) {
        naula_home_release(&home);
        naula_memory_release(name);
    }
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

static size_t owner_by_place(const sync_model *model, const naula_id *id, const sync_origin *origin) {
    for (size_t index = 0; index < model->repo_count; index++) {
        for (size_t place = 0; place < origin->count; place++) {
            if (carries(&model->repos[index], id) && is_at_place(&model->repos[index], &origin->places[place])) {
                return index;
            }
        }
    }
    return model->repo_count;
}

static int is_carried(const sync_model *model, const naula_id *id) {
    for (size_t index = 0; index < model->repo_count; index++) {
        if (carries(&model->repos[index], id)) {
            return 1;
        }
    }
    return 0;
}

static const char *last_segment(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash == NULL ? path : slash + 1;
}

/** The name naula linked the checkout under, else its folder's. */
static const char *name_of_checkout(const sync_model *model, const sync_checkout *checkout) {
    for (size_t index = 0; index < model->links.count; index++) {
        const naula_layout_link *link = &model->links.links[index];
        if (link->made_by_naula && link->target != NULL && layout_path_equal(link->target, checkout->path)) {
            return last_segment(link->path);
        }
    }
    return last_segment(checkout->path);
}

static naula_status copy_id(const naula_id *from, naula_id *to) {
    char text[80];
    snprintf(text, sizeof text, "git:%s", from->commit);
    memset(to, 0, sizeof *to);
    to->size = sizeof *to;
    return naula_id_parse(text, strlen(text), to, NULL);
}

/** Adds the repo the checkout is of and no listing showed, left as it is for `reason`, which it takes over. */
static naula_status add_unlisted(sync_model *model, const sync_checkout *checkout, char *reason, size_t *owner) {
    sync_repo *repo = sync_model_add_repo(model);
    if (repo == NULL) {
        naula_memory_release(reason);
        return NAULA_OUT_OF_MEMORY;
    }
    *owner = model->repo_count - 1;
    repo->unsettled = reason;
    repo->layout.name = naula_memory_duplicate_text(name_of_checkout(model, checkout));
    naula_status status = repo->layout.name == NULL ? NAULA_OUT_OF_MEMORY : copy_id(&checkout->id, &repo->layout.id);
    return status == NAULA_OK ? sync_leave(repo, "repo-unsettled",
                                           cli_format("no repo this run lays out takes it, so it stays as it is, and a "
                                                      "link to it: %s",
                                                      repo->unsettled))
                              : status;
}

static naula_status take_checkout(sync_repo *repo, const sync_checkout *checkout) {
    repo->layout.current_path = naula_memory_duplicate_text(checkout->path);
    return repo->layout.current_path == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static int has_its_own(const sync_model *model, size_t index) {
    for (size_t checkout = 0; checkout < model->checkout_count; checkout++) {
        if (model->checkouts[checkout].owner == index) {
            return 1;
        }
    }
    return 0;
}

/** The repo's own checkout, the one where naula keeps it before any other; NULL where it has none. */
static const sync_checkout *own_checkout(const sync_model *model, size_t index) {
    const sync_checkout *own = NULL;
    for (size_t each = 0; each < model->checkout_count; each++) {
        const sync_checkout *checkout = &model->checkouts[each];
        if (checkout->owner == index && (own == NULL || (!sync_is_checkout_of(own->path, &own->id) &&
                                                         sync_is_checkout_of(checkout->path, &checkout->id)))) {
            own = checkout;
        }
    }
    return own;
}

/**
 * The checkout of the repo at `owner` holds its id for the whole run: no other repo of it, listed or copied, may take it,
 * move it or link over it, so each without a checkout of its own is left as it is and named.
 */
static naula_status hold_the_id(sync_model *model, size_t owner) {
    sync_repo *held = &model->repos[owner];
    const sync_checkout *checkout = own_checkout(model, owner);
    if (checkout == NULL) {
        return NAULA_OK;
    }
    naula_status status = held->layout.current_path == NULL ? take_checkout(held, checkout) : NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < model->repo_count; index++) {
        sync_repo *repo = &model->repos[index];
        if (index == owner || repo->layout.left_code != NULL || !carries(repo, &checkout->id) ||
            has_its_own(model, index)) {
            continue;
        }
        char *place = naula_place_text(&repo->place);
        status = sync_leave(repo, "id-held",
                            cli_format("%s carries the id of the checkout at %s, which is a clone of another repo or of "
                                       "one that is not settled, so it gets neither that checkout nor a link",
                                       place == NULL ? "it" : place, checkout->path));
        naula_memory_release(place);
    }
    for (size_t index = 0; index < model->copy_count; index++) {
        if (naula_id_compare(&model->copies[index].id, &checkout->id) == 0) {
            model->copies[index].yields_its_link = 1;
        }
    }
    return status;
}

/** Finds whose the checkout is among the repos of its id, or the reason why none of them may take it. */
static naula_status find_owner(cli_context *context, const sync_model *model, const sync_checkout *checkout,
                               size_t *owner, char **reason) {
    *reason = NULL;
    naula_status status = owner_by_remote(model, checkout, owner);
    if (status != NAULA_OK || *owner < model->repo_count) {
        return status;
    }
    sync_origin origin;
    status = sync_origin_of(context, checkout->path, &checkout->id, &origin);
    if (status == NAULA_OK) {
        *owner = owner_by_place(model, &checkout->id, &origin);
    }
    if (status == NAULA_OK && *owner == model->repo_count) {
        status = sync_why_not_yours(context, model, checkout, &origin, reason);
    }
    sync_origin_release(&origin);
    return status;
}

/** The unsettled repo of the id among the first `listed` repos, SYNC_NO_OWNER where there is none. */
static size_t unsettled_of(const sync_model *model, const naula_id *id, size_t listed) {
    for (size_t index = 0; index < listed; index++) {
        if (model->repos[index].unsettled != NULL && carries(&model->repos[index], id)) {
            return index;
        }
    }
    return SYNC_NO_OWNER;
}

/**
 * Finds the repo the checkout is of, adding one for a checkout of no repo of the run. One that says nothing of it may be
 * the unsettled repo's of its id, where one of the `listed` repos the hosts showed is.
 */
static naula_status settle_owner(cli_context *context, sync_model *model, sync_checkout *checkout, size_t listed) {
    if (checkout->id.kind != NAULA_ID_GIT || !is_carried(model, &checkout->id)) {
        return NAULA_OK;
    }
    size_t owner = model->repo_count;
    char *reason = NULL;
    naula_status status = find_owner(context, model, checkout, &owner, &reason);
    if (status != NAULA_OK) {
        naula_memory_release(reason);
        return status;
    }
    if (reason != NULL) {
        status = add_unlisted(model, checkout, reason, &owner);
    } else if (owner == model->repo_count) {
        owner = unsettled_of(model, &checkout->id, listed);
    }
    checkout->owner = owner;
    return status;
}

static int is_settled_elsewhere(const sync_model *model, size_t index) {
    for (size_t other = 0; other < model->repo_count; other++) {
        const sync_repo *repo = &model->repos[other];
        if (other != index && !repo->unjudged && repo->layout.left_code == NULL &&
            carries(repo, &model->repos[index].layout.id)) {
            return 1;
        }
    }
    return 0;
}

naula_status sync_settle_checkouts(cli_context *context, sync_model *model) {
    naula_status status = NAULA_OK;
    size_t listed = model->repo_count;
    for (size_t index = 0; status == NAULA_OK && index < model->checkout_count; index++) {
        status = settle_owner(context, model, &model->checkouts[index], listed);
    }
    for (size_t index = 0; status == NAULA_OK && index < model->repo_count; index++) {
        if (model->repos[index].unsettled != NULL) {
            status = hold_the_id(model, index);
        }
    }
    for (size_t index = 0; status == NAULA_OK && index < model->repo_count;) {
        const sync_repo *repo = &model->repos[index];
        if (repo->unsettled != NULL && repo->layout.current_path == NULL && is_settled_elsewhere(model, index)) {
            status = sync_model_yield_repo(model, index);
        } else {
            index++;
        }
    }
    return status;
}

int sync_shares_its_id(const sync_model *model, size_t index) {
    for (size_t other = 0; other < model->repo_count; other++) {
        if (other != index && carries(&model->repos[other], &model->repos[index].layout.id)) {
            return 1;
        }
    }
    return 0;
}

/** Whether the checkout is the repo's own, or may be its, since nothing says whose it is. */
static int may_take(const sync_model *model, size_t index, const sync_checkout *checkout) {
    return checkout->owner == index ||
           (checkout->owner == SYNC_NO_OWNER && carries(&model->repos[index], &checkout->id));
}

static char *name_the_clones(const sync_model *model, size_t repo) {
    char *named = naula_memory_duplicate_text("");
    for (size_t index = 0; named != NULL && index < model->checkout_count; index++) {
        if (may_take(model, repo, &model->checkouts[index])) {
            char *longer = cli_format("%s%s%s", named, named[0] == '\0' ? "" : ", ", model->checkouts[index].path);
            naula_memory_release(named);
            named = longer;
        }
    }
    return named;
}

static naula_status leave_several(sync_model *model, size_t index) {
    char *named = name_the_clones(model, index);
    if (named == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    char *why = cli_format("the root holds more than one clone of it and none where naula keeps it, so all stay as they "
                           "are: %s; move all but one out of the root, then run again",
                           named);
    naula_memory_release(named);
    return sync_leave(&model->repos[index], "several-clones", why);
}

/**
 * The checkout of the repo: the one where naula keeps it, else the only one there is. Where other repos carry its id, one
 * that says nothing of whose it is may be theirs, so a repo with a checkout of its own leaves it alone.
 */
static naula_status place_checkout(sync_model *model, size_t index) {
    const sync_checkout *chosen = NULL;
    size_t count = 0;
    int is_in_place = 0;
    int takes_its_own_alone = sync_shares_its_id(model, index) && has_its_own(model, index);
    for (size_t each = 0; each < model->checkout_count; each++) {
        const sync_checkout *checkout = &model->checkouts[each];
        if (!may_take(model, index, checkout) || (takes_its_own_alone && checkout->owner != index)) {
            continue;
        }
        int is_kept_here = sync_is_checkout_of(checkout->path, &checkout->id);
        chosen = chosen == NULL || (is_kept_here && !is_in_place) ? checkout : chosen;
        is_in_place |= is_kept_here;
        count++;
    }
    if (count > 1 && !is_in_place) {
        return leave_several(model, index);
    }
    return chosen == NULL ? NAULA_OK : take_checkout(&model->repos[index], chosen);
}

naula_status sync_place_checkouts(sync_model *model) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < model->repo_count; index++) {
        const naula_layout_repo *repo = &model->repos[index].layout;
        if (repo->current_path == NULL && repo->left_code == NULL) {
            status = place_checkout(model, index);
        }
    }
    return status;
}

static naula_status add_passed(sync_model *model, const char *path, char *why, const char *code) {
    sync_passed *grown = why == NULL ? NULL
                                     : naula_memory_reallocate(model->passed, (model->passed_count + 1) * sizeof *grown);
    model->passed = grown == NULL ? model->passed : grown;
    char *copy = grown == NULL ? NULL : naula_memory_duplicate_text(path);
    if (copy == NULL) {
        naula_memory_release(why);
        return NAULA_OUT_OF_MEMORY;
    }
    model->passed[model->passed_count].path = copy;
    model->passed[model->passed_count].code = code;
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
        char *what = describe_passed(git_folder);
        status = add_passed(model, path,
                            what == NULL ? NULL
                                         : cli_format("%s, so it is no checkout of naula's and stays as it is", what),
                            "passed-over");
        naula_memory_release(what);
    }
    naula_memory_release(git_folder);
    return status;
}

static void say_second_clone(const sync_model *model, const sync_checkout *checkout) {
    const naula_layout_repo *first = NULL;
    for (size_t index = 0; index < model->repo_count; index++) {
        const naula_layout_repo *repo = &model->repos[index].layout;
        if (repo->current_path != NULL && layout_path_equal(repo->current_path, checkout->path)) {
            return;
        }
        if (first == NULL && repo->left_code == NULL && repo->current_path != NULL && may_take(model, index, checkout)) {
            first = repo;
        }
    }
    if (first != NULL) {
        cli_print_plain_lines_format(stdout, "note second-clone: %s: another clone of %s, whose checkout is %s, so it "
                                     "stays as it is\n",
                                     checkout->path, first->name == NULL ? first->id.commit : first->name,
                                     first->current_path);
    }
}

void sync_say_passed_over(const sync_model *model) {
    for (size_t index = 0; index < model->passed_count; index++) {
        cli_print_plain_lines_format(stdout, "note %s: %s: %s\n",
                                     model->passed[index].code, model->passed[index].path, model->passed[index].why);
    }
    for (size_t index = 0; index < model->checkout_count; index++) {
        say_second_clone(model, &model->checkouts[index]);
    }
}

/** The folders elsewhere in the root whose `.git` is a file, as the scan passed over them. */
static naula_status passed_folders(const sync_model *model, cli_paths *folders) {
    naula_status status = NAULA_OK;
    memset(folders, 0, sizeof *folders);
    for (size_t index = 0; status == NAULA_OK && index < model->passed_count; index++) {
        status = cli_paths_add(folders, model->passed[index].path);
    }
    return status;
}

/** Keeps the records the move needs corrected first, and names the worktrees nobody can mend since nobody finds them. */
static naula_status take_judgement(sync_model *model, const cli_move_judgement *judgement) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < judgement->stale_records.count; index++) {
        status = cli_paths_add(&model->stale_records, judgement->stale_records.items[index]);
        status = status == NAULA_OK ? cli_paths_add(&model->true_folders, judgement->true_folders.items[index]) : status;
    }
    for (size_t index = 0; status == NAULA_OK && index < judgement->away.count; index++) {
        status = add_passed(model, judgement->away.items[index],
                            naula_memory_duplicate_text(judgement->away_advice.items[index]), "worktree-not-found");
    }
    return status;
}

/** Judges the move of a clone once a run; `why` is why it stays, for the caller to release. */
static naula_status judge_move(sync_model *model, const sync_put_back *put_back, const naula_layout_step *move,
                               char **why) {
    const char *path = move->path;
    *why = NULL;
    const char *reason = sync_put_back_reason(put_back, path);
    if (reason != NULL) {
        *why = naula_memory_duplicate_text(reason);
        return *why == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    for (size_t index = 0; index < model->movable.count; index++) {
        if (layout_path_equal(model->movable.items[index], path)) {
            return NAULA_OK;
        }
    }
    cli_paths passed;
    cli_move_judgement judgement;
    memset(&judgement, 0, sizeof judgement);
    naula_status status = passed_folders(model, &passed);
    if (status == NAULA_OK) {
        status = cli_worktrees_judge_move(path, move->target, &passed, &judgement);
    }
    if (status == NAULA_OK && judgement.why != NULL) {
        *why = judgement.why;
        judgement.why = NULL;
    } else if (status == NAULA_OK) {
        status = take_judgement(model, &judgement);
        status = status == NAULA_OK ? cli_paths_add(&model->movable, path) : status;
    }
    cli_move_judgement_release(&judgement);
    cli_paths_release(&passed);
    return status;
}

naula_status sync_correct_records(sync_model *model, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < model->stale_records.count; index++) {
        status = cli_worktrees_correct(model->stale_records.items[index], model->true_folders.items[index], refusal);
    }
    cli_paths_release(&model->stale_records);
    cli_paths_release(&model->true_folders);
    return status;
}

const sync_repo *sync_owner_at(const sync_model *model, const char *path) {
    for (size_t index = 0; index < model->checkout_count; index++) {
        const sync_checkout *checkout = &model->checkouts[index];
        if (checkout->owner < model->repo_count && layout_path_equal(checkout->path, path)) {
            return &model->repos[checkout->owner];
        }
    }
    return NULL;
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

naula_status sync_leave_unmovable(sync_model *model, const sync_put_back *put_back, const naula_layout_plan *plan,
                                  size_t *left) {
    *left = 0;
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < plan->step_count; index++) {
        const naula_layout_step *step = &plan->steps[index];
        sync_repo *repo = step->kind == NAULA_MOVE_CHECKOUT ? repo_at(model, step->path) : NULL;
        char *why = NULL;
        if (repo == NULL) {
            continue;
        }
        status = judge_move(model, put_back, step, &why);
        if (status == NAULA_OK && why != NULL) {
            status = sync_leave(repo, "worktree-in-the-way",
                                cli_format("it is not moved to %s: %s", step->target, why));
            (*left)++;
        }
        naula_memory_release(why);
    }
    return status;
}

/** Whether a step of the plan moves away what stands at `path`. */
static int is_vacated(const naula_layout_plan *plan, const char *path) {
    for (size_t index = 0; index < plan->step_count; index++) {
        const naula_layout_step *step = &plan->steps[index];
        if (step->kind == NAULA_MOVE_CHECKOUT && layout_path_equal(step->path, path)) {
            return 1;
        }
    }
    return 0;
}

/**
 * An org's rules imported through a link that is not made would be whatever stands in its place, so the import goes
 * through the checkout instead.
 */
static naula_status import_past_link(naula_layout_plan *plan, const char *root, const char *link, const char *checkout) {
    for (size_t index = 0; index < plan->step_count; index++) {
        naula_layout_step *step = &plan->steps[index];
        const char *name = step->kind == NAULA_WRITE_FILE ? last_segment(step->path) : "";
        if (strcmp(name, "CLAUDE.md") != 0 || step->content == NULL || step->content[0] != '@') {
            continue;
        }
        char *folder = cli_format("%.*s", (int)(name - step->path - 1), step->path);
        char *imported = folder == NULL ? NULL : layout_imported(folder, step->content);
        int is_through = folder != NULL && imported != NULL && layout_path_encloses(link, imported);
        char *past = is_through ? cli_format("%s%s", checkout, imported + strlen(link)) : NULL;
        char *content = past == NULL ? NULL : layout_import_line(root, folder, past);
        int failed = folder == NULL || imported == NULL || (is_through && content == NULL);
        naula_memory_release(past);
        naula_memory_release(imported);
        naula_memory_release(folder);
        if (failed) {
            return NAULA_OUT_OF_MEMORY;
        }
        if (content != NULL) {
            naula_memory_release(step->content);
            step->content = content;
        }
    }
    return NAULA_OK;
}

void sync_drop_step(naula_layout_plan *plan, size_t index) {
    naula_layout_step *step = &plan->steps[index];
    naula_memory_release(step->path);
    naula_memory_release(step->target);
    naula_memory_release(step->content);
    memmove(step, step + 1, (plan->step_count - index - 1) * sizeof *step);
    plan->step_count--;
}

/** Whether something the plan makes or moves goes to `path` or below it, or a link of it goes above. */
static int is_needed(const naula_layout_plan *plan, const char *path) {
    for (size_t index = 0; index < plan->step_count; index++) {
        const naula_layout_step *step = &plan->steps[index];
        int is_made = step->kind == NAULA_MAKE_FOLDER || step->kind == NAULA_MAKE_LINK || step->kind == NAULA_WRITE_FILE;
        const char *place = step->kind == NAULA_MOVE_CHECKOUT ? step->target : is_made ? step->path : NULL;
        if (place != NULL && (layout_path_encloses(path, place) ||
                              (step->kind == NAULA_MAKE_LINK && layout_path_encloses(place, path)))) {
            return 1;
        }
    }
    return 0;
}

static void keep_folders_over(naula_layout_plan *plan, const char *path) {
    for (size_t index = plan->step_count; index > 0; index--) {
        const naula_layout_step *step = &plan->steps[index - 1];
        if (step->kind == NAULA_REMOVE_FOLDER && layout_path_encloses(step->path, path)) {
            sync_drop_step(plan, index - 1);
        }
    }
}

static naula_status keep_links_to(naula_layout_plan *plan, const char *checkout) {
    for (size_t index = 0; index < plan->step_count;) {
        const naula_layout_step *step = &plan->steps[index];
        if (step->kind != NAULA_REMOVE_LINK || step->target == NULL || !layout_path_equal(step->target, checkout) ||
            is_needed(plan, step->path)) {
            index++;
            continue;
        }
        char *path = naula_memory_duplicate_text(step->path);
        if (path == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        sync_drop_step(plan, index);
        keep_folders_over(plan, path);
        naula_memory_release(path);
        index = 0;
    }
    return NAULA_OK;
}

static naula_status leave_out_link(naula_layout_step *step) {
    char *content = cli_format("a file or folder naula did not make stands there, so no link to %s is made; move it "
                               "away, then run again",
                               step->target);
    if (content == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_memory_release(step->target);
    naula_memory_release(step->content);
    step->target = NULL;
    step->content = content;
    step->kind = NAULA_REPORT;
    snprintf(step->code, sizeof step->code, "path-occupied");
    return NAULA_OK;
}

/** A folder the plan takes everything out of makes way for the link that goes there; any other keeps its place. */
static naula_status weigh_folder_at_link(const char *root, naula_layout_plan *plan, size_t *index,
                                         cli_paths *without_link) {
    naula_layout_step *step = &plan->steps[*index];
    int leaves = 0;
    naula_status status = sync_is_taken_from(plan, step->path) ? sync_all_leaves(plan, step->path, &leaves) : NAULA_OK;
    if (status == NAULA_OK && leaves) {
        return sync_remove_left(plan, step->path, index);
    }
    status = status == NAULA_OK ? import_past_link(plan, root, step->path, step->target) : status;
    status = status == NAULA_OK ? cli_paths_add(without_link, step->target) : status;
    return status == NAULA_OK ? leave_out_link(step) : status;
}

static naula_status weigh_steps(const char *root, naula_layout_plan *plan, cli_paths *without_link,
                                naula_refusal *refusal) {
    for (size_t index = 0; index < plan->step_count; index++) {
        naula_layout_step *step = &plan->steps[index];
        disk_kind kind = DISK_MISSING;
        unsigned long error = 0;
        if (step->kind != NAULA_MAKE_FOLDER && step->kind != NAULA_MAKE_LINK) {
            continue;
        }
        naula_status status = disk_kind_of(step->path, &kind, &error);
        if (status != NAULA_OK && status != NAULA_OUT_OF_MEMORY) {
            continue;
        }
        if (status == NAULA_OK && step->kind == NAULA_MAKE_FOLDER && kind == DISK_FILE) {
            naula_refuse(refusal, "path-occupied", "move that file away, then run again",
                         "%s is a file, where a folder of the layout goes", step->path);
            status = NAULA_REFUSED;
        } else if (status == NAULA_OK && step->kind == NAULA_MAKE_LINK && kind == DISK_FOLDER &&
                   !is_vacated(plan, step->path)) {
            status = weigh_folder_at_link(root, plan, &index, without_link);
        } else if (status == NAULA_OK && step->kind == NAULA_MAKE_LINK && kind == DISK_FILE) {
            status = import_past_link(plan, root, step->path, step->target);
            status = status == NAULA_OK ? cli_paths_add(without_link, step->target) : status;
            status = status == NAULA_OK ? leave_out_link(step) : status;
        }
        if (status != NAULA_OK) {
            return status;
        }
    }
    return NAULA_OK;
}

naula_status sync_weigh_the_disk(const char *root, naula_layout_plan *plan, naula_refusal *refusal) {
    cli_paths without_link = {NULL, 0};
    naula_status status = weigh_steps(root, plan, &without_link, refusal);
    for (size_t index = 0; status == NAULA_OK && index < without_link.count; index++) {
        status = keep_links_to(plan, without_link.items[index]);
    }
    cli_paths_release(&without_link);
    return status;
}
