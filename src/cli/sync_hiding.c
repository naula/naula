#include <stdio.h>
#include <string.h>

#include "layout_internal.h"
#include "naula/memory.h"
#include "sync_internal.h"

naula_status sync_note_hiding(cli_context *context, sync_model *model, const naula_home *account) {
    int may_hide = 0;
    naula_status status = cli_listing_may_hide(context, account, &may_hide);
    if (status != NAULA_OK || !may_hide) {
        return status;
    }
    const naula_home **grown = naula_memory_reallocate(model->hiding, (model->hiding_count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    model->hiding = grown;
    model->hiding[model->hiding_count++] = account;
    return NAULA_OK;
}

naula_status sync_warn_of_hiding(cli_context *context, const sync_model *model) {
    for (size_t index = 0; !context->hiding_said && index < model->hiding_count; index++) {
        const naula_home *account = model->hiding[index];
        int anonymous = cli_credentials_token(context->credentials, account->provider, account->host) == NULL;
        char *name = cli_account_text(account);
        if (name == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        printf("warning listing-may-hide: %s: %s, so nothing is unlinked or called deleted for missing from the list\n"
               "  fix: %s\n",
               name,
               anonymous ? "it was listed with no credential, which shows no private repo"
                         : "the credential in use does not say it sees every repo there",
               anonymous ? "give git a credential for the host"
                         : "use a credential that sees every repo of the account, on GitHub a classic token with the "
                           "repo scope");
        naula_memory_release(name);
    }
    context->hiding_said = context->hiding_said || model->hiding_count > 0;
    return NAULA_OK;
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

size_t sync_keep_hidden_links(const sync_request *request, sync_model *model, const naula_layout_plan *plan) {
    size_t kept = 0;
    for (size_t index = 0; model->hiding_count > 0 && index < model->links.count; index++) {
        naula_layout_link *link = &model->links.links[index];
        if (link->made_by_naula && link->target != NULL && plan_takes(plan, link->path) &&
            !plan_knows(plan, link->target) && !is_released(request, link->path)) {
            link->made_by_naula = 0;
            kept++;
        }
    }
    return kept;
}
