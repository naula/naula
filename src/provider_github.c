#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "forge_common.h"
#include "naula/memory.h"
#include "naula/provider.h"
#include "provider_github_hooks.h"
#include "provider_github_internal.h"
#include "repository_internal.h"

#define API_ROOT_DEFAULT "https://api.github.com"
#define API_VERSION_HEADER "X-GitHub-Api-Version: 2022-11-28"
#define ACCEPT_HEADER "Accept: application/vnd.github+json"
#define ASSET_ACCEPT_HEADER "Accept: application/octet-stream"
#define ROOT_SIZE FORGE_ROOT_SIZE
#define ROUTE_SIZE FORGE_ROUTE_SIZE
#define SMALL_BODY_CAPACITY FORGE_SMALL_BODY_CAPACITY
#define FILE_BODY_CAPACITY FORGE_FILE_BODY_CAPACITY
#define HISTORY_BODY_CAPACITY FORGE_HISTORY_BODY_CAPACITY
#define URL_SIZE 2048
#define PAGE_SIZE 100u
#define PAGE_LIMIT 100u

/**
 * @implNote A 403 is `rate_limited` when `x-ratelimit-remaining` is 0, `retry-after` is sent or its message names a
 * secondary limit, `forbidden` when the budget has requests to spare, and `forbidden_or_rate_limited` only when the
 * answer said none of these. API version 2022-11-28 was read from x-github-api-version-selected on 2026-11-25.
 */
static const char *const request_headers[] = {API_VERSION_HEADER, ACCEPT_HEADER, NULL};

/** @implNote An Enterprise host states its internal repos in `visibility`, which a listed repository may lack. */
static forge_sight sight_of_repository(const cJSON *repository) {
    const cJSON *visibility = cJSON_GetObjectItemCaseSensitive(repository, "visibility");
    const char *word = cJSON_IsString(visibility) ? visibility->valuestring : "";
    if (strcmp(word, "private") == 0 || strcmp(word, "internal") == 0) {
        return FORGE_SIGHT_NARROWED;
    }
    forge_sight own = naula_forge_sight_of_private(repository);
    return own == FORGE_SIGHT_NARROWED || visibility == NULL || strcmp(word, "public") == 0 ? own : FORGE_SIGHT_UNTOLD;
}

static const forge_flavor flavor = {"GitHub", "check that the host is the GitHub host the home names", request_headers,
                                    sight_of_repository};

/** An asset route answers the asset's bytes, by a redirect to its storage, only when asked for octet-stream. */
static const char *const asset_request_headers[] = {API_VERSION_HEADER, ASSET_ACCEPT_HEADER, NULL};

static const forge_flavor asset_flavor = {"GitHub", "check that the host is the GitHub host the home names",
                                          asset_request_headers, NULL};

static char api_root_override[ROOT_SIZE];

#ifdef NAULA_TEST_HOOKS
void naula_github_use_api_root(const char *root) {
    if (root == NULL) {
        api_root_override[0] = '\0';
    } else {
        snprintf(api_root_override, sizeof api_root_override, "%s", root);
    }
}
#endif

static naula_status refuse_with(naula_refusal *refusal, naula_status status, const char *code, const char *fix,
                                const char *format, const char *subject) {
    naula_refuse(refusal, code, fix, format, subject);
    return status;
}

static naula_status build_root(const char *host, char *root, naula_refusal *refusal) {
    if (api_root_override[0] != '\0') {
        snprintf(root, ROOT_SIZE, "%s", api_root_override);
        return NAULA_OK;
    }
    if (host == NULL || strcmp(host, "github.com") == 0) {
        snprintf(root, ROOT_SIZE, "%s", API_ROOT_DEFAULT);
        return NAULA_OK;
    }
    if (!naula_forge_is_host_text(host)) {
        return naula_forge_refuse_input(&flavor, refusal, "the host");
    }
    snprintf(root, ROOT_SIZE, "https://%s/api/v3", host);
    return NAULA_OK;
}

const forge_flavor *naula_github_flavor(void) {
    return &flavor;
}

