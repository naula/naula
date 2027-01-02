#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "forge_common.h"
#include "naula/memory.h"
#include "naula/provider.h"
#include "provider_github_internal.h"

#define PAGE_SIZE 100u
#define SMALL_PAGE_SIZE 10u
#define PAGE_LIMIT 100u
#define RUNS_ANSWERED 1000u
#define READING_LIMIT 3u
#define ACTIONS_APP "github-actions"
#define READ_AGAIN "read the checks again in a moment; where it stays so, push a newer commit and judge that"

/** One read of a commit's checks, and the list it fills. */
typedef struct checks_read {
    const char *host;
    uint64_t number;
    const char *commit;
    const char *token;
    forge_check_list *list;
} checks_read;

/**
 * A list GitHub answers page by page in `member`, each item told from every other by its `identity`, and what a 404 and a
 * 403 for it mean.
 */
typedef struct github_listing {
    const char *member;
    const char *identity;
    const char *label;
    const char *missing_code;
    const char *missing_what;
    const char *missing_fix;
    const char *permission_fix;
} github_listing;

#define MISSING_COMMIT "missing_commit_or_ref", "commit", "check the commit exists in the repository"

static const github_listing workflow_runs = {"workflow_runs", "id", "workflow runs", MISSING_COMMIT,
                                             "give a token that may read Actions in the repository"};
static const github_listing check_suites = {"check_suites", "id", "check suites", MISSING_COMMIT,
                                            "give a token that may read Checks in the repository"};
static const github_listing check_runs = {"check_runs", "id", "check runs", "missing_check_suite", "check suite",
                                          "read the commit's checks again, the suite was deleted meanwhile",
                                          "give a token that may read Checks in the repository"};
static const github_listing commit_statuses = {"statuses", "context", "commit statuses", MISSING_COMMIT,
                                               "give a token that may read Commit statuses in the repository"};
static const github_listing workflow_jobs = {"jobs", "id", "jobs of a workflow run", "missing_run", "workflow run",
                                             "read the commit's checks again, the run was deleted meanwhile",
                                             "give a token that may read Actions in the repository"};

/**
 * One reading of a list: its items, on how many pages they came, and how many the first page says there are. `identities`
 * points at what tells each item from every other, in order once the reading is done.
 */
typedef struct listing_reading {
    unsigned page_size;
    cJSON *items;
    const cJSON **identities;
    size_t count;
    unsigned pages;
    uint64_t total;
} listing_reading;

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

static naula_status read_total(const cJSON *page, uint64_t *total, naula_refusal *refusal) {
    const cJSON *stated = cJSON_GetObjectItemCaseSensitive(page, "total_count");
    if (cJSON_IsNumber(stated) && stated->valuedouble == 0) {
        *total = 0;
        return NAULA_OK;
    }
    return naula_forge_read_exact_number(page, "total_count", total)
               ? NAULA_OK
               : refuse_malformed(refusal, "a page of checks that does not say how many there are");
}

/** The members of an item that are read; the rest, such as a suite's whole `repository`, would be kept a thousandfold. */
static int is_read(const char *member) {
    static const char *const read[] = {"id",          "path",     "event",  "head_sha",   "run_attempt", "status",
                                       "conclusion",  "name",     "app",    "slug",       "head_branch", "html_url",
                                       "details_url", "context",  "state",  "target_url", "runner_id",
                                       "latest_check_runs_count"};
    for (size_t index = 0; index < sizeof read / sizeof read[0]; index++) {
        if (strcmp(read[index], member) == 0) {
            return 1;
        }
    }
    return 0;
}

static void drop_unread_members(cJSON *object) {
    cJSON *member = cJSON_IsObject(object) ? object->child : NULL;
    while (member != NULL) {
        cJSON *next = member->next;
        if (!is_read(member->string)) {
            cJSON_Delete(cJSON_DetachItemViaPointer(object, member));
        }
        member = next;
    }
}

static naula_status keep_items(const github_listing *listing, cJSON *page_items, listing_reading *reading,
                               naula_refusal *refusal) {
    reading->pages += page_items->child != NULL;
    while (page_items->child != NULL) {
        cJSON *item = cJSON_DetachItemViaPointer(page_items, page_items->child);
        cJSON_AddItemToArray(reading->items, item);
        reading->count++;
        const cJSON *identity = cJSON_GetObjectItemCaseSensitive(item, listing->identity);
        if (!cJSON_IsNumber(identity) && !cJSON_IsString(identity)) {
            return refuse_malformed(refusal, "a check with nothing to tell it from another");
        }
        drop_unread_members(item);
        drop_unread_members(cJSON_GetObjectItemCaseSensitive(item, "app"));
    }
    return NAULA_OK;
}

