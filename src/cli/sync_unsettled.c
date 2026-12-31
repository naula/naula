#include <stdio.h>
#include <string.h>

#include "layout_internal.h"
#include "naula/memory.h"
#include "resolve_internal.h"
#include "sync_internal.h"

static const char UNHEARD_FIX[] = "run naula sync again once its host answers";
static const char VERDICT_FIX[] = "run naula sync again, and if it stays so, naula resolve with its id and --at, "
                                  "which says what each home answers";

const naula_verdict *sync_verdict_on(const naula_resolution *resolution, const naula_place *place) {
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

/** Whether the repo.json the moved home serves now states the account its host answers. */
static naula_status states_where_it_is(cli_context *context, const naula_verdict *verdict, int *states) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_refusal ignored = cli_fresh_refusal();
    *states = 0;
    naula_status status = cli_read_home_file(context, &verdict->home, verdict->branch, &bytes, &length, &ignored);
    if (status != NAULA_OK) {
        return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
    }
    naula_repo_file file;
    memset(&file, 0, sizeof file);
    file.size = sizeof file;
    status = naula_repo_file_parse_past(bytes, length, &file, &ignored);
    naula_home answered = {sizeof answered, NAULA_HOME_PROVIDER, verdict->home.provider, verdict->home.host,
                           (char *)verdict->answers, NULL, NULL};
    for (size_t index = 0; status == NAULA_OK && index < file.home_count; index++) {
        *states |= cli_same_account(&file.homes[index], &answered);
    }
    naula_repo_file_release(&file);
    naula_memory_release(bytes);
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

/** The way back for a repo moved by hand, by what its file and its host say now. */
static char *reason_of_moved(cli_context *context, const naula_verdict *verdict) {
    int states = 0;
    if (verdict->expects[0] == '\0') {
        return cli_format("%s: %s; to settle it, %s", verdict->code, verdict->detail, NAULA_MOVED_BY_HAND_FIX);
    }
    if (states_where_it_is(context, verdict, &states) == NAULA_OUT_OF_MEMORY) {
        return NULL;
    }
    return states ? cli_format("%s: its repo.json and its host both say account %s now, but it was admitted in %s and "
                               "naula did not move it; to settle it, move the repo back to %s, on its host, and run "
                               "naula sync, which then moves it to %s itself",
                               verdict->code, verdict->answers, verdict->expects, verdict->expects, verdict->answers)
                  : cli_format("%s: %s; to settle it, move the repo back to %s, on its host, and run naula sync; if it "
                               "belongs in %s, state that account in its repo.json's homes as well, and naula sync moves "
                               "it there itself",
                               verdict->code, verdict->detail, verdict->expects, verdict->answers);
}

char *sync_reason_of(cli_context *context, const naula_verdict *verdict) {
    if (verdict == NULL) {
        return cli_format("no home of it was confirmed; to settle it, %s", VERDICT_FIX);
    }
    if (strcmp(verdict->code, "number-changed") == 0) {
        return reason_of_moved(context, verdict);
    }
    const char *fix = is_unheard(verdict) ? UNHEARD_FIX : VERDICT_FIX;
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

naula_status sync_judge_unsettled(cli_context *context, sync_model *model) {
    for (size_t index = 0; index < model->repo_count; index++) {
        sync_repo *repo = &model->repos[index];
        if (!repo->resolved || has_a_home_in_an_org(model, &repo->layout)) {
            continue;
        }
        const naula_verdict *verdict = sync_verdict_on(&repo->resolution, &repo->place);
        if (repo->layout.home_count > 0 && (verdict == NULL || is_settled(verdict))) {
            continue;
        }
        repo->unsettled = sync_reason_of(context, verdict);
        if (repo->unsettled == NULL || sync_leave_unsettled(repo) != NAULA_OK) {
            return NAULA_OUT_OF_MEMORY;
        }
        if (others_rest_on(repo, verdict)) {
            record_unread(model, repo, verdict);
        }
    }
    return NAULA_OK;
}

static const sync_checkout *checkout_at(const sync_model *model, const char *path) {
    for (size_t index = 0; index < model->checkout_count; index++) {
        if (layout_path_equal(model->checkouts[index].path, path)) {
            return &model->checkouts[index];
        }
    }
    return NULL;
}

/** Asks custody about every place of the origin; `resolution` holds its verdict on each, whatever it answered. */
static naula_status ask_custody(cli_context *context, const naula_id *id, const sync_origin *origin,
                                naula_resolution *resolution) {
    char text[80];
    snprintf(text, sizeof text, "git:%s", id->commit);
    naula_reference reference;
    memset(&reference, 0, sizeof reference);
    reference.size = sizeof reference;
    reference.id = text;
    reference.at = origin->places;
    reference.at_count = origin->count;
    naula_refusal ignored = cli_fresh_refusal();
    return cli_resolve(context, &reference, resolution, &ignored) == NAULA_OUT_OF_MEMORY ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static const char OWN_FIX[] = "where it is the clone of a repo naula lays out, point its origin at that repo's url; else move "
                              "it out of the root";

static char *say_elsewhere(const sync_origin *origin) {
    return cli_format("%s; to settle it, %s", origin->elsewhere, origin->way == NULL ? OWN_FIX : origin->way);
}

static char *say_unheard(const sync_origin *origin) {
    return cli_format("home-unheard: %s; to settle it, %s", origin->unheard, UNHEARD_FIX);
}

naula_status sync_why_unsettled(cli_context *context, const sync_model *model, const char *path, char **reason) {
    *reason = NULL;
    const sync_checkout *checkout = checkout_at(model, path);
    if (checkout == NULL || checkout->id.kind != NAULA_ID_GIT) {
        return NAULA_OK;
    }
    sync_origin origin;
    naula_status status = sync_origin_of(context, path, &checkout->id, &origin);
    int may_be_there = origin.elsewhere != NULL && !origin.is_gone;
    if (status == NAULA_OK && (origin.unheard != NULL || may_be_there || !origin.is_known)) {
        *reason = origin.unheard != NULL ? say_unheard(&origin)
                  : may_be_there         ? say_elsewhere(&origin)
                                         : cli_format("neither its remote nor its repo.json names a home naula can ask, so "
                                                      "nothing says where its repo is; to settle it, point its origin at "
                                                      "the repo's url");
        status = *reason == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    } else if (status == NAULA_OK && origin.count > 0) {
        naula_resolution resolution;
        status = ask_custody(context, &checkout->id, &origin, &resolution);
        for (size_t index = 0; status == NAULA_OK && *reason == NULL && index < origin.count; index++) {
            const naula_verdict *verdict = sync_verdict_on(&resolution, &origin.places[index]);
            if (verdict != NULL && !is_settled(verdict)) {
                *reason = sync_reason_of(context, verdict);
                status = *reason == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
            }
        }
        naula_resolution_release(&resolution);
    }
    sync_origin_release(&origin);
    return status;
}

static const char *account_of(const naula_resolution *resolution, const naula_place *place) {
    for (size_t index = 0; index < resolution->home_count; index++) {
        if (naula_resolver_same_place(&resolution->homes[index], NULL, place, NULL) &&
            resolution->repositories[index].account != NULL) {
            return resolution->repositories[index].account;
        }
    }
    return "(unknown)";
}

/** Why a home custody settled makes the checkout no other repo's: it lives elsewhere, is a copy, is gone or hidden. */
static naula_status why_its_own(const sync_model *model, const naula_resolution *resolution, const naula_verdict *verdict,
                                char **reason) {
    int may_be_hidden = verdict->hidden && model->hiding_count > 0;
    char *place = naula_place_text(&verdict->home);
    if (place != NULL && verdict->admitted) {
        *reason = cli_format("its repo is %s, which lives in account %s, where no org of the root showed it; to settle it, "
                             "list that account in an org's file, or move the checkout out of the root",
                             place, account_of(resolution, &verdict->home));
    } else if (place != NULL && cli_is_copy(verdict)) {
        *reason = cli_format("it is a clone of %s, a fork or copy of the repo naula lays out (%s: %s); to settle it, where it "
                             "is to be that repo's clone, make that repo its origin and keep the fork beside it: git remote "
                             "rename origin fork, then git remote rename upstream origin, or git remote add origin <the "
                             "repo's url> where it has no remote for it; else move it out of the root",
                             place, verdict->code, verdict->detail);
    } else if (place != NULL && !may_be_hidden) {
        *reason = cli_format("it is a clone of %s, which is not that repo (%s: %s); to settle it, %s", place, verdict->code,
                             verdict->detail, OWN_FIX);
    } else if (place != NULL) {
        *reason = cli_format("its repo was %s, which the credential in use may only not see; to settle it, run naula sync "
                             "with a credential of the account's owner, or move the checkout out of the root",
                             place);
    }
    naula_memory_release(place);
    return *reason == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

naula_status sync_why_not_yours(cli_context *context, const sync_model *model, const sync_checkout *checkout,
                                const sync_origin *origin, char **reason) {
    *reason = NULL;
    if (origin->unheard != NULL) {
        *reason = say_unheard(origin);
        return *reason == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    if (origin->count == 0) {
        *reason = origin->elsewhere == NULL ? NULL : say_elsewhere(origin);
        return *reason == NULL && origin->elsewhere != NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    naula_resolution resolution;
    naula_status status = ask_custody(context, &checkout->id, origin, &resolution);
    for (size_t index = 0; status == NAULA_OK && *reason == NULL && index < origin->count; index++) {
        const naula_verdict *verdict = sync_verdict_on(&resolution, &origin->places[index]);
        if (verdict != NULL && is_settled(verdict)) {
            status = why_its_own(model, &resolution, verdict, reason);
        } else if (verdict != NULL) {
            *reason = sync_reason_of(context, verdict);
            status = *reason == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
        }
    }
    naula_resolution_release(&resolution);
    return status;
}
