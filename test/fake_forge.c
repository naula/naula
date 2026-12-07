#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "download/sha256.h"
#include "fake_forge.h"
#include "naula/memory.h"

#define FAKE_REPO_LIMIT 128
#define FAKE_COMMIT_LIMIT 256
#define FAKE_TEXT_LIMIT 64
#define FAKE_TEXT_SIZE 8192
#define FAKE_LOG_SIZE 65536

typedef struct fake_commit {
    char id[65];
    char first_parent[65];
    char second_parent[65];
    const char *file;
} fake_commit;

typedef struct fake_forge {
    fake_repo repos[FAKE_REPO_LIMIT];
    size_t repo_count;
    fake_commit commits[FAKE_COMMIT_LIMIT];
    size_t commit_count;
    char texts[FAKE_TEXT_LIMIT][FAKE_TEXT_SIZE];
    size_t text_count;
    char log[FAKE_LOG_SIZE];
    size_t log_length;
    int wrong_tokens;
} fake_forge;

static fake_forge forge;

static void require(int condition, const char *what) {
    if (!condition) {
        fprintf(stderr, "the fake forge is full: %s\n", what);
        abort();
    }
}

void fake_forge_reset(void) {
    memset(&forge, 0, sizeof forge);
    fake_root();
}

static void note(const char *format, ...) {
    va_list arguments;
    va_start(arguments, format);
    int written = vsnprintf(forge.log + forge.log_length, sizeof forge.log - forge.log_length, format, arguments);
    va_end(arguments);
    if (written > 0 && forge.log_length + (size_t)written + 1 < sizeof forge.log) {
        forge.log_length += (size_t)written;
        forge.log[forge.log_length++] = '\n';
        forge.log[forge.log_length] = '\0';
    }
}

const char *fake_forge_log(void) {
    return forge.log;
}

void fake_forge_forget_log(void) {
    forge.log[0] = '\0';
    forge.log_length = 0;
}

int fake_forge_wrong_tokens(void) {
    return forge.wrong_tokens;
}

static fake_commit *commit_by_id(const char *id) {
    for (size_t index = 0; id != NULL && index < forge.commit_count; index++) {
        if (strcmp(forge.commits[index].id, id) == 0) {
            return &forge.commits[index];
        }
    }
    return NULL;
}

static const char *add_commit(const char *id, const char *first, const char *second, const char *file) {
    fake_commit *existing = commit_by_id(id);
    if (existing != NULL) {
        return existing->id;
    }
    require(forge.commit_count < FAKE_COMMIT_LIMIT, "commits");
    fake_commit *made = &forge.commits[forge.commit_count++];
    snprintf(made->id, sizeof made->id, "%s", id);
    snprintf(made->first_parent, sizeof made->first_parent, "%s", first == NULL ? "" : first);
    snprintf(made->second_parent, sizeof made->second_parent, "%s", second == NULL ? "" : second);
    made->file = file;
    return made->id;
}

const char *fake_root_of(const char *id) {
    return add_commit(id, NULL, NULL, NULL);
}

const char *fake_root(void) {
    fake_commit *found = commit_by_id(X);
    return found != NULL ? found->id : add_commit(X, NULL, NULL, NULL);
}

static void id_of(const char *label, char id[65], int wide) {
    download_sha256 hash;
    char hex[DOWNLOAD_SHA256_HEX_SIZE];
    download_sha256_start(&hash);
    download_sha256_add(&hash, (const uint8_t *)label, strlen(label));
    download_sha256_hex(&hash, hex);
    snprintf(id, 65, "%.*s", wide ? 64 : 40, hex);
}

const char *fake_grow(const char *label, const char *parent, const char *file) {
    char id[65];
    id_of(label, id, parent != NULL && strlen(parent) == 64);
    return add_commit(id, parent, NULL, file);
}

