#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "forge_common.h"
#include "naula/memory.h"
#include "naula/provider.h"
#include "provider_github_internal.h"

#define PAGE_SIZE 100u
#define PAGE_LIMIT 100u
#define ACTIONS_APP "github-actions"

/** One read of a commit's checks, and the list it fills. */
typedef struct checks_read {
    const char *host;
    uint64_t number;
    const char *commit;
    const char *token;
    forge_check_list *list;
} checks_read;

/** A list GitHub answers page by page in `member`, and what a 404 and a 403 for it mean. */
typedef struct github_listing {
    const char *member;
    const char *label;
    const char *missing_code;
    const char *missing_what;
    const char *missing_fix;
    const char *permission_fix;
} github_listing;

#define MISSING_COMMIT "missing_commit_or_ref", "commit", "check the commit exists in the repository"

static const github_listing workflow_runs = {"workflow_runs", "workflow runs", MISSING_COMMIT,
                                             "give a token that may read Actions in the repository"};
static const github_listing check_runs = {"check_runs", "check runs", MISSING_COMMIT,
                                          "give a token that may read Checks in the repository"};
static const github_listing commit_statuses = {"statuses", "commit statuses", MISSING_COMMIT,
                                               "give a token that may read Commit statuses in the repository"};
static const github_listing workflow_jobs = {"jobs", "jobs of a workflow run", "missing_run", "workflow run",
                                             "read the commit's checks again, the run was deleted meanwhile",
                                             "give a token that may read Actions in the repository"};

typedef naula_status (*take_item)(const checks_read *at, const cJSON *item, void *into, naula_refusal *refusal);

static naula_status refuse_malformed(naula_refusal *refusal, const char *what) {
    return naula_forge_refuse_malformed(naula_github_flavor(), refusal, what);
}

static int is_forbidden(const forge_reply *reply, const naula_refusal *answer) {
    return reply->status == 403 && strcmp(answer->code, "forbidden") == 0;
}

static naula_status get_page(const checks_read *at, const github_listing *listing, const char *route,
                             forge_reply *reply, naula_refusal *refusal) {
    naula_refusal answer;
    memset(&answer, 0, sizeof answer);
    answer.size = sizeof answer;
    naula_status status =
        naula_github_request(at->host, NULL, route, at->token, NULL, FORGE_HISTORY_BODY_CAPACITY, reply, &answer);
    if (reply->status == 404 || reply->status == 422) {
        return naula_github_settle_missing(at->host, at->number, at->token, listing->missing_code,
                                           listing->missing_what, listing->missing_fix, refusal);
    }
    if (is_forbidden(reply, &answer)) {
        naula_refuse(refusal, "forbidden", listing->permission_fix,
                     "GitHub says this caller may not read the %s of the repository (403 for %s)", listing->label,
                     route);
    } else if (status != NAULA_OK && refusal != NULL) {
        *refusal = answer;
    }
    return status;
}

static naula_status take_page(const checks_read *at, const github_listing *listing, const char *route,
                              take_item take, void *into, size_t *taken, naula_refusal *refusal) {
    forge_reply reply;
    *taken = 0;
    naula_status status = get_page(at, listing, route, &reply, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    cJSON *json = naula_forge_parse_reply(naula_github_flavor(), &reply, &status, refusal);
    naula_forge_reply_release(&reply);
    const cJSON *items = cJSON_GetObjectItemCaseSensitive(json, listing->member);
    if (json != NULL && !cJSON_IsArray(items)) {
        status = refuse_malformed(refusal, "a page of checks with no list");
    }
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, items) {
        if (status == NAULA_OK) {
            status = take(at, item, into, refusal);
            (*taken)++;
        }
    }
    cJSON_Delete(json);
    return status;
}

/** Takes every item of every page. `query` is a route under the repository ending in `?` or `&`. */
static naula_status take_pages(const checks_read *at, const github_listing *listing, const char *query,
                               take_item take, void *into, naula_refusal *refusal) {
    for (unsigned page = 1; page <= PAGE_LIMIT; page++) {
        char route[FORGE_ROUTE_SIZE];
        size_t taken = 0;
        snprintf(route, sizeof route, "repositories/%llu/%sper_page=%u&page=%u", (unsigned long long)at->number, query,
                 PAGE_SIZE, page);
        naula_status status = take_page(at, listing, route, take, into, &taken, refusal);
        if (status != NAULA_OK || taken < PAGE_SIZE) {
            return status;
        }
    }
    naula_refuse(refusal, "too_many_checks", "judge the commit on the host's website",
                 "the commit holds more %s than are read", listing->label);
    return NAULA_REFUSED;
}

static naula_check_state state_of_conclusion(const char *conclusion) {
    return strcmp(conclusion, "neutral") == 0 ? NAULA_CHECK_SKIPPED : naula_forge_status_state(conclusion);
}

