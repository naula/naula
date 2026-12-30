#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "forge_common.h"
#include "naula/memory.h"
#include "naula/provider.h"
#include "provider_github_internal.h"

#define RELEASE_PAGE_CAPACITY (32u * 1024u * 1024u)
#define LARGEST_COUNT 9007199254740991.0

static naula_status refuse_malformed(naula_refusal *refusal, const char *what) {
    return naula_forge_refuse_malformed(naula_github_flavor(), refusal, what);
}

static naula_status check_name(const char *name, naula_refusal *refusal) {
    return naula_forge_is_name_segment(name) && name[0] != '-'
               ? NAULA_OK
               : naula_forge_refuse_input(naula_github_flavor(), refusal, "the account");
}

static int is_blank(const char *text) {
    return text[strspn(text, " \t\r\n\v\f")] == '\0';
}

/** Copies the text `member`, NULL for one the host has none of, and sets `fact` in `stated` when the answer has it. */
static naula_status take_text(const cJSON *json, const char *member, uint32_t fact, uint32_t *stated, char **text) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(json, member);
    if (!cJSON_IsString(item) && !cJSON_IsNull(item)) {
        return NAULA_OK;
    }
    *stated |= fact;
    if (cJSON_IsNull(item) || is_blank(item->valuestring)) {
        return NAULA_OK;
    }
    *text = naula_memory_duplicate_text(item->valuestring);
    return *text == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/** Copies the text `member`, which the item is of no use without. */
static naula_status take_needed(const cJSON *json, const char *member, const char *missing, char **text,
                                naula_refusal *refusal) {
    const char *found = naula_forge_text_member(json, member);
    if (found == NULL || is_blank(found)) {
        return refuse_malformed(refusal, missing);
    }
    *text = naula_memory_duplicate_text(found);
    return *text == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status take_address(const cJSON *json, char **address, naula_refusal *refusal) {
    const char *found = naula_forge_text_member(json, "html_url");
    if (found != NULL && strncmp(found, "https://", 8) != 0 && strncmp(found, "http://", 7) != 0) {
        return refuse_malformed(refusal, "a web address of another kind");
    }
    return take_needed(json, "html_url", "an account, a repository or a release with no web address", address, refusal);
}

static int take_flag(const cJSON *json, const char *member, int *flag) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(json, member);
    *flag = cJSON_IsTrue(item) ? 1 : 0;
    return cJSON_IsBool(item);
}

static int take_count(const cJSON *json, const char *member, uint64_t *count) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(json, member);
    if (!cJSON_IsNumber(item) || item->valuedouble < 0 || item->valuedouble > LARGEST_COUNT ||
        (double)(uint64_t)item->valuedouble != item->valuedouble) {
        return 0;
    }
    *count = (uint64_t)item->valuedouble;
    return 1;
}

static naula_account_kind kind_of(const cJSON *json) {
    const char *type = naula_forge_text_member(json, "type");
    if (type == NULL) {
        return NAULA_ACCOUNT_KIND_UNKNOWN;
    }
    return strcmp(type, "User") == 0           ? NAULA_ACCOUNT_PERSON
           : strcmp(type, "Organization") == 0 ? NAULA_ACCOUNT_ORGANIZATION
                                               : NAULA_ACCOUNT_KIND_UNKNOWN;
}

static naula_status fill_account(const cJSON *json, naula_public_account *out, naula_refusal *refusal) {
    out->kind = kind_of(json);
    if (out->kind == NAULA_ACCOUNT_KIND_UNKNOWN) {
        return refuse_malformed(refusal, "an account that is neither a person nor an organization");
    }
    naula_status status = take_needed(json, "login", "an account with no name", &out->name, refusal);
    if (status == NAULA_OK) {
        status = take_address(json, &out->address, refusal);
    }
    if (status == NAULA_OK) {
        status = take_text(json, "name", NAULA_FACT_TITLE, &out->stated, &out->title);
    }
    if (status == NAULA_OK) {
        status = take_text(json, out->kind == NAULA_ACCOUNT_PERSON ? "bio" : "description", NAULA_FACT_DESCRIPTION,
                           &out->stated, &out->description);
    }
    return status;
}

static naula_status read_account(const char *host, const char *kind, const char *account, const char *token,
                                 cJSON **json, naula_refusal *refusal) {
    char route[FORGE_ROUTE_SIZE];
    forge_reply reply;
    *json = NULL;
    snprintf(route, sizeof route, "%s/%s", kind, account);
    naula_status status =
        naula_github_request(host, NULL, route, token, NULL, FORGE_SMALL_BODY_CAPACITY, &reply, refusal);
    if (status == NAULA_OK) {
        *json = naula_forge_parse_reply(naula_github_flavor(), &reply, &status, refusal);
        naula_forge_reply_release(&reply);
    }
    return status;
}

