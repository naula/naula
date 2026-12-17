#include "passed_commit.h"

#include <stdio.h>
#include <string.h>

#include "naula/memory.h"

naula_status passed_commit_host_tells(const cli_context *context, const naula_place *home, int *tells,
                                      naula_refusal *refusal) {
    const naula_provider *provider = naula_providers_find(context->providers, home->provider, refusal);
    uint32_t supported = 0;
    int anonymous = 0;
    *tells = 0;
    if (provider == NULL) {
        return NAULA_REFUSED;
    }
    if (!naula_provider_offers_checks(provider)) {
        return NAULA_OK;
    }
    naula_status status = provider->describe(provider->context, &supported, &anonymous);
    *tells = status == NAULA_OK && (supported & NAULA_OP_READ_CHECKS) != 0;
    return status;
}

/** The first home serving the true tip whose host tells of checks, `home_count` where none does. */
static naula_status find_judging_home(const cli_context *context, const naula_resolution *resolution, size_t *home,
                                      naula_refusal *refusal) {
    for (*home = cli_serving_home(resolution); *home < resolution->home_count; (*home)++) {
        int tells = 0;
        if (resolution->repositories[*home].clone_url == NULL || !cli_serves_true_tip(resolution, *home)) {
            continue;
        }
        naula_status status = passed_commit_host_tells(context, &resolution->homes[*home], &tells, refusal);
        if (status != NAULA_OK || tells) {
            return status;
        }
    }
    return NAULA_OK;
}

/** The branch the resolver read the true tip from: `development`, or the default branch only where there is none. */
static naula_status find_branch(const cli_context *context, const naula_resolution *resolution, size_t home,
                                const char **branch, naula_refusal *refusal) {
    const naula_history *history = cli_history_reader(context->history);
    const char *fallback = resolution->repositories[home].default_branch;
    naula_refusal missing = cli_fresh_refusal();
    naula_commit tip;
    memset(&tip, 0, sizeof tip);
    tip.size = sizeof tip;
    *branch = "development";
    naula_status status = history->commit(history->context, &resolution->homes[home], *branch, &tip, &missing);
    if (status == NAULA_REFUSED && strcmp(missing.code, "missing_commit_or_ref") == 0 && fallback != NULL) {
        *branch = fallback;
        return NAULA_OK;
    }
    if (status != NAULA_OK) {
        *refusal = missing;
    }
    return status;
}

static naula_status judge(cli_context *context, const naula_place *home, const char *branch, const char *commit,
                          int is_newest, int *is_taken, passed_commit *found, naula_refusal *refusal) {
    commit_verdict verdict = COMMIT_UNTESTED;
    char *url = NULL;
    naula_refusal why = cli_fresh_refusal();
    naula_status status = commit_verdict_read(context, home, commit, branch, &verdict, &url, &why);
    if (status != NAULA_OK) {
        naula_refuse(refusal, why.code, why.fix, "whether %.12s passed CI could not be read: %.400s", commit, why.detail);
        return status;
    }
    *is_taken = verdict == COMMIT_PASSED || (is_newest && verdict == COMMIT_WITHOUT_CI);
    if (is_newest) {
        found->newest = verdict;
        found->newest_url = url;
    } else {
        naula_memory_release(url);
    }
    return NAULA_OK;
}

static naula_status walk(cli_context *context, const naula_resolution *resolution, size_t home, const char *pinned,
                         passed_commit *found, naula_refusal *refusal) {
    const naula_place *place = &resolution->homes[home];
    char line[PASSED_COMMIT_LIMIT + 1][65];
    size_t count = 0;
    const char *branch = NULL;
    naula_status status = find_branch(context, resolution, home, &branch, refusal);
    if (status == NAULA_OK) {
        status = cli_history_line(context->history, place, pinned, resolution->true_tip, PASSED_COMMIT_LIMIT + 1, line,
                                  &count, refusal);
    }
    found->is_cut = count > PASSED_COMMIT_LIMIT;
    size_t looked_at = found->is_cut ? PASSED_COMMIT_LIMIT : count;
    for (size_t index = 0; status == NAULA_OK && found->id[0] == '\0' && index < looked_at; index++) {
        int is_taken = 0;
        status = judge(context, place, branch, line[index], index == 0, &is_taken, found, refusal);
        if (is_taken) {
            memcpy(found->id, line[index], sizeof found->id);
        } else {
            found->not_passed++;
        }
    }
    return status;
}

static naula_status count_taken(cli_context *context, const naula_place *home, const char *pinned, passed_commit *found,
                                naula_refusal *refusal) {
    int holds = 0;
    naula_status status =
        cli_history_count(context->history, home, pinned, found->id, &holds, &found->count, refusal);
    if (status == NAULA_OK && !holds) {
        naula_refuse(refusal, "not-in-history", "run it again", "%.12s does not hold the commit pinned now", found->id);
        return NAULA_REFUSED;
    }
    return status;
}

naula_status passed_commit_find(cli_context *context, const naula_resolution *resolution, const char *pinned,
                                passed_commit *found, naula_refusal *refusal) {
    size_t home = 0;
    memset(found, 0, sizeof *found);
    naula_status status = find_judging_home(context, resolution, &home, refusal);
    if (status == NAULA_OK && home == resolution->home_count) {
        home = cli_serving_home(resolution);
        found->is_unheard_of = 1;
        memcpy(found->id, resolution->true_tip, sizeof found->id);
    } else if (status == NAULA_OK) {
        status = walk(context, resolution, home, pinned, found, refusal);
    }
    if (status == NAULA_OK && found->id[0] != '\0') {
        status = count_taken(context, &resolution->homes[home], pinned, found, refusal);
    }
    if (status != NAULA_OK) {
        passed_commit_release(found);
    }
    return status;
}

char *passed_commit_reason(const passed_commit *found) {
    const char *const words = found->newest == COMMIT_RUNNING     ? "running"
                              : found->newest == COMMIT_FAILED    ? "failed"
                              : found->newest == COMMIT_UNCLAIMED ? "no machine took a job"
                                                                  : "untested";
    int has_url = found->newest_url != NULL && (found->newest == COMMIT_FAILED || found->newest == COMMIT_UNCLAIMED);
    return cli_format("%s%s%s", words, has_url ? " " : "", has_url ? found->newest_url : "");
}

void passed_commit_release(passed_commit *found) {
    naula_memory_release(found->newest_url);
    memset(found, 0, sizeof *found);
}