static int compare_identities(const void *left, const void *right) {
    const cJSON *one = *(const cJSON *const *)left;
    const cJSON *other = *(const cJSON *const *)right;
    if (cJSON_IsString(one) && cJSON_IsString(other)) {
        return strcmp(one->valuestring, other->valuestring);
    }
    if (cJSON_IsNumber(one) && cJSON_IsNumber(other)) {
        return (one->valuedouble > other->valuedouble) - (one->valuedouble < other->valuedouble);
    }
    return cJSON_IsString(one) ? 1 : -1;
}

static naula_status order_identities(const github_listing *listing, listing_reading *reading) {
    reading->identities = naula_memory_allocate((reading->count + 1) * sizeof *reading->identities);
    if (reading->identities == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    size_t index = 0;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, reading->items) {
        reading->identities[index++] = cJSON_GetObjectItemCaseSensitive(item, listing->identity);
    }
    qsort((void *)reading->identities, reading->count, sizeof *reading->identities, compare_identities);
    return NAULA_OK;
}

static int answers_one_twice(const listing_reading *reading) {
    for (size_t index = 1; index < reading->count; index++) {
        if (compare_identities(&reading->identities[index - 1], &reading->identities[index]) == 0) {
            return 1;
        }
    }
    return 0;
}

static int hold_the_same(const listing_reading *one, const listing_reading *other) {
    if (one->identities == NULL || other->identities == NULL || one->count != other->count) {
        return 0;
    }
    for (size_t index = 0; index < one->count; index++) {
        if (compare_identities(&one->identities[index], &other->identities[index]) != 0) {
            return 0;
        }
    }
    return 1;
}