/** @implNote `users/{name}` answers an organisation too, but without its description. */
naula_status naula_github_public_account(void *context, const char *host, const char *account,
                                         naula_account_kind kind, const char *token, naula_public_account *out,
                                         naula_refusal *refusal) {
    cJSON *json = NULL;
    (void)context;
    memset(out, 0, sizeof *out);
    naula_status status = check_name(account, refusal);
    if (status == NAULA_OK && kind != NAULA_ACCOUNT_ORGANIZATION) {
        status = read_account(host, "users", account, token, &json, refusal);
        kind = kind_of(json);
    }
    if (status == NAULA_OK && kind == NAULA_ACCOUNT_ORGANIZATION) {
        cJSON_Delete(json);
        status = read_account(host, "orgs", account, token, &json, refusal);
    }
    if (status == NAULA_OK) {
        status = fill_account(json, out, refusal);
    }
    cJSON_Delete(json);
    if (status != NAULA_OK) {
        naula_public_account_release(out);
    }
    return status;
}

/** A list that grows by one emptied item at a time. `items` holds `size` bytes for each. */
typedef struct growing_list {
    void *items;
    size_t size;
    size_t count;
    size_t capacity;
} growing_list;

static void *next_item(growing_list *list) {
    if (list->count == list->capacity) {
        size_t capacity = list->capacity == 0 ? 32 : list->capacity * 2;
        void *grown = naula_memory_reallocate(list->items, capacity * list->size);
        if (grown == NULL) {
            return NULL;
        }
        list->items = grown;
        list->capacity = capacity;
    }
    void *item = (char *)list->items + list->count++ * list->size;
    memset(item, 0, list->size);
    return item;
}

/** Reads the list `users/{account}/{rest}` or `orgs/{account}/{rest}`; `what` names its items in a refusal. */
static naula_status read_account_list(const char *host, const char *kind, const char *account, const char *rest,
                                      const char *what, const char *token, github_take_item take, growing_list *list,
                                      naula_refusal *refusal) {
    char route[FORGE_ROUTE_SIZE];
    naula_status status = check_name(account, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    snprintf(route, sizeof route, "%s/%s/%s", kind, account, rest);
    github_list asked = {host, route, token, what, account, FORGE_HISTORY_BODY_CAPACITY};
    return naula_github_read_list(&asked, take, list, refusal);
}

static naula_status take_organization(const cJSON *item, void *into, naula_refusal *refusal) {
    char **name = next_item(into);
    return name == NULL ? NAULA_OUT_OF_MEMORY
                        : take_needed(item, "login", "an organization with no name", name, refusal);
}

/** @implNote `users/{name}/orgs` lists the public memberships alone, whoever asks; `user/orgs` lists the hidden ones too. */
naula_status naula_github_public_memberships(void *context, const char *host, const char *person, const char *token,
                                             char ***names, size_t *count, naula_refusal *refusal) {
    growing_list list = {.size = sizeof(char *)};
    (void)context;
    naula_status status = read_account_list(host, "users", person, "orgs?", "organizations", token, take_organization,
                                            &list, refusal);
    if (status != NAULA_OK) {
        naula_name_list_release(list.items, list.count);
        list = (growing_list){0};
    }
    *names = list.items;
    *count = list.count;
    return status;
}

static int are_texts(const cJSON *list) {
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, list) {
        if (!cJSON_IsString(item)) {
            return 0;
        }
    }
    return cJSON_IsArray(list);
}

