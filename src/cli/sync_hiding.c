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

static int is_hiding(const sync_model *model, const naula_home *account) {
    for (size_t index = 0; index < model->hiding_count; index++) {
        if (cli_same_account(model->hiding[index], account)) {
            return 1;
        }
    }
    return 0;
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

/**
 * Whether the repo a checkout is of may be in an account whose listing may hide it: by where this run found it, else by
 * the homes its own repo.json states. A checkout stating none may be in any account.
 */
static int may_be_hidden(const sync_model *model, const char *checkout) {
    for (size_t index = 0; index < model->repo_count; index++) {
        const naula_layout_repo *repo = &model->repos[index].layout;
        if (sync_is_checkout_of(checkout, &repo->id)) {
            return names_a_hiding_account(model, repo->homes, repo->home_count);
        }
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
    for (size_t index = 0; model->hiding_count > 0 && index < model->links.count; index++) {
        naula_layout_link *link = &model->links.links[index];
        if (link->made_by_naula && link->target != NULL && plan_takes(plan, link->path) &&
            !plan_knows(plan, link->target) && !is_released(request, link->path) && may_be_hidden(model, link->target)) {
            link->made_by_naula = 0;
            link->kept_for_hidden = 1;
            kept++;
        }
    }
    return kept;
}