static naula_status read_page(const checks_read *at, const github_listing *listing, const char *query, unsigned page,
                              listing_reading *reading, naula_refusal *refusal) {
    char route[FORGE_ROUTE_SIZE];
    forge_reply reply;
    snprintf(route, sizeof route, "repositories/%llu/%sper_page=%u&page=%u", (unsigned long long)at->number, query,
             reading->page_size, page);
    naula_status status = get_page(at, listing, route, &reply, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    cJSON *json = naula_forge_parse_reply(naula_github_flavor(), &reply, &status, refusal);
    naula_forge_reply_release(&reply);
    cJSON *items = cJSON_GetObjectItemCaseSensitive(json, listing->member);
    if (json != NULL && !cJSON_IsArray(items)) {
        status = refuse_malformed(refusal, "a page of checks with no list");
    }
    if (status == NAULA_OK && page == 1) {
        status = read_total(json, &reading->total, refusal);
    }
    if (status == NAULA_OK) {
        status = keep_items(listing, items, reading, refusal);
    }
    cJSON_Delete(json);
    return status;
}

static int can_hold(const listing_reading *reading, uint64_t answered_at_most) {
    return reading->total <= answered_at_most && reading->total <= (uint64_t)reading->page_size * PAGE_LIMIT;
}

/** Reads every page, or the first alone where it says there are more items than can be read. */
static naula_status read_pages(const checks_read *at, const github_listing *listing, const char *query,
                               uint64_t answered_at_most, listing_reading *reading, naula_refusal *refusal) {
    reading->items = cJSON_CreateArray();
    if (reading->items == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (unsigned page = 1; page <= PAGE_LIMIT; page++) {
        size_t before = reading->count;
        naula_status status = read_page(at, listing, query, page, reading, refusal);
        size_t taken = reading->count - before;
        int is_last = taken == 0 || (taken < reading->page_size && reading->count >= reading->total);
        if (status != NAULA_OK || is_last || !can_hold(reading, answered_at_most)) {
            return status;
        }
    }
    return NAULA_OK;
}

static void release_reading(listing_reading *reading) {
    cJSON_Delete(reading->items);
    naula_memory_release((void *)reading->identities);
    memset(reading, 0, sizeof *reading);
}

/** Reads the list once, a page past the byte limit asked for again in smaller ones, which `*page_size` then keeps. */
static naula_status read_once(const checks_read *at, const github_listing *listing, const char *query,
                              uint64_t answered_at_most, unsigned *page_size, listing_reading *reading,
                              naula_refusal *refusal) {
    naula_refusal answer;
    memset(&answer, 0, sizeof answer);
    answer.size = sizeof answer;
    reading->page_size = *page_size;
    naula_status status = read_pages(at, listing, query, answered_at_most, reading, &answer);
    if (status == NAULA_REFUSED && *page_size == PAGE_SIZE && strcmp(answer.code, "answer_too_large") == 0) {
        release_reading(reading);
        reading->page_size = *page_size = SMALL_PAGE_SIZE;
        status = read_pages(at, listing, query, answered_at_most, reading, refusal);
    } else if (status != NAULA_OK && refusal != NULL) {
        *refusal = answer;
    }
    return status == NAULA_OK ? order_identities(listing, reading) : status;
}

static naula_status refuse_too_many(const github_listing *listing, const listing_reading *reading,
                                    uint64_t answered_at_most, naula_refusal *refusal) {
    int is_hosts_limit = reading->total > answered_at_most;
    uint64_t read_at_most = (uint64_t)reading->page_size * PAGE_LIMIT;
    naula_refuse(refusal, "checks-incomplete", "push a newer commit and judge that, it starts with none",
                 "the commit holds %llu %s, more than the %llu %s", (unsigned long long)reading->total, listing->label,
                 (unsigned long long)(is_hosts_limit ? answered_at_most : read_at_most),
                 is_hosts_limit ? "GitHub lets a caller read" : "naula reads");
    return NAULA_REFUSED;
}

static naula_status refuse_short(const github_listing *listing, const listing_reading *reading, naula_refusal *refusal) {
    naula_refuse(refusal, "checks-incomplete", READ_AGAIN, "GitHub says the commit holds %llu %s and answered %zu",
                 (unsigned long long)reading->total, listing->label, reading->count);
    return NAULA_REFUSED;
}

/**
 * Reads a whole list into `reading`, which the caller releases whatever the answer. `query` is a route under the
 * repository ending in `?` or `&`. A list that did not come out whole is refused `checks-incomplete`.
 *
 * @implNote An item that changes between two pages may move past the reader and pull another across the edge of a page.
 * A status answered twice shows it, but a check run requested again comes back under a new id, which neither an id nor the
 * total shows, so a list of more than one page is whole only when two readings in a row hold the same.
 */
static naula_status read_listing(const checks_read *at, const github_listing *listing, const char *query,
                                 uint64_t answered_at_most, listing_reading *reading, naula_refusal *refusal) {
    listing_reading earlier = {0};
    unsigned page_size = PAGE_SIZE;
    naula_status status = NAULA_OK;
    int is_settled = 0;
    for (unsigned attempt = 0; status == NAULA_OK && !is_settled && attempt < READING_LIMIT; attempt++) {
        release_reading(&earlier);
        earlier = *reading;
        memset(reading, 0, sizeof *reading);
        status = read_once(at, listing, query, answered_at_most, &page_size, reading, refusal);
        int repeats = status == NAULA_OK && reading->pages > 1 && answers_one_twice(reading);
        if (status == NAULA_OK && !can_hold(reading, answered_at_most)) {
            status = refuse_too_many(listing, reading, answered_at_most, refusal);
        } else if (status == NAULA_OK && !repeats && reading->count < reading->total) {
            status = refuse_short(listing, reading, refusal);
        }
        is_settled = reading->pages <= 1 || (!repeats && hold_the_same(&earlier, reading));
    }
    release_reading(&earlier);
    if (status == NAULA_OK && !is_settled) {
        naula_refuse(refusal, "checks-incomplete", READ_AGAIN, "the %s of the commit changed while they were read",
                     listing->label);
        status = NAULA_REFUSED;
    }
    return status;
}

static naula_status take_items(const checks_read *at, const cJSON *items, take_item take, void *into,
                               naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, items) {
        if (status == NAULA_OK) {
            status = take(at, item, into, refusal);
        }
    }
    return status;
}

static naula_status take_listing(const checks_read *at, const github_listing *listing, const char *query,
                                 take_item take, void *into, naula_refusal *refusal) {
    listing_reading reading = {0};
    naula_status status = read_listing(at, listing, query, UINT64_MAX, &reading, refusal);
    if (status == NAULA_OK) {
        status = take_items(at, reading.items, take, into, refusal);
    }
    release_reading(&reading);
    return status;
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

/** How many jobs of a run that ended `failure` no machine took, and how many are not fine for any other reason. */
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
 * `runner_id` 0, where a skipped one has null (measured 2026-12-16, run 49881826728 of this repo). A run somebody cancelled
 * shows the same job and ends `cancelled` (measured on cli/cli run 34473891330), so it is never asked for here.
 */
static naula_status tell_unclaimed(const checks_read *at, naula_check *check, naula_refusal *refusal) {
    char query[FORGE_ROUTE_SIZE / 2];
    job_tally tally = {0, 0};
    snprintf(query, sizeof query, "actions/runs/%llu/jobs?filter=latest&", (unsigned long long)check->number);
    naula_status status = take_listing(at, &workflow_jobs, query, take_job, &tally, refusal);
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

static int ended_failure(const cJSON *run) {
    const char *conclusion = naula_forge_text_member(run, "conclusion");
    return conclusion != NULL && strcmp(conclusion, "failure") == 0;
}

static naula_status add_run(const checks_read *at, const cJSON *run, naula_check *check, naula_refusal *refusal) {
    char *workflow = naula_memory_duplicate_text(naula_forge_text_member(run, "path"));
    if (workflow == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    cut_ref(workflow);
    check->workflow = workflow;
    naula_status status = ended_failure(run) ? tell_unclaimed(at, check, refusal) : NAULA_OK;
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
        !naula_forge_read_exact_number(run, "run_attempt", &attempt) || attempt > UINT_MAX) {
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

/**
 * A check another reporter gave the commit, named `<kind>/<name>`, or `<kind>/<reporter>/<name>`, so that two reporters of
 * one name stay two checks. It has no number, and it speaks for the commit itself.
 */
static naula_status add_report(const checks_read *at, const char *kind, const char *reporter, const char *name,
                               const char *url, naula_check_state state) {
    const char *who = reporter == NULL ? "" : reporter;
    const char *between = reporter == NULL ? "" : "/";
    size_t capacity = strlen(kind) + strlen(who) + strlen(name) + 3;
    naula_check check;
    memset(&check, 0, sizeof check);
    check.workflow = naula_memory_allocate(capacity);
    if (check.workflow == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    snprintf(check.workflow, capacity, "%s/%s%s%s", kind, who, between, name);
    check.url = (char *)url;
    check.state = state;
    check.is_push = 1;
    check.attempt = 1;
    naula_status status = naula_forge_add_check(at->list, &check);
    naula_memory_release(check.workflow);
    return status;
}

static naula_status take_check_run(const checks_read *at, const cJSON *run, void *into, naula_refusal *refusal) {
    const char *name = naula_forge_text_member(run, "name");
    const char *slug = naula_forge_text_member(cJSON_GetObjectItemCaseSensitive(run, "app"), "slug");
    const char *url = naula_forge_text_member(run, "html_url");
    naula_check_state state = NAULA_CHECK_RUNNING;
    (void)into;
    if (name == NULL || !read_state(run, &state)) {
        return refuse_malformed(refusal, "a check run that does not say its name or how it ended");
    }
    return add_report(at, "app", slug == NULL ? "" : slug, name,
                      url != NULL ? url : naula_forge_text_member(run, "details_url"), state);
}

/** Reads the check runs of a suite whose app reported any; GitHub makes every installed app an empty one. */
static naula_status take_suite(const checks_read *at, const cJSON *suite, void *into, naula_refusal *refusal) {
    char query[FORGE_ROUTE_SIZE / 2];
    const char *slug = naula_forge_text_member(cJSON_GetObjectItemCaseSensitive(suite, "app"), "slug");
    const cJSON *runs = cJSON_GetObjectItemCaseSensitive(suite, "latest_check_runs_count");
    uint64_t number = 0;
    (void)into;
    if (!naula_forge_read_exact_number(suite, "id", &number)) {
        return refuse_malformed(refusal, "a check suite with no number that can be read exactly");
    }
    if ((slug != NULL && strcmp(slug, ACTIONS_APP) == 0) || (cJSON_IsNumber(runs) && runs->valuedouble == 0)) {
        return NAULA_OK;
    }
    snprintf(query, sizeof query, "check-suites/%llu/check-runs?filter=latest&", (unsigned long long)number);
    return take_listing(at, &check_runs, query, take_check_run, NULL, refusal);
}

static naula_status take_status(const checks_read *at, const cJSON *item, void *into, naula_refusal *refusal) {
    const char *context = naula_forge_text_member(item, "context");
    const char *state = naula_forge_text_member(item, "state");
    (void)into;
    if (context == NULL || state == NULL) {
        return refuse_malformed(refusal, "a commit status with no context or no state");
    }
    return add_report(at, "status", NULL, context, naula_forge_text_member(item, "target_url"),
                      naula_forge_status_state(state));
}

/**
 * @implNote GitHub answers the newest 1000 runs of a commit and no more, and an hourly schedule passes that in six weeks.
 * The push runs are then read alone, which are all a verdict counts.
 */
static naula_status take_runs(const checks_read *at, naula_refusal *refusal) {
    char query[FORGE_ROUTE_SIZE / 2];
    listing_reading reading = {0};
    naula_refusal answer;
    memset(&answer, 0, sizeof answer);
    answer.size = sizeof answer;
    snprintf(query, sizeof query, "actions/runs?head_sha=%s&", at->commit);
    naula_status status = read_listing(at, &workflow_runs, query, RUNS_ANSWERED, &reading, &answer);
    if (reading.total > RUNS_ANSWERED) {
        release_reading(&reading);
        snprintf(query, sizeof query, "actions/runs?head_sha=%s&event=push&", at->commit);
        status = read_listing(at, &workflow_runs, query, RUNS_ANSWERED, &reading, refusal);
    } else if (status != NAULA_OK && refusal != NULL) {
        *refusal = answer;
    }
    if (status == NAULA_OK) {
        status = take_items(at, reading.items, take_run, NULL, refusal);
    }
    release_reading(&reading);
    return status;
}

/**
 * @implNote The check runs are read suite by suite. Asked for by commit, GitHub answers those of the newest 1000 suites and
 * states no more than it answers, and every workflow run is a suite, so a schedule would push an older report out unseen.
 */
static naula_status read_all(const checks_read *at, naula_refusal *refusal) {
    char query[FORGE_ROUTE_SIZE / 2];
    naula_status status = take_runs(at, refusal);
    if (status == NAULA_OK) {
        snprintf(query, sizeof query, "commits/%s/check-suites?", at->commit);
        status = take_listing(at, &check_suites, query, take_suite, NULL, refusal);
    }
    if (status == NAULA_OK) {
        snprintf(query, sizeof query, "commits/%s/status?", at->commit);
        status = take_listing(at, &commit_statuses, query, take_status, NULL, refusal);
    }
    return status;
}

/**
 * @implNote GitHub answers no runs for a shortened id, and none for a commit the repository does not hold; its check suites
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

static cJSON *mark_body(const char *check) {
    cJSON *body = naula_forge_text_body("state", "success");
    if (body != NULL && cJSON_AddStringToObject(body, "context", check) == NULL) {
        cJSON_Delete(body);
        return NULL;
    }
    return body;
}

/** @implNote A ruleset takes a commit status for the check run of the same name when the same app gave both. */
naula_status naula_github_mark_commit(void *context, const char *host, uint64_t number, const char *commit,
                                      const char *check, const char *token, naula_refusal *refusal) {
    char route[FORGE_ROUTE_SIZE];
    forge_reply reply;
    (void)context;
    if (number == 0 || !naula_forge_is_whole_commit(commit) || check == NULL || check[0] == '\0') {
        return naula_forge_refuse_input(naula_github_flavor(), refusal, "the repository number, the commit or the check");
    }
    naula_status status = naula_forge_require_token(naula_github_flavor(), token, refusal);
    cJSON *body = status == NAULA_OK ? mark_body(check) : NULL;
    if (status != NAULA_OK || body == NULL) {
        return status != NAULA_OK ? status : NAULA_OUT_OF_MEMORY;
    }
    snprintf(route, sizeof route, "repositories/%llu/statuses/%s", (unsigned long long)number, commit);
    status = naula_github_request(host, "POST", route, token, body, FORGE_SMALL_BODY_CAPACITY, &reply, refusal);
    cJSON_Delete(body);
    naula_forge_reply_release(&reply);
    return status == NAULA_NOT_FOUND ? naula_forge_refuse_not_permitted(naula_github_flavor(), refusal) : status;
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