static naula_status github_send(const forge_flavor *sent_as, const char *host, const char *method, const char *route,
                                const char *token, const cJSON *body, size_t capacity, forge_reply *reply,
                                naula_refusal *refusal) {
    char root[ROOT_SIZE];
    char url[URL_SIZE];
    memset(reply, 0, sizeof *reply);
    naula_status status = build_root(host, root, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (snprintf(url, sizeof url, "%s/%s", root, route) >= (int)sizeof url) {
        return naula_forge_refuse_input(sent_as, refusal, "the request address (too long)");
    }
    return naula_forge_send(sent_as, method, url, token, body, capacity, reply, refusal);
}

naula_status naula_github_request(const char *host, const char *method, const char *route, const char *token,
                                  const cJSON *body, size_t capacity, forge_reply *reply, naula_refusal *refusal) {
    return github_send(&flavor, host, method, route, token, body, capacity, reply, refusal);
}

static naula_status github_get(const char *host, const char *route, const char *token, size_t capacity,
                               forge_reply *reply, naula_refusal *refusal) {
    return naula_github_request(host, NULL, route, token, NULL, capacity, reply, refusal);
}

static const forge_silence silence_of_a_lookup = {0, 0};

static naula_status github_lookup(void *context, const char *host, uint64_t number, const char *token,
                                  naula_repository *out, naula_refusal *refusal) {
    char route[ROUTE_SIZE];
    forge_reply reply;
    (void)context;
    if (!naula_repository_covers_first_shape(out) || number == 0) {
        return naula_forge_refuse_input(&flavor, refusal, "the repository number or the result struct");
    }
    snprintf(route, sizeof route, "repositories/%llu", (unsigned long long)number);
    naula_status status = github_get(host, route, token, SMALL_BODY_CAPACITY, &reply, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    cJSON *json = naula_forge_parse_reply(&flavor, &reply, &status, refusal);
    uint64_t echoed = 0;
    if (json != NULL && !naula_forge_read_exact_number(json, "id", &echoed)) {
        status = naula_forge_refuse_malformed(&flavor, refusal, "a repository with no number that can be read exactly");
    } else if (json != NULL && echoed != number) {
        status = refuse_with(refusal, NAULA_REFUSED, "number_mismatch", "check the number in the id",
                             "GitHub answered another repository than the one asked for (%s)", route);
    } else if (json != NULL) {
        status = naula_forge_fill_repository(&flavor, json, &silence_of_a_lookup, out, refusal);
    }
    if (status == NAULA_OK) {
        out->etag = reply.etag;
        reply.etag = NULL;
    }
    cJSON_Delete(json);
    naula_forge_reply_release(&reply);
    return status;
}

static naula_status github_find(void *context, const char *host, const char *account, const char *name,
                                const char *token, uint64_t *number, naula_refusal *refusal) {
    char route[ROUTE_SIZE];
    forge_reply reply;
    naula_refusal absent;
    (void)context;
    if (!naula_forge_is_name_segment(account) || !naula_forge_is_name_segment(name)) {
        return naula_forge_refuse_input(&flavor, refusal, "the account or the name");
    }
    *number = 0;
    memset(&absent, 0, sizeof absent);
    absent.size = sizeof absent;
    snprintf(route, sizeof route, "repos/%s/%s", account, name);
    naula_status status = github_get(host, route, token, SMALL_BODY_CAPACITY, &reply, &absent);
    if (status == NAULA_NOT_FOUND) {
        return NAULA_OK;
    }
    if (status != NAULA_OK) {
        if (refusal != NULL) {
            *refusal = absent;
        }
        return status;
    }
    cJSON *json = naula_forge_parse_reply(&flavor, &reply, &status, refusal);
    if (json != NULL && !naula_forge_read_exact_number(json, "id", number)) {
        status = naula_forge_refuse_malformed(&flavor, refusal, "a repository with no number that can be read exactly");
    } else if (json != NULL && !naula_forge_answers_to_the_name(json, account, name)) {
        *number = 0;
    }
    cJSON_Delete(json);
    naula_forge_reply_release(&reply);
    return status;
}

static int base64_value(char character) {
    if (character >= 'A' && character <= 'Z') {
        return character - 'A';
    }
    if (character >= 'a' && character <= 'z') {
        return character - 'a' + 26;
    }
    if (character >= '0' && character <= '9') {
        return character - '0' + 52;
    }
    return character == '+' ? 62 : (character == '/' ? 63 : -1);
}

static int decode_base64(const char *text, uint8_t *out, size_t *length) {
    uint32_t accumulator = 0;
    int bits = 0;
    size_t written = 0;
    for (const char *at = text; *at != '\0' && *at != '='; at++) {
        if (*at == '\n' || *at == '\r') {
            continue;
        }
        int value = base64_value(*at);
        if (value < 0) {
            return 0;
        }
        accumulator = (accumulator << 6) | (uint32_t)value;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[written++] = (uint8_t)((accumulator >> bits) & 0xFF);
        }
    }
    *length = written;
    return 1;
}

static naula_status decode_file(const cJSON *json, uint8_t **bytes, size_t *length, naula_refusal *refusal) {
    const char *type = naula_forge_text_member(json, "type");
    const char *encoding = naula_forge_text_member(json, "encoding");
    const char *content = naula_forge_text_member(json, "content");
    if (type == NULL || strcmp(type, "file") != 0) {
        return refuse_with(refusal, NAULA_REFUSED, "not_a_file", "name a file, not a folder or a link",
                           "the path is %s, not a file", type == NULL ? "something else" : type);
    }
    if (encoding == NULL || strcmp(encoding, "base64") != 0 || content == NULL) {
        return refuse_with(refusal, NAULA_REFUSED, "file_too_large", "read only files GitHub's contents API inlines (1 MB)",
                           "the file arrived as %s", encoding == NULL ? "no inline content" : encoding);
    }
    *bytes = naula_memory_allocate(strlen(content) / 4 * 3 + 3);
    if (*bytes == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    if (!decode_base64(content, *bytes, length)) {
        naula_memory_release(*bytes);
        *bytes = NULL;
        return naula_forge_refuse_malformed(&flavor, refusal, "file content that is not base64");
    }
    return NAULA_OK;
}

static naula_status build_file_route(uint64_t number, const char *ref, const char *path, char *route,
                                     naula_refusal *refusal) {
    char encoded_path[ROUTE_SIZE / 2];
    char encoded_ref[ROUTE_SIZE / 4];
    if (path == NULL || path[0] == '\0' || naula_forge_encode_text(path, 1, encoded_path, sizeof encoded_path) == 0) {
        return naula_forge_refuse_input(&flavor, refusal, "the path");
    }
    if (ref == NULL) {
        snprintf(route, ROUTE_SIZE, "repositories/%llu/contents/%s", (unsigned long long)number, encoded_path);
        return NAULA_OK;
    }
    if (ref[0] == '\0' || naula_forge_encode_text(ref, 0, encoded_ref, sizeof encoded_ref) == 0) {
        return naula_forge_refuse_input(&flavor, refusal, "the ref");
    }
    snprintf(route, ROUTE_SIZE, "repositories/%llu/contents/%s?ref=%s", (unsigned long long)number, encoded_path,
             encoded_ref);
    return NAULA_OK;
}

naula_status naula_github_still_the_same_number(const char *host, uint64_t number, const char *token,
                                               naula_refusal *refusal) {
    naula_repository repository;
    memset(&repository, 0, sizeof repository);
    repository.size = sizeof repository;
    naula_status status = github_lookup(NULL, host, number, token, &repository, refusal);
    naula_repository_release(&repository);
    return status;
}

naula_status naula_github_settle_missing(const char *host, uint64_t number, const char *token, const char *code,
                                         const char *what, const char *fix, naula_refusal *refusal) {
    naula_status status = naula_github_still_the_same_number(host, number, token, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    return refuse_with(refusal, NAULA_REFUSED, code, fix, "the repository has no %s asked for", what);
}

static naula_status github_read_file(void *context, const char *host, uint64_t number, const char *ref,
                                     const char *path, const char *token, uint8_t **bytes, size_t *length,
                                     naula_refusal *refusal) {
    char route[ROUTE_SIZE];
    forge_reply reply;
    (void)context;
    *bytes = NULL;
    *length = 0;
    naula_status status = number == 0 ? naula_forge_refuse_input(&flavor, refusal, "the repository number")
                                      : build_file_route(number, ref, path, route, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    status = github_get(host, route, token, FILE_BODY_CAPACITY, &reply, refusal);
    if (status == NAULA_NOT_FOUND) {
        return naula_github_settle_missing(host, number, token, "missing_file_or_ref", "file or ref",
                                           "check the path and the ref exist in the repository", refusal);
    }
    if (status != NAULA_OK) {
        return status;
    }
    cJSON *json = naula_forge_parse_reply(&flavor, &reply, &status, refusal);
    if (json != NULL) {
        status = cJSON_IsObject(json) ? decode_file(json, bytes, length, refusal)
                                      : refuse_with(refusal, NAULA_REFUSED, "not_a_file", "name a file, not a folder",
                                                    "the path %s is a folder", path);
    }
    cJSON_Delete(json);
    naula_forge_reply_release(&reply);
    if (status == NAULA_OK) {
        status = naula_github_still_the_same_number(host, number, token, refusal);
        if (status != NAULA_OK) {
            naula_memory_release(*bytes);
            *bytes = NULL;
            *length = 0;
        }
    }
    return status;
}

static int is_contained_status(const char *status) {
    return strcmp(status, "ahead") == 0 || strcmp(status, "identical") == 0;
}

static naula_status github_contains(void *context, const char *host, uint64_t number, const char *ref,
                                    const char *commit, const char *token, int *contained, naula_refusal *refusal) {
    char route[ROUTE_SIZE];
    char encoded_ref[ROUTE_SIZE / 2];
    forge_reply reply;
    (void)context;
    *contained = 0;
    if (number == 0 || commit == NULL || !naula_forge_is_commit_text(commit) || ref == NULL || ref[0] == '\0' ||
        ref[0] == '-' || naula_forge_encode_text(ref, 1, encoded_ref, sizeof encoded_ref) == 0) {
        return naula_forge_refuse_input(&flavor, refusal, "the number, the commit or the ref");
    }
    snprintf(route, sizeof route, "repositories/%llu/compare/%s...%s?per_page=1", (unsigned long long)number, commit,
             encoded_ref);
    naula_status status = github_get(host, route, token, HISTORY_BODY_CAPACITY, &reply, refusal);
    if (status == NAULA_NOT_FOUND) {
        return naula_github_settle_missing(host, number, token, "missing_commit_or_ref", "commit or ref",
                                           "check the commit and the branch exist in the repository", refusal);
    }
    if (status != NAULA_OK) {
        return status;
    }
    cJSON *json = naula_forge_parse_reply(&flavor, &reply, &status, refusal);
    const char *relation = json == NULL ? NULL : naula_forge_text_member(json, "status");
    if (json != NULL && relation == NULL) {
        status = naula_forge_refuse_malformed(&flavor, refusal, "a comparison with no status");
    } else if (relation != NULL) {
        *contained = is_contained_status(relation);
    }
    cJSON_Delete(json);
    naula_forge_reply_release(&reply);
    return status;
}

static naula_status github_commit(void *context, const char *host, uint64_t number, const char *ref,
                                  const char *token, naula_commit *out, naula_refusal *refusal) {
    char route[ROUTE_SIZE];
    char encoded_ref[ROUTE_SIZE / 2];
    forge_reply reply;
    (void)context;
    if (number == 0 || ref == NULL || ref[0] == '\0' || ref[0] == '-' ||
        naula_forge_encode_text(ref, 1, encoded_ref, sizeof encoded_ref) == 0) {
        return naula_forge_refuse_input(&flavor, refusal, "the number or the ref");
    }
    snprintf(route, sizeof route, "repositories/%llu/commits/%s", (unsigned long long)number, encoded_ref);
    naula_status status = github_get(host, route, token, HISTORY_BODY_CAPACITY, &reply, refusal);
    if (status == NAULA_NOT_FOUND || (status == NAULA_REFUSED && strcmp(refusal->code, "refused_by_validation") == 0)) {
        return naula_github_settle_missing(host, number, token, "missing_commit_or_ref", "commit or ref",
                                           "check the commit or the branch exists in the repository", refusal);
    }
    if (status != NAULA_OK) {
        return status;
    }
    cJSON *json = naula_forge_parse_reply(&flavor, &reply, &status, refusal);
    if (json != NULL) {
        status = naula_forge_read_commit(&flavor, json, out, refusal);
    }
    cJSON_Delete(json);
    naula_forge_reply_release(&reply);
    return status;
}

/** Appends one page of `listing`, a route that ends where its next query member goes. */
static naula_status read_page(const char *host, const char *listing, unsigned page, const char *token,
                              forge_repository_list *list, size_t *page_count, naula_refusal *refusal) {
    char route[ROUTE_SIZE];
    forge_reply reply;
    *page_count = 0;
    snprintf(route, sizeof route, "%sper_page=%u&page=%u", listing, PAGE_SIZE, page);
    naula_status status = github_get(host, route, token, HISTORY_BODY_CAPACITY, &reply, refusal);
    if (status == NAULA_OK) {
        status = naula_forge_append_page(&flavor, list, &reply, page_count, refusal);
        naula_forge_reply_release(&reply);
    }
    return status;
}

static int holds_page(const forge_repository_list *list, unsigned page, const forge_repository_list *again) {
    const naula_repository *first = &list->items[(size_t)(page - 1) * PAGE_SIZE];
    for (size_t index = 0; index < again->count; index++) {
        if (again->count != PAGE_SIZE || first[index].number != again->items[index].number) {
            return 0;
        }
    }
    return again->count == PAGE_SIZE;
}

/**
 * Reads every full page before `last` again. Pages are counted by place, so a repository deleted, made or renamed
 * while they are read can move another onto a page already read, and the listing would lack it without a word.
 */
static naula_status check_unchanged(const char *host, const char *listing, const char *account, unsigned last,
                                    const char *token, const forge_repository_list *list, naula_refusal *refusal) {
    for (unsigned page = 1; page < last; page++) {
        forge_repository_list again = {NULL, 0, 0};
        size_t page_count = 0;
        naula_status status = read_page(host, listing, page, token, &again, &page_count, refusal);
        int same = status == NAULA_OK && holds_page(list, page, &again);
        naula_repository_list_release(again.items, again.count);
        if (status != NAULA_OK) {
            return status;
        }
        if (!same) {
            return refuse_with(refusal, NAULA_REFUSED, "listing_changed", "run again",
                               "the repositories of %s changed while they were listed", account);
        }
    }
    return NAULA_OK;
}

static naula_status read_pages(const char *host, const char *listing, const char *account, const char *token,
                               forge_repository_list *list, naula_refusal *refusal) {
    for (unsigned page = 1; page <= PAGE_LIMIT; page++) {
        size_t page_count = 0;
        naula_status status = read_page(host, listing, page, token, list, &page_count, refusal);
        if (status != NAULA_OK) {
            return status;
        }
        if (page_count < PAGE_SIZE) {
            return check_unchanged(host, listing, account, page, token, list, refusal);
        }
    }
    return refuse_with(refusal, NAULA_REFUSED, "too_many_repositories", "list a smaller account",
                       "%s holds more repositories than are listed", account);
}

/**
 * Lists a user's repositories. `users/{user}/repos` answers the public ones whoever asks, so the token's own user is
 * listed from `user/repos`, the one route that holds the private ones.
 */
static naula_status read_user_pages(const char *host, const char *account, const char *token,
                                    forge_repository_list *list, naula_refusal *refusal) {
    char listing[ROUTE_SIZE / 2];
    github_person person;
    memset(&person, 0, sizeof person);
    if (token != NULL && !naula_github_is_app_token(token)) {
        naula_status status = naula_github_read_person(host, account, token, &person, refusal);
        if (status != NAULA_OK) {
            return status;
        }
    }
    if (person.own && person.states_scopes && !person.sees_private) {
        return refuse_with(refusal, NAULA_REFUSED, "listing_incomplete", "give a token with the repo scope",
                           "the token of %s may not see its private repositories, so a listing would lack them",
                           account);
    }
    if (person.own) {
        return read_pages(host, "user/repos?affiliation=owner&sort=created&direction=asc&", account, token, list,
                          refusal);
    }
    snprintf(listing, sizeof listing, "users/%s/repos?", account);
    return read_pages(host, listing, account, token, list, refusal);
}

static naula_status github_list_repos(void *context, const char *host, const char *account, const char *token,
                                      naula_repository **out, size_t *count, naula_refusal *refusal) {
    forge_repository_list list = {NULL, 0, 0};
    char listing[ROUTE_SIZE / 2];
    naula_refusal absent;
    (void)context;
    *out = NULL;
    *count = 0;
    if (!naula_forge_is_name_segment(account)) {
        return naula_forge_refuse_input(&flavor, refusal, "the account");
    }
    memset(&absent, 0, sizeof absent);
    absent.size = sizeof absent;
    snprintf(listing, sizeof listing, "orgs/%s/repos?", account);
    naula_status status = read_pages(host, listing, account, token, &list, &absent);
    if (status == NAULA_NOT_FOUND) {
        naula_repository_list_release(list.items, list.count);
        list = (forge_repository_list){NULL, 0, 0};
        status = read_user_pages(host, account, token, &list, refusal);
    } else if (status != NAULA_OK && refusal != NULL) {
        *refusal = absent;
    }
    if (status != NAULA_OK) {
        naula_repository_list_release(list.items, list.count);
        return status;
    }
    *out = list.items;
    *count = list.count;
    return NAULA_OK;
}

static naula_status read_release(const char *host, uint64_t number, const char *tag, const char *token,
                                 cJSON **release, naula_refusal *refusal) {
    char suffix[ROUTE_SIZE / 2];
    char route[ROUTE_SIZE];
    forge_reply reply;
    *release = NULL;
    if (!naula_forge_release_route(tag, suffix, sizeof suffix)) {
        return naula_forge_refuse_input(&flavor, refusal, "the tag");
    }
    snprintf(route, sizeof route, "repositories/%llu/%s", (unsigned long long)number, suffix);
    naula_status status = github_get(host, route, token, SMALL_BODY_CAPACITY, &reply, refusal);
    if (status == NAULA_NOT_FOUND) {
        return naula_github_settle_missing(host, number, token, "missing_release", "release",
                                           "publish a release, or name a tag the repository has", refusal);
    }
    if (status == NAULA_OK) {
        *release = naula_forge_parse_release(&flavor, &reply, &status, refusal);
        naula_forge_reply_release(&reply);
    }
    return status;
}

/** The asset by its id under the repository's number, so the token goes to the API alone and no name is read. */
static naula_status read_asset(const char *host, uint64_t number, const cJSON *asset, const char *token,
                               naula_release_index *out, naula_refusal *refusal) {
    char route[ROUTE_SIZE];
    forge_reply reply;
    uint64_t asset_id = 0;
    if (!naula_forge_read_exact_number(asset, "id", &asset_id)) {
        return naula_forge_refuse_malformed(&flavor, refusal, "an asset with no number that can be read exactly");
    }
    snprintf(route, sizeof route, "repositories/%llu/releases/assets/%llu", (unsigned long long)number,
             (unsigned long long)asset_id);
    naula_status status = github_send(&asset_flavor, host, NULL, route, token, NULL, FORGE_INDEX_BODY_CAPACITY, &reply,
                                      refusal);
    if (status == NAULA_NOT_FOUND) {
        return naula_github_settle_missing(host, number, token, "missing_index", "index asset",
                                           "publish the index with the release again", refusal);
    }
    if (status == NAULA_OK) {
        status = naula_forge_keep_release_index(&flavor, &reply, asset, out, refusal);
        naula_forge_reply_release(&reply);
    }
    return status;
}

static naula_status github_release_index(void *context, const char *host, uint64_t number, const char *tag,
                                         const char *asset, const char *token, naula_release_index *out,
                                         naula_refusal *refusal) {
    cJSON *release = NULL;
    (void)context;
    naula_status status = naula_forge_check_release_request(&flavor, number, tag, asset, out, refusal);
    if (status == NAULA_OK) {
        status = read_release(host, number, tag, token, &release, refusal);
    }
    const cJSON *found = status == NAULA_OK ? naula_forge_release_asset(&flavor, release, asset, &status, refusal)
                                            : NULL;
    if (found != NULL) {
        status = read_asset(host, number, found, token, out, refusal);
    }
    cJSON_Delete(release);
    return status;
}

static naula_status github_describe(void *context, uint32_t *supported, int *anonymous_lookup) {
    (void)context;
    *supported = NAULA_OP_LOOKUP | NAULA_OP_FIND | NAULA_OP_READ_FILE | NAULA_OP_CONTAINS | NAULA_OP_COMMIT |
                 NAULA_OP_LIST_REPOS | NAULA_OP_RELEASE_INDEX | NAULA_OP_CREATE | NAULA_OP_RENAME | NAULA_OP_TRANSFER |
                 NAULA_OP_ARCHIVE | NAULA_OP_READ_METADATA | NAULA_OP_WRITE_METADATA | NAULA_OP_ACCOUNT_ROLE |
                 NAULA_OP_READ_CHECKS | NAULA_OP_RERUN;
    *anonymous_lookup = 1;
    return NAULA_OK;
}

static const naula_provider github_provider = {sizeof(naula_provider), "github",
                                               NULL,                   github_describe,
                                               github_lookup,          github_find,
                                               github_read_file,       github_contains,
                                               github_commit,          github_list_repos,
                                               github_release_index,   naula_github_create,
                                               naula_github_rename,    naula_github_transfer,
                                               naula_github_archive,   naula_github_read_metadata,
                                               naula_github_write_metadata,
                                               naula_github_account_role,
                                               naula_github_create_account,
                                               naula_github_rename_account,
                                               naula_github_read_checks,
                                               naula_github_rerun,
                                               naula_github_listing_may_hide,
                                               NULL};

const naula_provider *naula_provider_github(void) {
    return &github_provider;
}
