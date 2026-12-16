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

/**
 * What the repos of `account` leave to ownership: nothing where the declaring repo is homed there, which holds it
 * already, or where one speaks for another org, whether or not this root holds that org.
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
            (repo->resolved && cli_names_another_org(&repo->resolution.file, id, declaring_id))) {
            return ACCOUNT_SETTLED;
        }
        claim = repo->resolved && repo->resolution.state == NAULA_STALE ? ACCOUNT_UNREAD : claim;
    }
    return claim;
}

static int may_hide(const sync_model *model, const naula_home *account) {
    for (size_t index = 0; index < model->hiding_count; index++) {
        if (cli_same_account(model->hiding[index], account)) {
            return 1;
        }
    }
    return 0;
}

static naula_status record_unheard(sync_model *model, const sync_org *org, const naula_home *account,
                                   const naula_refusal *why) {
    char *name = cli_account_text(account);
    if (name == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_refusal refusal = cli_fresh_refusal();
    naula_refuse(&refusal, why->code, why->fix, "whether its owner owns the org %s too is unknown: %s",
                 org->declaration->name == NULL ? "listing it" : org->declaration->name, why->detail);
    sync_record_unread(model, "owner-unheard", name, &refusal);
    naula_memory_release(name);
    return NAULA_OK;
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

naula_status sync_gather_owned(cli_context *context, sync_model *model) {
    for (size_t index = 0; index < model->org_count; index++) {
        const sync_org *org = &model->orgs[index];
        const naula_resolution *declaring = declaring_of(model, org);
        for (size_t account = 0; declaring != NULL && account < org->declaration->account_count; account++) {
            const naula_home *listed = &org->declaration->accounts[account];
            account_claim claim = claim_of_its_repos(model, org, listed);
            if (claim == ACCOUNT_SETTLED || may_hide(model, listed)) {
                continue;
            }
            cli_ownership ownership = CLI_OWNERSHIP_NONE;
            naula_refusal why = cli_fresh_refusal();
            naula_status status =
                cli_extra_account_ownership(context, org->declaration, account, declaring, &ownership, &why);
            if (status == NAULA_OK && ownership != CLI_OWNERSHIP_NONE && claim == ACCOUNT_UNREAD) {
                naula_refuse(&why, "home-unheard", NULL, "a repo there answered from the cache alone");
                ownership = CLI_OWNERSHIP_UNHEARD;
            }
            if (status == NAULA_OK && ownership == CLI_OWNERSHIP_UNHEARD) {
                status = record_unheard(model, org, listed, &why);
            } else if (status == NAULA_OK && ownership == CLI_OWNERSHIP_HELD) {
                status = add_owned(model, org, listed);
            }
            if (status != NAULA_OK) {
                return status;
            }
        }
    }
    return NAULA_OK;
}