/** Reads `status` and `conclusion`, which a run and a check run share; 0 when either does not say what it must. */
static int read_state(const cJSON *item, naula_check_state *state) {
    const char *status = naula_forge_text_member(item, "status");
    const char *conclusion = naula_forge_text_member(item, "conclusion");
    if (status == NULL) {
        return 0;
    }
    if (strcmp(status, "completed") != 0) {
        *state = NAULA_CHECK_RUNNING;
        return 1;
    }
    if (conclusion == NULL) {
        return 0;
    }
    *state = state_of_conclusion(conclusion);
    return 1;
}

/** How many jobs of a run that failed no machine took, and how many are not fine for any other reason. */
typedef struct job_tally {
    size_t unclaimed;
    size_t broken;
} job_tally;

static int is_unclaimed(const cJSON *job, const char *conclusion) {
    const cJSON *runner = cJSON_GetObjectItemCaseSensitive(job, "runner_id");
    return strcmp(conclusion, "cancelled") == 0 && cJSON_IsNumber(runner) && runner->valuedouble == 0;
}

static naula_status take_job(const checks_read *at, const cJSON *job, void *into, naula_refusal *refusal) {
    job_tally *tally = into;
    const char *conclusion = naula_forge_text_member(job, "conclusion");
    (void)at;
    (void)refusal;
    if (conclusion == NULL) {
        tally->broken++;
    } else if (is_unclaimed(job, conclusion)) {
        tally->unclaimed++;
    } else if (state_of_conclusion(conclusion) == NAULA_CHECK_FAILED) {
        tally->broken++;
    }
    return NAULA_OK;
}

/**
 * @implNote GitHub cancels a job no machine took after 15 minutes and ends its run `failure`: the job is `cancelled` with
 * `runner_id` 0, where a skipped one has null (measured 2026-12-16, naula/naula run 49881826728).
 */
static naula_status tell_unclaimed(const checks_read *at, naula_check *check, naula_refusal *refusal) {
    char query[FORGE_ROUTE_SIZE / 2];
    job_tally tally = {0, 0};
    snprintf(query, sizeof query, "actions/runs/%llu/jobs?filter=latest&", (unsigned long long)check->number);
    naula_status status = take_pages(at, &workflow_jobs, query, take_job, &tally, refusal);
    if (status == NAULA_OK && tally.unclaimed > 0 && tally.broken == 0) {
        check->state = NAULA_CHECK_UNCLAIMED;
    }
    return status;
}

static int tests_a_merge(const char *event) {
    return strcmp(event, "pull_request") == 0 || strcmp(event, "pull_request_target") == 0;
}

/** Cuts the `@<ref>` some runs carry behind their workflow's file; a file name may hold an `@` of its own. */
static void cut_ref(char *path) {
    static const char *const endings[] = {".yml@", ".yaml@"};
    for (size_t index = 0; index < sizeof endings / sizeof endings[0]; index++) {
        char *found = strstr(path, endings[index]);
        if (found != NULL) {
            found[strlen(endings[index]) - 1] = '\0';
        }
    }
}

