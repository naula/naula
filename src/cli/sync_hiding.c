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
        cli_print_plain_lines_format(stdout, "warning listing-may-hide: %s: %s, so nothing is unlinked or called "
                                     "deleted for missing from the list\n  fix: %s\n",
                                     name, cli_listing_doubt_text(doubt), cli_listing_doubt_fix(doubt));
    }
    int failed = is_first && name == NULL;
    naula_memory_release(name);
    return failed ? NAULA_OUT_OF_MEMORY : status;
}

/** Whether the plan still knows the checkout a link points at: it links or moves it. */
static int plan_knows(const naula_layout_plan *plan, const char *checkout) {
    for (size_t index = 0; index < plan->step_count; index++) {
        const naula_layout_step *step = &plan->steps[index];
        if ((step->kind == NAULA_MAKE_LINK && layout_path_equal(step->target, checkout)) ||
            (step->kind == NAULA_MOVE_CHECKOUT && layout_path_equal(step->path, checkout))) {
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

/** Whether the list holds this very entry of an org's file: what one org's claim came to says nothing of another's. */
static int holds_entry(const naula_home *const *entries, size_t count, const naula_home *entry) {
    for (size_t index = 0; index < count; index++) {
        if (entries[index] == entry) {
            return 1;
        }
    }
    return 0;
}

static int is_hiding(const sync_model *model, const naula_home *account) {
    return holds_account(model->hiding, model->hiding_count, account);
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
 * Whether an account the run found a repo in may still be the org's that lists it as `entry`, although the org does not
 * hold it: nobody told who owns it, or what confirms it may be hidden. A host naming him no owner lets go of it, and so
 * does a repo there naming another org, unless a repo it hides confirmed it.
 */
static int may_still_be_held(const sync_model *model, const naula_home *entry) {
    return holds_entry(model->undecided, model->undecided_count, entry) ||
           (is_hiding(model, entry) && (!holds_entry(model->denied, model->denied_count, entry) ||
                                        a_hidden_repo_confirms(model, entry)));
}

/** The repo the checkout is a clone of, else one of its id. */
static const sync_repo *repo_of(const sync_model *model, const char *checkout) {
    const sync_repo *owner = sync_owner_at(model, checkout);
    if (owner != NULL) {
        return owner;
    }
    for (size_t index = 0; index < model->repo_count; index++) {
        if (sync_is_checkout_of(checkout, &model->repos[index].layout.id)) {
            return &model->repos[index];
        }
    }
    return NULL;
}

/**
 * Whether a listing of one of `accounts`, those of the org a link is in, may hide the repo the checkout is of: the ones
 * its own repo.json states, or any where it states none or cannot be read.
 */
static int may_be_hidden(const sync_model *model, const char *checkout, const naula_home *const *accounts,
                         size_t count) {
    naula_repo_file file;
    int is_read = sync_read_checkout_file(checkout, &file);
    int states_homes = is_read && names_an_account(file.homes, file.home_count);
    int hidden = 0;
    for (size_t index = 0; index < count; index++) {
        int is_stated = !states_homes;
        for (size_t home = 0; states_homes && home < file.home_count; home++) {
            is_stated |= cli_same_account(&file.homes[home], accounts[index]);
        }
        hidden |= is_stated && is_hiding(model, accounts[index]);
    }
    if (is_read) {
        naula_repo_file_release(&file);
    }
    return hidden;
}

/**
 * Whether the repo a checkout is of may belong to the org whose folder it lies in although the plan no longer knows it:
 * one this run found, by the account it is in; one it did not, where a listing may hide it. Only the accounts that org
 * names are asked, so one it no longer lists, or another org's, keeps nothing here.
 */
static int may_belong(const sync_model *model, const char *checkout, const naula_home *const *accounts, size_t count) {
    const sync_repo *repo = repo_of(model, checkout);
    if (repo == NULL) {
        return may_be_hidden(model, checkout, accounts, count);
    }
    for (size_t index = 0; index < count; index++) {
        if (layout_repo_homed_in(&repo->layout, accounts[index]) && may_still_be_held(model, accounts[index])) {
            return 1;
        }
    }
    return 0;
}

/**
 * Whether custody leaves open where the repo the checkout is of belongs. One no listing of this run showed is asked of
 * custody now: its number may answer in an account no org of the root names, or not at all.
 */
static naula_status is_unsettled(cli_context *context, const sync_model *model, const char *checkout, int *unsettled) {
    const sync_repo *repo = repo_of(model, checkout);
    if (repo != NULL) {
        *unsettled = repo->layout.left_code != NULL;
        return NAULA_OK;
    }
    char *reason = NULL;
    naula_status status = sync_why_unsettled(context, model, checkout, &reason);
    *unsettled = reason != NULL;
    if (reason != NULL) {
        cli_print_plain_lines_format(stdout, "left-alone repo-unsettled: %s: custody settles no home for it, so its "
                                     "checkout and its link stay where they are: %s\n", checkout, reason);
    }
    naula_memory_release(reason);
    return status;
}

static naula_status judge_link(cli_context *context, const sync_request *request, const sync_model *model,
                               const naula_org_declaration *const *orgs, const char *checkout, int *keeps) {
    *keeps = 0;
    char *folder = sync_org_folder_of(checkout);
    if (folder == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    const naula_home **accounts = NULL;
    size_t count = 0;
    naula_status status = NAULA_OK;
    int is_released = request->released != NULL && sync_is_below_org_folder(request->root, folder, request->released);
    if (!is_released) {
        status = sync_accounts_of_folder(request->root, folder, model->orgs[0].declaration, orgs, model->org_count - 1,
                                         &accounts, &count);
    }
    *keeps = status == NAULA_OK && count > 0 && may_belong(model, checkout, accounts, count);
    if (status == NAULA_OK && !is_released && !*keeps) {
        status = is_unsettled(context, model, checkout, keeps);
    }
    naula_memory_release(accounts);
    naula_memory_release(folder);
    return status;
}

naula_status sync_keep_hidden_links(cli_context *context, const sync_request *request, sync_model *model,
                                    const naula_layout_plan *plan, size_t *kept) {
    *kept = 0;
    const naula_org_declaration **orgs = naula_memory_allocate(model->org_count * sizeof *orgs);
    if (orgs == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (size_t index = 1; index < model->org_count; index++) {
        orgs[index - 1] = model->orgs[index].declaration;
    }
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < model->links.count; index++) {
        naula_layout_link *link = &model->links.links[index];
        int keeps = 0;
        if (link->made_by_naula && link->target != NULL && plan_takes(plan, link->path) &&
            !plan_knows(plan, link->target)) {
            status = judge_link(context, request, model, orgs, link->target, &keeps);
        }
        if (keeps) {
            link->made_by_naula = 0;
            link->kept_for_hidden = 1;
            (*kept)++;
        }
    }
    naula_memory_release(orgs);
    return status;
}
