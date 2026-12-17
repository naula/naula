#include <stdio.h>
#include <string.h>

#include "layout_internal.h"
#include "naula/memory.h"
#include "sync_internal.h"

naula_status sync_note_hiding(cli_context *context, sync_model *model, const naula_home *account) {
    cli_listing_doubt doubt = CLI_LISTING_WHOLE;
    naula_refusal unheard = cli_fresh_refusal();
    naula_status status = cli_listing_doubt_of(context, account, &doubt, &unheard);
    if (status != NAULA_OK || doubt == CLI_LISTING_WHOLE) {
        return status;
    }
    const naula_home **grown = naula_memory_reallocate(model->hiding, (model->hiding_count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    model->hiding = grown;
    model->hiding[model->hiding_count++] = account;
    int is_first = 0;
    status = cli_say_once(context, account, CLI_WARNING_HIDING, &is_first);
    char *name = status == NAULA_OK && is_first ? cli_account_text(account) : NULL;
    if (name != NULL) {
        printf("warning listing-may-hide: %s: %s, so nothing is unlinked or called deleted for missing from the list\n"
               "  fix: %s\n",
               name, cli_listing_doubt_text(doubt), cli_listing_doubt_fix(doubt));
    }
    int failed = is_first && name == NULL;
    naula_memory_release(name);
    return failed ? NAULA_OUT_OF_MEMORY : status;
}

/** Whether a folder below the root on the way to `path` is the org's a release leaves out, whose links are to go. */
static int is_released(const sync_request *request, const char *path) {
    const char *released = request->released;
    const char *below = layout_below_root(request->root, path);
    for (const char *at = below; released != NULL && at != NULL && *at != '\0';) {
        size_t length = strcspn(at, "/\\");
        char folder[256];
        if (at[length] != '\0' && length < sizeof folder) {
            memcpy(folder, at, length);
            folder[length] = '\0';
            if (layout_same_name(folder, released)) {
                return 1;
            }
        }
        at += length + (at[length] != '\0');
    }
    return 0;
}

/** Whether the plan still knows the checkout a link points at: it links, moves or removes it. */
static int plan_knows(const naula_layout_plan *plan, const char *checkout) {
    for (size_t index = 0; index < plan->step_count; index++) {
        const naula_layout_step *step = &plan->steps[index];
        if ((step->kind == NAULA_MAKE_LINK && layout_path_equal(step->target, checkout)) ||
            ((step->kind == NAULA_MOVE_CHECKOUT || step->kind == NAULA_REMOVE_CLONE) &&
             layout_path_equal(step->path, checkout))) {
            return 1;
        }
    }
    return 0;
}

static int plan_takes(const naula_layout_plan *plan, const char *link) {
    for (size_t index = 0; index < plan->step_count; index++) {
        const naula_layout_step *step = &plan->steps[index];
        if ((step->kind == NAULA_REMOVE_LINK || step->kind == NAULA_MAKE_LINK) && layout_path_equal(step->path, link)) {
            return 1;
        }
    }
    return 0;
}

static int holds_account(const naula_home *const *accounts, size_t count, const naula_home *account) {
    for (size_t index = 0; index < count; index++) {
        if (cli_same_account(accounts[index], account)) {
            return 1;
        }
    }
    return 0;
}

static int is_hiding(const sync_model *model, const naula_home *account) {
    return holds_account(model->hiding, model->hiding_count, account);
}

static int names_a_hiding_account(const sync_model *model, const naula_home *homes, size_t count) {
    for (size_t index = 0; index < count; index++) {
        if (is_hiding(model, &homes[index])) {
            return 1;
        }
    }
    return 0;
}

static int names_an_account(const naula_home *homes, size_t count) {
    for (size_t index = 0; index < count; index++) {
        if (homes[index].kind == NAULA_HOME_PROVIDER) {
            return 1;
        }
    }
    return 0;
}

/** Whether a checkout of a repo no listing showed states a home in `account` and names an org with `memberOf`. */
static int a_hidden_repo_confirms(const sync_model *model, const naula_home *account) {
    int confirms = 0;
    for (size_t index = 0; !confirms && index < model->checkout_count; index++) {
        naula_repo_file file;
        if (sync_model_holds(model, &model->checkouts[index].id) ||
            !sync_read_checkout_file(model->checkouts[index].path, &file)) {
            continue;
        }
        for (size_t home = 0; file.member_of != NULL && home < file.home_count; home++) {
            confirms |= cli_same_account(&file.homes[home], account);
        }
        naula_repo_file_release(&file);
    }
    return confirms;
}

/**
 * Whether an account the run found a repo in may still be the org's although no org holds it: nobody told who owns it,
 * or what confirms it may be hidden. A host naming him no owner lets go of it, unless a repo it hides confirmed it.
 */
static int may_still_be_held(const sync_model *model, const naula_home *account) {
    return holds_account(model->undecided, model->undecided_count, account) ||
           (is_hiding(model, account) && (!holds_account(model->denied, model->denied_count, account) ||
                                          a_hidden_repo_confirms(model, account)));
}

/**
 * Whether the repo a checkout is of may belong to the layout although the plan no longer knows it: one this run found, by
 * the account it is in; one it did not, where a listing of a home its own repo.json states may hide it. A checkout
 * stating none may be in any account.
 */
static int may_belong(const sync_model *model, const char *checkout) {
    for (size_t index = 0; index < model->repo_count; index++) {
        const naula_layout_repo *repo = &model->repos[index].layout;
        int may = 0;
        if (!sync_is_checkout_of(checkout, &repo->id)) {
            continue;
        }
        for (size_t home = 0; home < repo->home_count; home++) {
            may |= may_still_be_held(model, &repo->homes[home]);
        }
        return may;
    }
    if (model->hiding_count == 0) {
        return 0;
    }
    naula_repo_file file;
    if (!sync_read_checkout_file(checkout, &file)) {
        return 1;
    }
    int hidden = !names_an_account(file.homes, file.home_count) ||
                 names_a_hiding_account(model, file.homes, file.home_count);
    naula_repo_file_release(&file);
    return hidden;
}

size_t sync_keep_hidden_links(const sync_request *request, sync_model *model, const naula_layout_plan *plan) {
    size_t kept = 0;
    for (size_t index = 0; index < model->links.count; index++) {
        naula_layout_link *link = &model->links.links[index];
        if (link->made_by_naula && link->target != NULL && plan_takes(plan, link->path) &&
            !plan_knows(plan, link->target) && !is_released(request, link->path) && may_belong(model, link->target)) {
            link->made_by_naula = 0;
            link->kept_for_hidden = 1;
            kept++;
        }
    }
    return kept;
}
