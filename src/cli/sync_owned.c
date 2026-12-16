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

static int names_org(const naula_reference *member_of, const naula_id *org) {
    char id[80];
    snprintf(id, sizeof id, "git:%s", org->commit);
    return org->kind == NAULA_ID_GIT && member_of->id != NULL && strcmp(member_of->id, id) == 0;
}

/**
 * Whether ownership has no say over `account`: the declaring repo is homed there, which holds it already, or a repo
 * there declares another org or names one with `memberOf`, whether or not this root holds that org.
 */
static int is_settled_by_its_repos(const sync_model *model, const sync_org *org, const naula_home *account) {
    for (size_t index = 0; index < model->repo_count; index++) {
        const sync_repo *repo = &model->repos[index];
        if (!layout_repo_homed_in(&repo->layout, account)) {
            continue;
        }
        int declares = repo->resolved && repo->resolution.file.org != NULL;
        int is_declaring = naula_id_compare(&repo->layout.id, &org->id) == 0;
        if (is_declaring || declares ||
            (repo->layout.member_of != NULL && !names_org(repo->layout.member_of, &org->id))) {
            return 1;
        }
    }
    return 0;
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
            if (is_settled_by_its_repos(model, org, listed)) {
                continue;
            }
            cli_ownership ownership = CLI_OWNERSHIP_NONE;
            naula_status status =
                cli_extra_account_ownership(context, org->declaration, account, declaring, &ownership);
            if (status == NAULA_OK && ownership == CLI_OWNERSHIP_HELD) {
                status = add_owned(model, org, listed);
            }
            if (status != NAULA_OK) {
                return status;
            }
        }
    }
    return NAULA_OK;
}
