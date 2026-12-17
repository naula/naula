#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "forge_common.h"
#include "naula/memory.h"
#include "naula/provider.h"
#include "provider_gitea_internal.h"

#define PAGE_SIZE 50u
#define PAGE_LIMIT 200u
#define PUSH_ENDING "(push)"
#define READ_LIMIT 3u

/**
 * An address as a whole one: Forgejo answers its own runs as a path on the host (measured 2026-12-16 on codeberg.org).
 * NULL in *whole for a status that names none.
 */
static naula_status whole_address(const gitea_target *at, const char *address, char **whole) {
    *whole = NULL;
    if (address == NULL || address[0] == '\0') {
        return NAULA_OK;
    }
    const char *start = address[0] == '/' ? "https://" : "";
    const char *host = address[0] == '/' ? at->host : "";
    size_t capacity = strlen(start) + strlen(host) + strlen(address) + 1;
    *whole = naula_memory_allocate(capacity);
    if (*whole == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    snprintf(*whole, capacity, "%s%s%s", start, host, address);
    return NAULA_OK;
}

/** Cuts the `(push)` a context ends in and answers whether it did; a context that is nothing else stays whole. */
static int cut_push_ending(char *context) {
    size_t length = strlen(context);
    size_t ending = strlen(PUSH_ENDING);
    if (length < ending || strcmp(context + length - ending, PUSH_ENDING) != 0) {
        return 0;
    }
    length -= ending;
    while (length > 0 && context[length - 1] == ' ') {
        length--;
    }
    if (length > 0) {
        context[length] = '\0';
    }
    return 1;
}

/** The statuses of one reading, and whether the host's list moved under it. */
typedef struct status_reading {
    forge_check_list list;
    int moved;
} status_reading;

static int is_listed(const forge_check_list *list, const naula_check *check) {
    for (size_t index = 0; index < list->count; index++) {
        if (list->items[index].is_push == check->is_push &&
            strcmp(list->items[index].workflow, check->workflow) == 0) {
            return 1;
        }
    }
    return 0;
}

/**
 * @implNote Gitea before 1.25 and Forgejo to 11.0 post a skipped job as `success` and say otherwise in the description
 * alone, `Has been skipped`; Gitea's main branch writes `Skipped` (read in `services/actions/commit_status.go` at v1.20.0
 * to v1.25.0 and on both main branches, 2026-12-17).
 */
static naula_check_state state_of_status(const char *state, const char *description) {
    naula_check_state stated = naula_forge_status_state(state);
    int says_skipped = description != NULL &&
                       (strcmp(description, "Has been skipped") == 0 || strcmp(description, "Skipped") == 0);
    return stated == NAULA_CHECK_PASSED && says_skipped ? NAULA_CHECK_SKIPPED : stated;
}

static naula_status add_status(const gitea_target *at, const cJSON *item, status_reading *reading,
                               naula_refusal *refusal) {
    const char *context = naula_forge_text_member(item, "context");
    const char *state = naula_forge_text_member(item, "status");
    naula_check check;
    if (context == NULL || state == NULL) {
        return naula_forge_refuse_malformed(&at->edition->flavor, refusal, "a commit status with no context or no status");
    }
    memset(&check, 0, sizeof check);
    check.attempt = 1;
    check.state = state_of_status(state, naula_forge_text_member(item, "description"));
    naula_status status = whole_address(at, naula_forge_text_member(item, "target_url"), &check.url);
    check.workflow = status == NAULA_OK ? naula_memory_duplicate_text(context) : NULL;
    if (check.workflow == NULL) {
        status = NAULA_OUT_OF_MEMORY;
    } else {
        check.is_push = cut_push_ending(check.workflow);
        reading->moved = reading->moved || is_listed(&reading->list, &check);
        status = naula_forge_add_check(&reading->list, &check);
    }
    naula_memory_release(check.workflow);
    naula_memory_release(check.url);
    return status;
}

static naula_status add_page(const gitea_target *at, const char *route, status_reading *reading, size_t *page_count,
                             naula_refusal *refusal) {
    forge_reply reply;
    const forge_flavor *flavor = &at->edition->flavor;
    *page_count = 0;
    naula_status status = naula_gitea_request(at, NULL, route, NULL, FORGE_HISTORY_BODY_CAPACITY, &reply, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    cJSON *json = naula_forge_parse_reply(flavor, &reply, &status, refusal);
    naula_forge_reply_release(&reply);
    const cJSON *statuses = cJSON_GetObjectItemCaseSensitive(json, "statuses");
    if (json != NULL && !cJSON_IsArray(statuses) && !cJSON_IsNull(statuses)) {
        status = naula_forge_refuse_malformed(flavor, refusal, "a combined status with no list of statuses");
    }
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, statuses) {
        if (status == NAULA_OK) {
            status = add_status(at, item, reading, refusal);
            (*page_count)++;
        }
    }
    cJSON_Delete(json);
    return status;
}

/** Reads pages until an empty one, since a host clamps `limit` to its own and counts only the page it answers. */
static naula_status add_statuses(const gitea_target *at, const char *prefix, const char *commit,
                                 status_reading *reading, naula_refusal *refusal) {
    for (unsigned page = 1; page <= PAGE_LIMIT; page++) {
        char route[FORGE_ROUTE_SIZE];
        size_t page_count = 0;
        snprintf(route, sizeof route, "%s/commits/%s/status?limit=%u&page=%u", prefix, commit, PAGE_SIZE, page);
        naula_status status = add_page(at, route, reading, &page_count, refusal);
        if (status != NAULA_OK || page_count == 0) {
            return status;
        }
    }
    naula_refuse(refusal, "too_many_checks", "judge the commit on the host's website",
                 "the commit holds more statuses than are read");
    return NAULA_REFUSED;
}

/**
 * Reads the list until it stood still for a whole reading.
 *
 * @implNote The host orders it by the newest status, so a context that reports between two pages moves to the first
 * one unseen and pushes a context already read onto the next: one answered twice says another may be missing.
 */
static naula_status settle_statuses(const gitea_target *at, const char *prefix, const char *commit,
                                    forge_check_list *list, naula_refusal *refusal) {
    for (unsigned attempt = 0; attempt < READ_LIMIT; attempt++) {
        status_reading reading = {{NULL, 0, 0}, 0};
        naula_status status = add_statuses(at, prefix, commit, &reading, refusal);
        if (status == NAULA_OK && !reading.moved) {
            *list = reading.list;
            return NAULA_OK;
        }
        naula_check_list_release(reading.list.items, reading.list.count);
        if (status != NAULA_OK) {
            return status;
        }
    }
    naula_refuse(refusal, "checks_moving", "read them again in a moment",
                 "%s changed the commit's statuses while they were read", at->edition->flavor.label);
    return NAULA_REFUSED;
}

/** @implNote A commit the host does not hold is answered 200 with no statuses, so without any the commit itself is read. */
static naula_status read_statuses(const gitea_target *at, const char *prefix, const char *commit,
                                  forge_check_list *list, naula_refusal *refusal) {
    naula_commit held;
    naula_status status = settle_statuses(at, prefix, commit, list, refusal);
    memset(&held, 0, sizeof held);
    held.size = sizeof held;
    return status == NAULA_OK && list->count == 0 ? naula_gitea_read_commit(at, prefix, commit, &held, refusal) : status;
}

naula_status naula_gitea_read_checks(void *context, const char *host, uint64_t number, const char *commit,
                                     const char *token, naula_check **out, size_t *count, naula_refusal *refusal) {
    char prefix[FORGE_ROUTE_SIZE / 4];
    gitea_target at = {context, host, number, token};
    forge_check_list list = {NULL, 0, 0};
    naula_repository repository = naula_gitea_fresh_repository();
    *out = NULL;
    *count = 0;
    if (number == 0 || !naula_forge_is_whole_commit(commit)) {
        return naula_forge_refuse_input(&at.edition->flavor, refusal, "the repository number or the commit");
    }
    naula_status status = naula_gitea_lookup(&at, &repository, refusal);
    if (status == NAULA_OK && !naula_gitea_repository_prefix(&repository, prefix, sizeof prefix)) {
        status = naula_forge_refuse_input(&at.edition->flavor, refusal, "the repository names");
    }
    if (status == NAULA_OK) {
        status = naula_gitea_require_version(&at, refusal);
    }
    if (status == NAULA_OK) {
        status = read_statuses(&at, prefix, commit, &list, refusal);
        status = naula_gitea_settle_read(&at, &repository, status, &naula_gitea_missing_commit_or_ref, refusal);
    }
    naula_repository_release(&repository);
    return naula_forge_hand_over_checks(status, &list, out, count);
}

naula_status naula_gitea_rerun(void *context, const char *host, uint64_t number, uint64_t check, const char *token,
                               naula_refusal *refusal) {
    const gitea_edition *edition = context;
    (void)host;
    (void)number;
    (void)check;
    (void)token;
    return naula_forge_refuse_unsupported(&edition->flavor, refusal, "running a check again",
                                          "run the workflow again on the host's website");
}