const char *fake_merge(const char *label, const char *first, const char *second, const char *file) {
    char id[65];
    id_of(label, id, strlen(first) == 64);
    return add_commit(id, first, second, file);
}

/** Whether `from` reaches `target` through any parents. */
static int reaches(const char *from, const char *target) {
    const char *stack[FAKE_COMMIT_LIMIT * 2];
    size_t depth = 0;
    stack[depth++] = from;
    unsigned char seen[FAKE_COMMIT_LIMIT];
    memset(seen, 0, sizeof seen);
    while (depth > 0) {
        const char *at = stack[--depth];
        if (at == NULL || at[0] == '\0') {
            continue;
        }
        if (strcmp(at, target) == 0) {
            return 1;
        }
        fake_commit *found = commit_by_id(at);
        if (found == NULL || seen[found - forge.commits]) {
            continue;
        }
        seen[found - forge.commits] = 1;
        stack[depth++] = found->first_parent;
        stack[depth++] = found->second_parent;
    }
    return 0;
}

fake_repo *fake_add_repo(const char *host, uint64_t number, const char *account, const char *name, const char *tip) {
    require(forge.repo_count < FAKE_REPO_LIMIT, "repos");
    fake_repo *repo = &forge.repos[forge.repo_count++];
    memset(repo, 0, sizeof *repo);
    repo->host = host;
    repo->number = number;
    repo->account = account;
    repo->name = name;
    repo->default_branch = "main";
    repo->development = tip;
    return repo;
}

static int same_host(const char *left, const char *right) {
    if (left == NULL || right == NULL) {
        return left == right;
    }
    return strcmp(left, right) == 0;
}

fake_repo *fake_find_repo(const char *host, uint64_t number) {
    for (size_t index = 0; index < forge.repo_count; index++) {
        if (same_host(forge.repos[index].host, host) && forge.repos[index].number == number) {
            return &forge.repos[index];
        }
    }
    return NULL;
}

const char *fake_repo_file(const char *name, const char *homes, const char *stated_id) {
    require(forge.text_count < FAKE_TEXT_LIMIT, "texts");
    char *text = forge.texts[forge.text_count++];
    int length = snprintf(text, FAKE_TEXT_SIZE, "{\"format\":2,\"name\":\"%s\",\"importName\":\"%s\"", name, name);
    if (homes != NULL) {
        length += snprintf(text + length, FAKE_TEXT_SIZE - (size_t)length, ",\"homes\":[%s]", homes);
    }
    if (stated_id != NULL) {
        length += snprintf(text + length, FAKE_TEXT_SIZE - (size_t)length, ",\"id\":\"%s\"", stated_id);
    }
    snprintf(text + length, FAKE_TEXT_SIZE - (size_t)length, "}");
    return text;
}

const char *fake_declaring_file(const char *name, const char *org_name, const char *accounts) {
    require(forge.text_count < FAKE_TEXT_LIMIT, "texts");
    char *text = forge.texts[forge.text_count++];
    snprintf(text, FAKE_TEXT_SIZE,
             "{\"format\":2,\"name\":\"%s\",\"importName\":\"%s\",\"org\":{\"name\":\"%s\",\"accounts\":[%s],"
             "\"rules\":\"RULES.md\"}}",
             name, name, org_name, accounts);
    return text;
}

static naula_status fake_refuse(naula_refusal *refusal, naula_status status, const char *code) {
    naula_refuse(refusal, code, "fix the fake forge", "the fake forge answered %s", code);
    return status;
}

static naula_status reach(const fake_repo *repo, naula_refusal *refusal) {
    if (repo == NULL || repo->gone) {
        return fake_refuse(refusal, NAULA_NOT_FOUND, "not_found");
    }
    if (repo->times_out) {
        return fake_refuse(refusal, NAULA_TIMED_OUT, "timed_out");
    }
    if (repo->unreachable) {
        return fake_refuse(refusal, NAULA_UNREACHABLE, "host_not_resolved");
    }
    return NAULA_OK;
}