static naula_status take_topics(const cJSON *json, naula_public_repository *out) {
    const cJSON *topics = cJSON_GetObjectItemCaseSensitive(json, "topics");
    const cJSON *topic = NULL;
    if (!are_texts(topics)) {
        return NAULA_OK;
    }
    out->stated |= NAULA_FACT_TOPICS;
    out->topics = naula_memory_allocate(((size_t)cJSON_GetArraySize(topics) + 1) * sizeof *out->topics);
    if (out->topics == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    cJSON_ArrayForEach(topic, topics) {
        out->topics[out->topic_count] = naula_memory_duplicate_text(topic->valuestring);
        if (out->topics[out->topic_count] == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        out->topic_count++;
    }
    return NAULA_OK;
}

static naula_status take_repository(const cJSON *item, void *into, naula_refusal *refusal) {
    int is_archived = 0;
    naula_public_repository *out = next_item(into);
    if (out == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    out->repository.size = sizeof out->repository;
    naula_status status = naula_forge_fill_repository(naula_github_flavor(), item, &out->repository, refusal);
    if (status == NAULA_OK && (!take_flag(item, "archived", &is_archived) || !take_flag(item, "fork", &out->is_fork))) {
        status = refuse_malformed(refusal, "a repository that does not say whether it is archived or a fork");
    }
    if (status == NAULA_OK) {
        status = take_address(item, &out->address, refusal);
    }
    if (status == NAULA_OK) {
        status = take_text(item, "description", NAULA_FACT_DESCRIPTION, &out->stated, &out->description);
    }
    if (status == NAULA_OK) {
        out->stated |= take_count(item, "stargazers_count", &out->stars) ? NAULA_FACT_STARS : 0;
        status = take_topics(item, out);
    }
    return status;
}

naula_status naula_github_public_repositories(void *context, const char *host, const char *account,
                                              naula_account_kind kind, const char *token,
                                              naula_public_repository **out, size_t *count, naula_refusal *refusal) {
    int is_person = kind != NAULA_ACCOUNT_ORGANIZATION;
    growing_list list = {.size = sizeof(naula_public_repository)};
    (void)context;
    naula_status status = read_account_list(host, is_person ? "users" : "orgs", account,
                                            is_person ? "repos?" : "repos?type=public&", "repositories", token,
                                            take_repository, &list, refusal);
    if (status != NAULA_OK) {
        naula_public_repository_list_release(list.items, list.count);
        list = (growing_list){0};
    }
    *out = list.items;
    *count = list.count;
    return status;
}

typedef struct release_reading {
    growing_list list;
    uint64_t downloads;
} release_reading;

/** Whether `text` has the form of `2026-01-31T12:00:00Z`. */
static int is_moment(const char *text) {
    static const char form[] = "0000-00-00T00:00:00Z";
    if (text == NULL || strlen(text) != sizeof form - 1) {
        return 0;
    }
    for (size_t index = 0; index < sizeof form - 1; index++) {
        int is_right = form[index] == '0' ? text[index] >= '0' && text[index] <= '9' : text[index] == form[index];
        if (!is_right) {
            return 0;
        }
    }
    return 1;
}

static naula_status add_downloads(const cJSON *item, uint64_t *downloads, naula_refusal *refusal) {
    const cJSON *assets = cJSON_GetObjectItemCaseSensitive(item, "assets");
    const cJSON *asset = NULL;
    if (!cJSON_IsArray(assets)) {
        return refuse_malformed(refusal, "a release with no assets list");
    }
    cJSON_ArrayForEach(asset, assets) {
        uint64_t count = 0;
        if (!take_count(asset, "download_count", &count)) {
            return refuse_malformed(refusal, "an asset that does not say how often it was downloaded");
        }
        *downloads += count;
    }
    return NAULA_OK;
}

static naula_status take_release(const cJSON *item, void *into, naula_refusal *refusal) {
    release_reading *reading = into;
    int is_draft = 0;
    if (!take_flag(item, "draft", &is_draft)) {
        return refuse_malformed(refusal, "a release that does not say whether it is published");
    }
    if (is_draft) {
        return NAULA_OK;
    }
    naula_public_release *out = next_item(&reading->list);
    if (out == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    const char *published = naula_forge_text_member(item, "published_at");
    if (!is_moment(published) || !take_flag(item, "prerelease", &out->early)) {
        return refuse_malformed(refusal, "a release with no day or that does not say whether it is a pre-release");
    }
    snprintf(out->published, sizeof out->published, "%s", published);
    naula_status status = take_needed(item, "tag_name", "a release with no tag", &out->version, refusal);
    if (status == NAULA_OK) {
        status = take_address(item, &out->address, refusal);
    }
    return status == NAULA_OK ? add_downloads(item, &reading->downloads, refusal) : status;
}

naula_status naula_github_public_releases(void *context, const char *host, uint64_t number, const char *token,
                                          naula_public_releases *out, naula_refusal *refusal) {
    char route[FORGE_ROUTE_SIZE];
    release_reading reading = {{.size = sizeof(naula_public_release)}, 0};
    (void)context;
    memset(out, 0, sizeof *out);
    if (number == 0) {
        return naula_forge_refuse_input(naula_github_flavor(), refusal, "the repository number");
    }
    snprintf(route, sizeof route, "repositories/%llu/releases?", (unsigned long long)number);
    github_list asked = {host, route, token, "releases", "a repository", RELEASE_PAGE_CAPACITY};
    naula_status status = naula_github_read_list(&asked, take_release, &reading, refusal);
    out->items = reading.list.items;
    out->count = reading.list.count;
    out->downloads = reading.downloads;
    if (status != NAULA_OK) {
        naula_public_releases_release(out);
    }
    return status;
}
