#include <stdio.h>
#include <string.h>

#include "layout_internal.h"
#include "naula/memory.h"
#include "resolve_internal.h"
#include "sync_internal.h"

static const char UNHEARD_FIX[] = "run naula sync again once its host answers";
static const char VERDICT_FIX[] = "run naula sync again, and if it stays so, naula resolve with its id and --at, "
                                  "which says what each home answers";

static const naula_verdict *verdict_on(const naula_resolution *resolution, const naula_place *place) {
    for (size_t index = 0; index < resolution->verdict_count; index++) {
        const naula_verdict *verdict = &resolution->verdicts[index];
        if (naula_resolver_same_place(&verdict->home, NULL, place, NULL)) {
            return verdict;
        }
    }
    return NULL;
}

static int is_unheard(const naula_verdict *verdict) {
    return verdict->spent || strcmp(verdict->code, "home-unheard") == 0;
}

/** Whether custody said what the home is: an admitted one it heard, a copy of another repo, or one that is gone. */
static int is_settled(const naula_verdict *verdict) {
    return (verdict->admitted && !is_unheard(verdict)) || cli_is_copy(verdict) ||
           strcmp(verdict->code, "dead-skipped") == 0;
}

/** What custody left open about the home and what settles it; NULL only when memory ran out. */
static char *reason_of(const naula_verdict *verdict) {
    if (verdict == NULL) {
        return cli_format("no home of it was confirmed; to settle it, %s", VERDICT_FIX);
    }
    const char *fix = is_unheard(verdict)                             ? UNHEARD_FIX
                      : strcmp(verdict->code, "number-changed") == 0 ? NAULA_MOVED_BY_HAND_FIX
                                                                     : VERDICT_FIX;
    return cli_format("%s: %s; to settle it, %s", verdict->code, verdict->detail, fix);
}

static int names_account(const naula_org_declaration *org, const naula_home *account) {
    for (size_t index = 0; index < org->account_count; index++) {
        if (cli_same_account(&org->accounts[index], account)) {
            return 1;
        }
    }
    for (size_t suborg = 0; suborg < org->suborg_count; suborg++) {
        if (names_account(&org->suborgs[suborg], account)) {
            return 1;
        }
    }
    return 0;
}

/** Whether a home custody admits is in an account an org of the root names, so the layout can tell where it goes. */
static int has_a_home_in_an_org(const sync_model *model, const naula_layout_repo *repo) {
    for (size_t home = 0; home < repo->home_count; home++) {
        for (size_t org = 0; org < model->org_count; org++) {
            if (model->orgs[org].declaration != NULL &&
                names_account(model->orgs[org].declaration, &repo->homes[home])) {
                return 1;
            }
        }
    }
    return 0;
}

/**
 * Whether other repos keep their place through this one: those of the org it declares, and those of the account its
 * `memberOf` confirms, which a repo known to have changed account speaks for no more.
 */
static int others_rest_on(const sync_repo *repo, const naula_verdict *verdict) {
    int has_moved = verdict != NULL && strcmp(verdict->code, "number-changed") == 0;
    return repo->declares_an_org || (repo->names_an_org && !has_moved);
}

static void record_unread(sync_model *model, const sync_repo *repo, const naula_verdict *verdict) {
    naula_refusal refusal = cli_fresh_refusal();
    naula_refuse(&refusal, verdict == NULL ? "unverifiable" : verdict->code, NULL,
                 "an org of this root rests on its repo.json, and %s", repo->unsettled);
    char *place = naula_place_text(&repo->place);
    sync_record_unread(model, "unconfirmed", place == NULL ? "(home)" : place, &refusal);
    naula_memory_release(place);
}

naula_status sync_judge_unsettled(sync_model *model) {
    for (size_t index = 0; index < model->repo_count; index++) {
        sync_repo *repo = &model->repos[index];
        if (!repo->resolved || has_a_home_in_an_org(model, &repo->layout)) {
            continue;
        }
        const naula_verdict *verdict = verdict_on(&repo->resolution, &repo->place);
        if (repo->layout.home_count > 0 && (verdict == NULL || is_settled(verdict))) {
            continue;
        }
        repo->unsettled = reason_of(verdict);
        if (repo->unsettled == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        if (sync_leave_unsettled(repo) != NAULA_OK) {
            return NAULA_OUT_OF_MEMORY;
        }
        if (others_rest_on(repo, verdict)) {
            record_unread(model, repo, verdict);
        }
    }
    return NAULA_OK;
}

typedef struct kept_places {
    naula_place *items;
    size_t count;
    naula_status status;
} kept_places;

static void keep_place(void *opaque, const naula_place *place) {
    kept_places *kept = opaque;
    if (place == NULL || kept->status != NAULA_OK) {
        return;
    }
    naula_place *grown = naula_memory_reallocate(kept->items, (kept->count + 1) * sizeof *grown);
    if (grown == NULL) {
        kept->status = NAULA_OUT_OF_MEMORY;
        return;
    }
    kept->items = grown;
    kept->status = naula_resolver_copy_place(place, &kept->items[kept->count]);
    kept->count += kept->status == NAULA_OK;
}

static void release_places(kept_places *kept) {
    for (size_t index = 0; index < kept->count; index++) {
        naula_place_release(&kept->items[index]);
    }
    naula_memory_release(kept->items);
}

static const sync_checkout *checkout_at(const sync_model *model, const char *path) {
    for (size_t index = 0; index < model->checkout_count; index++) {
        if (layout_path_equal(model->checkouts[index].path, path)) {
            return &model->checkouts[index];
        }
    }
    return NULL;
}

naula_status sync_why_unsettled(cli_context *context, const sync_model *model, const char *path, char **reason) {
    *reason = NULL;
    const sync_checkout *checkout = checkout_at(model, path);
    if (checkout == NULL || checkout->id.kind != NAULA_ID_GIT) {
        return NAULA_OK;
    }
    kept_places kept = {NULL, 0, NAULA_OK};
    sync_visit_kept_places(path, keep_place, &kept);
    char *id = kept.status == NAULA_OK && kept.count > 0 ? cli_format("git:%s", checkout->id.commit) : NULL;
    naula_status status = kept.status == NAULA_OK && kept.count > 0 && id == NULL ? NAULA_OUT_OF_MEMORY : kept.status;
    if (id != NULL) {
        naula_reference reference;
        memset(&reference, 0, sizeof reference);
        reference.size = sizeof reference;
        reference.id = id;
        reference.at = kept.items;
        reference.at_count = kept.count;
        naula_resolution resolution;
        naula_refusal ignored = cli_fresh_refusal();
        naula_status resolved = cli_resolve(context, &reference, &resolution, &ignored);
        status = resolved == NAULA_OUT_OF_MEMORY ? resolved : NAULA_OK;
        for (size_t index = 0; status == NAULA_OK && *reason == NULL && index < kept.count; index++) {
            const naula_verdict *verdict = verdict_on(&resolution, &kept.items[index]);
            if (verdict != NULL && !is_settled(verdict)) {
                *reason = reason_of(verdict);
                status = *reason == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
            }
        }
        naula_resolution_release(&resolution);
    }
    naula_memory_release(id);
    release_places(&kept);
    return status;
}