static naula_status reach_history(const fake_repo *repo, naula_refusal *refusal) {
    naula_status status = reach(repo, refusal);
    if (status == NAULA_OK && repo->history_times_out) {
        return fake_refuse(refusal, NAULA_TIMED_OUT, "timed_out");
    }
    return status;
}

static void check_token(const char *token) {
    if (token == NULL || strcmp(token, FAKE_TOKEN) != 0) {
        forge.wrong_tokens++;
    }
}

static const char *host_text(const char *host) {
    return host == NULL ? "-" : host;
}

static char *copy_text(const char *text) {
    return text == NULL ? NULL : naula_memory_duplicate_text(text);
}

/** The commit `ref` names on `repo`: a branch it has, or a commit one of its branches reaches; NULL for neither. */
static const char *resolve_ref(const fake_repo *repo, const char *ref) {
    if (strcmp(ref, "development") == 0) {
        return repo->development;
    }
    if (strcmp(ref, repo->default_branch) == 0) {
        return repo->main_tip;
    }
    int held = (repo->development != NULL && reaches(repo->development, ref)) ||
               (repo->main_tip != NULL && reaches(repo->main_tip, ref));
    fake_commit *found = held ? commit_by_id(ref) : NULL;
    return found == NULL ? NULL : found->id;
}

static naula_status fake_describe(void *context, uint32_t *supported, int *anonymous_lookup) {
    (void)context;
    *supported = NAULA_OP_LOOKUP | NAULA_OP_FIND | NAULA_OP_READ_FILE | NAULA_OP_CONTAINS | NAULA_OP_COMMIT;
    *anonymous_lookup = 1;
    return NAULA_OK;
}