static naula_status add_run(const checks_read *at, const cJSON *run, naula_check *check, naula_refusal *refusal) {
    char *workflow = naula_memory_duplicate_text(naula_forge_text_member(run, "path"));
    if (workflow == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    cut_ref(workflow);
    check->workflow = workflow;
    naula_status status = check->state == NAULA_CHECK_FAILED ? tell_unclaimed(at, check, refusal) : NAULA_OK;
    if (status == NAULA_OK) {
        status = naula_forge_add_check(at->list, check);
    }
    naula_memory_release(workflow);
    return status;
}

/** @implNote A host that does not know the `head_sha` filter answers every run, so each must name the commit itself. */
static naula_status take_run(const checks_read *at, const cJSON *run, void *into, naula_refusal *refusal) {
    const char *event = naula_forge_text_member(run, "event");
    const char *commit = naula_forge_text_member(run, "head_sha");
    uint64_t attempt = 0;
    naula_check check;
    (void)into;
    memset(&check, 0, sizeof check);
    if (event == NULL || naula_forge_text_member(run, "path") == NULL || !read_state(run, &check.state) ||
        !naula_forge_read_exact_number(run, "id", &check.number) ||
        !naula_forge_read_exact_number(run, "run_attempt", &attempt)) {
        return refuse_malformed(refusal, "a workflow run that does not say what it ran or how it ended");
    }
    if (commit == NULL || strcmp(commit, at->commit) != 0) {
        return refuse_malformed(refusal, "a workflow run of another commit than the one asked for");
    }
    if (tests_a_merge(event)) {
        return NAULA_OK;
    }
    check.attempt = (unsigned)attempt;
    check.is_push = strcmp(event, "push") == 0;
    check.branch = (char *)naula_forge_text_member(run, "head_branch");
    check.url = (char *)naula_forge_text_member(run, "html_url");
    return add_run(at, run, &check, refusal);
}

/** A check another reporter gave the commit: it has no number, and it speaks for the commit itself. */
static naula_status add_report(const checks_read *at, const char *name, const char *url, naula_check_state state) {
    naula_check check;
    memset(&check, 0, sizeof check);
    check.workflow = (char *)name;
    check.url = (char *)url;
    check.state = state;
    check.is_push = 1;
    check.attempt = 1;
    return naula_forge_add_check(at->list, &check);
}

static naula_status take_check_run(const checks_read *at, const cJSON *run, void *into, naula_refusal *refusal) {
    const char *name = naula_forge_text_member(run, "name");
    const char *slug = naula_forge_text_member(cJSON_GetObjectItemCaseSensitive(run, "app"), "slug");
    const char *url = naula_forge_text_member(run, "html_url");
    naula_check_state state = NAULA_CHECK_RUNNING;
    (void)into;
    if (slug != NULL && strcmp(slug, ACTIONS_APP) == 0) {
        return NAULA_OK;
    }
    if (name == NULL || !read_state(run, &state)) {
        return refuse_malformed(refusal, "a check run that does not say its name or how it ended");
    }
    return add_report(at, name, url != NULL ? url : naula_forge_text_member(run, "details_url"), state);
}

static naula_status take_status(const checks_read *at, const cJSON *item, void *into, naula_refusal *refusal) {
    const char *context = naula_forge_text_member(item, "context");
    const char *state = naula_forge_text_member(item, "state");
    (void)into;
    if (context == NULL || state == NULL) {
        return refuse_malformed(refusal, "a commit status with no context or no state");
    }
    return add_report(at, context, naula_forge_text_member(item, "target_url"), naula_forge_status_state(state));
}

static naula_status read_all(const checks_read *at, naula_refusal *refusal) {
    char query[FORGE_ROUTE_SIZE / 2];
    snprintf(query, sizeof query, "actions/runs?head_sha=%s&", at->commit);
    naula_status status = take_pages(at, &workflow_runs, query, take_run, NULL, refusal);
    if (status == NAULA_OK) {
        snprintf(query, sizeof query, "commits/%s/check-runs?", at->commit);
        status = take_pages(at, &check_runs, query, take_check_run, NULL, refusal);
    }
    if (status == NAULA_OK) {
        snprintf(query, sizeof query, "commits/%s/status?", at->commit);
        status = take_pages(at, &commit_statuses, query, take_status, NULL, refusal);
    }
    return status;
}

/**
 * @implNote GitHub answers no runs for a shortened id, and none for a commit the repository does not hold; its check runs
 * refuse the second with a 422 (measured 2026-12-16).
 */
naula_status naula_github_read_checks(void *context, const char *host, uint64_t number, const char *commit,
                                      const char *token, naula_check **out, size_t *count, naula_refusal *refusal) {
    forge_check_list list = {NULL, 0, 0};
    checks_read at = {host, number, commit, token, &list};
    (void)context;
    *out = NULL;
    *count = 0;
    if (number == 0 || !naula_forge_is_whole_commit(commit)) {
        return naula_forge_refuse_input(naula_github_flavor(), refusal, "the repository number or the commit");
    }
    return naula_forge_hand_over_checks(read_all(&at, refusal), &list, out, count);
}

naula_status naula_github_rerun(void *context, const char *host, uint64_t number, uint64_t check, const char *token,
                                naula_refusal *refusal) {
    char route[FORGE_ROUTE_SIZE];
    forge_reply reply;
    naula_refusal answer;
    (void)context;
    if (number == 0 || check == 0) {
        return naula_forge_refuse_input(naula_github_flavor(), refusal, "the repository number or the check number");
    }
    naula_status status = naula_forge_require_token(naula_github_flavor(), token, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    memset(&answer, 0, sizeof answer);
    answer.size = sizeof answer;
    snprintf(route, sizeof route, "repositories/%llu/actions/runs/%llu/rerun-failed-jobs", (unsigned long long)number,
             (unsigned long long)check);
    status = naula_github_request(host, "POST", route, token, NULL, FORGE_SMALL_BODY_CAPACITY, &reply, &answer);
    int forbidden = is_forbidden(&reply, &answer);
    naula_forge_reply_release(&reply);
    if (status == NAULA_NOT_FOUND) {
        status = naula_github_still_the_same_number(host, number, token, refusal);
        return status == NAULA_OK ? naula_forge_refuse_not_permitted(naula_github_flavor(), refusal) : status;
    }
    if (forbidden) {
        naula_refuse(refusal, "forbidden",
                     "give a token that may write Actions in the repository; a run that has not ended, or is over a month "
                     "old, cannot be run again either",
                     "GitHub refused to run the failed jobs of run %llu again (403)", (unsigned long long)check);
    } else if (status != NAULA_OK && refusal != NULL) {
        *refusal = answer;
    }
    return status;
}
