#include <stdio.h>
#include <string.h>

#include "layout_internal.h"
#include "naula/memory.h"
#include "sync_internal.h"

/** The resolution of the repo declaring `org`: its own, or that of the repo it was found in. */
static const naula_resolution *declaring_of(const sync_model *model, const sync_org *org) {
    for (size_t index = 0; !org->owns_resolution && index < model->repo_count; index++) {
        const sync_repo *repo = &model->repos[index];
        if (repo->resolved && naula_id_compare(&repo->layout.id, &org->id) == 0) {
            return &repo->resolution;
        }
    }
    return org->owns_resolution ? &org->resolution : NULL;
}

typedef enum account_claim { ACCOUNT_FREE, ACCOUNT_SETTLED, ACCOUNT_UNREAD } account_claim;

static int names_the_org(const naula_repo_file *file, const char *declaring_id) {
    return file->member_of != NULL && file->member_of->id != NULL && strcmp(file->member_of->id, declaring_id) == 0;
}

/**
 * What the repos of `account` leave to ownership: nothing where the declaring repo is homed there or one names the org
 * with `memberOf`, which holds it already, or where one speaks for another org, whether or not this root holds that org.
 */
static account_claim claim_of_its_repos(const sync_model *model, const sync_org *org, const naula_home *account) {
    char declaring_id[80];
    snprintf(declaring_id, sizeof declaring_id, "git:%s", org->id.commit);
    account_claim claim = ACCOUNT_FREE;
    for (size_t index = 0; index < model->repo_count; index++) {
        const sync_repo *repo = &model->repos[index];
        char id[80];
        snprintf(id, sizeof id, "git:%s", repo->layout.id.commit);
        if (!layout_repo_homed_in(&repo->layout, account)) {
            continue;
        }
        if (naula_id_compare(&repo->layout.id, &org->id) == 0 ||
            (repo->resolved && (names_the_org(&repo->resolution.file, declaring_id) ||
                                cli_names_another_org(&repo->resolution.file, id, declaring_id)))) {
            return ACCOUNT_SETTLED;
        }
        claim = repo->resolved && repo->resolution.state == NAULA_STALE ? ACCOUNT_UNREAD : claim;
    }
    return claim;
}

static int is_accepted(const naula_layout_accepted *accepted, size_t count, const naula_home *account) {
    for (size_t index = 0; index < count; index++) {
        if (cli_same_account(accepted[index].account, account)) {
            return 1;
        }
    }
    return 0;
}

/** Whether a link naula made leads to a checkout of a repo of `account`, so holding the account keeps it laid out. */
static int is_laid_out(const sync_model *model, const naula_home *account) {
    for (size_t index = 0; index < model->links.count; index++) {
        const naula_layout_link *link = &model->links.links[index];
        for (size_t repo = 0; link->made_by_naula && link->target != NULL && repo < model->repo_count; repo++) {
            const naula_layout_repo *layout = &model->repos[repo].layout;
            if (layout_repo_homed_in(layout, account) && sync_is_checkout_of(link->target, &layout->id)) {
                return 1;
            }
        }
    }
    return 0;
}

/**
 * An owner nobody heard holds the account for no org of this run. It refuses the run only where something of the
 * account is laid out, which would otherwise be taken down for a question nobody answered; a run that only plans takes
 * nothing down.
 */
static naula_status settle_unheard(cli_context *context, const sync_request *request, sync_model *model,
                                   const sync_org *org, const naula_home *account, const naula_refusal *why) {
    const naula_home **grown = naula_memory_reallocate(model->unheard, (model->unheard_count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    model->unheard = grown;
    model->unheard[model->unheard_count++] = account;
    int is_first = 0;
    naula_status status = cli_say_once(context, account, CLI_WARNING_UNHEARD, &is_first);
    char *name = status == NAULA_OK ? cli_account_text(account) : NULL;
    if (name == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    const char *org_name = org->declaration->name == NULL ? "listing it" : org->declaration->name;
    if (!request->plan_only && is_laid_out(model, account)) {
        naula_refusal refusal = cli_fresh_refusal();
        naula_refuse(&refusal, why->code, why->fix, "whether its owner owns the org %s too is unknown: %s", org_name,
                     why->detail);
        sync_record_unread(model, "owner-unheard", name, &refusal);
    } else if (is_first) {
        printf("warning owner-unheard: %s: whether its owner owns the org %s too is unknown, so no org holds it by its "
               "owner this run: %s: %s\n",
               name, org_name, why->code, why->detail);
    }
    naula_memory_release(name);
    return NAULA_OK;
}

/** An account one org's owner question left open is no other org's by ownership either: it may be contested. */
static void drop_unheard(sync_model *model) {
    size_t kept = 0;
    for (size_t index = 0; index < model->owned_count; index++) {
        int is_unheard = 0;
        for (size_t each = 0; each < model->unheard_count; each++) {
            is_unheard |= cli_same_account(model->unheard[each], model->owned[index].account);
        }
        if (!is_unheard) {
            model->owned[kept++] = model->owned[index];
        }
    }
    model->owned_count = kept;
}

static naula_status add_owned(sync_model *model, const sync_org *org, const naula_home *account) {
    naula_layout_owned *grown =
        naula_memory_reallocate(model->owned, (model->owned_count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    model->owned = grown;
    naula_layout_owned *made = &grown[model->owned_count++];
    made->size = sizeof *made;
    made->declaring = &org->id;
    made->account = account;
    return NAULA_OK;
}

static naula_status judge_account(cli_context *context, const sync_request *request, sync_model *model,
                                  const sync_org *org, size_t account, const naula_resolution *declaring) {
    const naula_home *listed = &org->declaration->accounts[account];
    account_claim claim = claim_of_its_repos(model, org, listed);
    if (claim == ACCOUNT_SETTLED) {
        return NAULA_OK;
    }
    cli_ownership ownership = CLI_OWNERSHIP_NONE;
    naula_refusal why = cli_fresh_refusal();
    naula_status status = cli_extra_account_ownership(context, org->declaration, account, declaring, &ownership, &why);
    if (status == NAULA_OK && ownership == CLI_OWNERSHIP_HELD && claim == ACCOUNT_UNREAD) {
        naula_refuse(&why, "home-unheard", NULL, "a repo there answered from the cache alone");
        ownership = CLI_OWNERSHIP_UNHEARD;
    }
    if (status != NAULA_OK || ownership == CLI_OWNERSHIP_NONE) {
        return status;
    }
    return ownership == CLI_OWNERSHIP_HELD ? add_owned(model, org, listed)
                                           : settle_unheard(context, request, model, org, listed, &why);
}

naula_status sync_gather_owned(cli_context *context, const sync_request *request, sync_model *model) {
    naula_layout_accepted *accepted = NULL;
    size_t accepted_count = 0;
    naula_status status = sync_gate_accepted_list(request->gate, &accepted, &accepted_count);
    for (size_t index = 0; status == NAULA_OK && index < model->org_count; index++) {
        const sync_org *org = &model->orgs[index];
        const naula_resolution *declaring =
            index > 0 && sync_is_dropped(request, org->declaration->name) ? NULL : declaring_of(model, org);
        for (size_t account = 0; status == NAULA_OK && declaring != NULL && account < org->declaration->account_count;
             account++) {
            if (!is_accepted(accepted, accepted_count, &org->declaration->accounts[account])) {
                status = judge_account(context, request, model, org, account, declaring);
            }
        }
    }
    naula_memory_release(accepted);
    drop_unheard(model);
    return status;
}