static naula_status fake_lookup(void *context, const char *host, uint64_t number, const char *token,
                                naula_repository *out, naula_refusal *refusal) {
    (void)context;
    note("lookup %s:%llu", host_text(host), (unsigned long long)number);
    check_token(token);
    fake_repo *repo = fake_find_repo(host, number);
    naula_status status = reach(repo, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    uint32_t size = out->size;
    memset(out, 0, sizeof *out);
    out->size = size;
    out->number = number;
    out->fork_parent = repo->fork_parent;
    out->account = copy_text(repo->account);
    out->name = copy_text(repo->name);
    out->default_branch = copy_text(repo->default_branch);
    if (out->account == NULL || out->name == NULL || out->default_branch == NULL) {
        naula_repository_release(out);
        return NAULA_OUT_OF_MEMORY;
    }
    return NAULA_OK;
}

static naula_status fake_find(void *context, const char *host, const char *account, const char *name,
                              const char *token, uint64_t *number, naula_refusal *refusal) {
    (void)context;
    note("find %s:%s/%s", host_text(host), account, name);
    check_token(token);
    *number = 0;
    for (size_t index = 0; index < forge.repo_count; index++) {
        const fake_repo *repo = &forge.repos[index];
        if (same_host(repo->host, host) && strcmp(repo->account, account) == 0 && strcmp(repo->name, name) == 0) {
            if (repo->find_times_out) {
                return fake_refuse(refusal, NAULA_TIMED_OUT, "timed_out");
            }
            if (repo->unreachable) {
                return fake_refuse(refusal, NAULA_UNREACHABLE, "host_not_resolved");
            }
            if (!repo->gone) {
                *number = repo->number;
            }
        }
    }
    return NAULA_OK;
}

static naula_status fake_read_file(void *context, const char *host, uint64_t number, const char *ref,
                                   const char *path, const char *token, uint8_t **bytes, size_t *length,
                                   naula_refusal *refusal) {
    (void)context;
    note("read %s:%llu %.12s", host_text(host), (unsigned long long)number, ref);
    check_token(token);
    *bytes = NULL;
    *length = 0;
    fake_repo *repo = fake_find_repo(host, number);
    naula_status status = reach_history(repo, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    const char *commit = resolve_ref(repo, ref);
    const fake_commit *found = commit_by_id(commit);
    if (found == NULL || found->file == NULL || strcmp(path, "repo.json") != 0) {
        return fake_refuse(refusal, NAULA_REFUSED, "missing_file_or_ref");
    }
    *length = strlen(found->file);
    *bytes = naula_memory_allocate(*length + 1);
    if (*bytes == NULL) {
        *length = 0;
        return NAULA_OUT_OF_MEMORY;
    }
    memcpy(*bytes, found->file, *length);
    return NAULA_OK;
}

static naula_status fake_contains(void *context, const char *host, uint64_t number, const char *ref,
                                  const char *commit, const char *token, int *contained, naula_refusal *refusal) {
    (void)context;
    note("contains %s:%llu %.12s %.12s", host_text(host), (unsigned long long)number, ref, commit);
    check_token(token);
    *contained = 0;
    fake_repo *repo = fake_find_repo(host, number);
    naula_status status = reach_history(repo, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    const char *tip = resolve_ref(repo, ref);
    if (tip == NULL) {
        return fake_refuse(refusal, NAULA_REFUSED, "missing_commit_or_ref");
    }
    *contained = reaches(tip, commit);
    return NAULA_OK;
}

static naula_status fake_read_commit(void *context, const char *host, uint64_t number, const char *ref,
                                     const char *token,
                                naula_commit *out, naula_refusal *refusal) {
    (void)context;
    note("commit %s:%llu %.12s", host_text(host), (unsigned long long)number, ref);
    check_token(token);
    fake_repo *repo = fake_find_repo(host, number);
    naula_status status = reach_history(repo, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    const fake_commit *found = commit_by_id(resolve_ref(repo, ref));
    if (found == NULL) {
        return fake_refuse(refusal, NAULA_REFUSED, "missing_commit_or_ref");
    }
    snprintf(out->id, sizeof out->id, "%s", found->id);
    snprintf(out->first_parent, sizeof out->first_parent, "%s", found->first_parent);
    out->parent_count = (found->first_parent[0] != '\0' ? 1u : 0u) + (found->second_parent[0] != '\0' ? 1u : 0u);
    return NAULA_OK;
}

static naula_status fake_list_repos(void *context, const char *host, const char *account, const char *token,
                                    naula_repository **out, size_t *count, naula_refusal *refusal) {
    (void)context;
    (void)host;
    (void)account;
    (void)token;
    *out = NULL;
    *count = 0;
    return fake_refuse(refusal, NAULA_REFUSED, "unsupported_operation");
}

static naula_status fake_release_index(void *context, const char *host, uint64_t number, const char *tag,
                                       const char *asset, const char *token, naula_release_index *out,
                                       naula_refusal *refusal) {
    (void)context;
    (void)host;
    (void)number;
    (void)tag;
    (void)asset;
    (void)token;
    (void)out;
    return fake_refuse(refusal, NAULA_REFUSED, "unsupported_operation");
}

/** A reader only: its size ends at the first shape, so the registry asks it for no writes. */
static const naula_provider provider = {.size = (uint32_t)(offsetof(naula_provider, release_index) +
                                                           sizeof(((const naula_provider *)0)->release_index)),
                                        .word = "forge",
                                        .describe = fake_describe,
                                        .lookup = fake_lookup,
                                        .find = fake_find,
                                        .read_file = fake_read_file,
                                        .contains = fake_contains,
                                        .commit = fake_read_commit,
                                        .list_repos = fake_list_repos,
                                        .release_index = fake_release_index};

const naula_provider *fake_forge_provider(void) {
    return &provider;
}

const char *fake_token(void *context, const char *provider_word, const char *host) {
    (void)context;
    (void)host;
    return strcmp(provider_word, "forge") == 0 ? FAKE_TOKEN : NULL;
}
