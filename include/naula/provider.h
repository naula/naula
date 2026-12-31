#ifndef NAULA_PROVIDER_H
#define NAULA_PROVIDER_H

/**
 * The provider interface: a C struct of function pointers a built-in module or a plugin fills, and the registry that
 * resolves a provider word to one. Every call takes the `host` the home names (NULL for the provider's own) and an
 * optional `token`, and answers NAULA_NOT_FOUND only for a repo that is gone, NAULA_TIMED_OUT for a transfer that did
 * not finish in time, which says nothing about whether the repo exists.
 */

#include <stddef.h>
#include <stdint.h>

#include "naula/metadata.h"
#include "naula/status.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NAULA_OP_LOOKUP (1u << 0)
#define NAULA_OP_FIND (1u << 1)
#define NAULA_OP_READ_FILE (1u << 2)
#define NAULA_OP_CONTAINS (1u << 3)
#define NAULA_OP_COMMIT (1u << 4)
#define NAULA_OP_LIST_REPOS (1u << 5)
#define NAULA_OP_RELEASE_INDEX (1u << 6)
#define NAULA_OP_CREATE (1u << 7)
#define NAULA_OP_RENAME (1u << 8)
#define NAULA_OP_TRANSFER (1u << 9)
#define NAULA_OP_ARCHIVE (1u << 10)
#define NAULA_OP_READ_METADATA (1u << 11)
#define NAULA_OP_WRITE_METADATA (1u << 12)
#define NAULA_OP_ACCOUNT_ROLE (1u << 13)
#define NAULA_OP_CREATE_ACCOUNT (1u << 14)
#define NAULA_OP_RENAME_ACCOUNT (1u << 15)
#define NAULA_OP_READ_CHECKS (1u << 16)
#define NAULA_OP_RERUN (1u << 17)

#define NAULA_UNKNOWN_PROVIDER_FIX "install a plugin that provides a resolver"

/** What `account_role` answers of an account for the token's person: absent, or there and his to what degree. */
typedef enum naula_account_role {
    NAULA_ACCOUNT_ABSENT = 0,
    NAULA_ACCOUNT_NONE = 1,
    NAULA_ACCOUNT_MEMBER = 2,
    NAULA_ACCOUNT_OWNER = 3
} naula_account_role;

/**
 * What a provider knows of one repo. `fork_parent` is 0 for a repo that is no fork, `etag` NULL when the answer
 * carried none (kept for the cache). Release with naula_repository_release. First shape ends at `etag`.
 */
typedef struct naula_repository {
    uint32_t size;
    uint64_t number;
    char *account;
    char *name;
    char *default_branch;
    int archived;
    char *clone_url;
    uint64_t fork_parent;
    char *etag;
} naula_repository;

void naula_repository_release(naula_repository *repository);
void naula_repository_list_release(naula_repository *repositories, size_t count);

/**
 * A release's index: its `bytes`, and `url`, the address the release offers it at, which a file the index lists by a
 * relative address resolves against. The caller sets `size`; release it with naula_release_index_release. First
 * shape ends at `url`.
 */
typedef struct naula_release_index {
    uint32_t size;
    uint8_t *bytes;
    size_t length;
    char *url;
} naula_release_index;

void naula_release_index_release(naula_release_index *index);

/**
 * One commit as a home answers it: `id` the whole commit a ref named, `first_parent` empty for a root, and how many
 * parents it has. The caller sets `size`. First shape ends at `parent_count`.
 */
typedef struct naula_commit {
    uint32_t size;
    char id[65];
    char first_parent[65];
    size_t parent_count;
} naula_commit;

typedef enum naula_check_state {
    NAULA_CHECK_RUNNING = 0,
    NAULA_CHECK_PASSED = 1,
    NAULA_CHECK_FAILED = 2,
    NAULA_CHECK_SKIPPED = 3,
    NAULA_CHECK_UNCLAIMED = 4
} naula_check_state;

/**
 * One check of a commit at its latest attempt. `workflow` is the file of the workflow it ran
 * (`.github/workflows/test.yml`), or the name another reporter gave it when `number` is 0: on GitHub
 * `app/<slug>/<name>` for a check run, the slug empty where the host names no app, and `status/<context>` for a commit
 * status; on Gitea and Forgejo, which hold statuses alone, the context itself without its `(push)`. Two checks may still
 * carry one name, when an app gives it twice or a context differs only in that ending; a judge must take the worst of
 * them, since neither replaces the other. NAULA_CHECK_UNCLAIMED: it failed only because no machine took a job; a run that
 * was cancelled or ran out of time failed. `is_push` says it speaks for the commit a push brought, which a check of
 * another reporter on GitHub always does; `branch` and `url` are NULL where the host names none. First shape ends at
 * `url`.
 */
typedef struct naula_check {
    uint32_t size;
    uint64_t number;
    char *workflow;
    char *branch;
    int is_push;
    unsigned attempt;
    naula_check_state state;
    char *url;
} naula_check;

void naula_check_list_release(naula_check *checks, size_t count);

/**
 * What a host's file has to say of one job of ci.json. `writes` says a second job commits files it made, `minutes` how long
 * its commands may run, 0 where that is the host's to say.
 */
typedef struct naula_ci_job {
    const char *name;
    int push_default;
    int push_development;
    int pull;
    int tag;
    int manual;
    const char *schedule;
    int writes;
    int minutes;
} naula_ci_job;

/** The jobs of one ci.json and the whole commit of naula that runs them. */
typedef struct naula_ci_graph {
    const char *naula;
    const naula_ci_job *jobs;
    size_t job_count;
} naula_ci_graph;

/** One file a host reads its CI from, by its path in the repo. */
typedef struct naula_ci_file {
    char *path;
    char *bytes;
    size_t length;
} naula_ci_file;

void naula_ci_file_list_release(naula_ci_file *files, size_t count);

/**
 * `describe` answers the NAULA_OP_ bits this provider supports; a call to an operation it lacks is refused. `word` and
 * `context` outlive the registration. Bytes answered by read_file are released with naula_memory_release. First
 * shape ends at `release_index`; the writes, `create` to `write_metadata`, were appended and are read only when
 * `size` covers `write_metadata` (naula_provider_offers_writes).
 *
 * `commit` reads the commit `ref` names, a branch or a whole commit; one the repository does not hold is refused
 * `missing_commit_or_ref`.
 *
 * `release_index` reads the asset named `asset` of the release tagged `tag`, or of the latest release when `tag` is
 * NULL. A 404 for the release or the asset is NAULA_NOT_FOUND only once a lookup by number says the repository is
 * gone; on a live one it is refused `missing_release` or `missing_index`, and a release without the asset
 * `no_index_asset`.
 *
 * Every write needs a token and refuses NULL, and a name or account that is not a plain name or starts with `-`,
 * before any request. `rename`, `transfer` and `archive` keep the number. A write the host refuses with a 404 is
 * NAULA_NOT_FOUND only once a lookup by number says the repository is gone; on a live one it is refused
 * `not_permitted`. A 409 on a name is `name_taken`, a 422 `refused_by_validation`. `create` always sends the
 * visibility, private unless `metadata` says public, so a repository is never public before its file says so, and the
 * caller writes the rest of `metadata` with `write_metadata`. `write_metadata` writes only the members whose bit is
 * in `wanted->present` and answers in `applied` the members the host shows written, also when it fails part way; a
 * member it cannot write, such as a setting the host lacks, is left out of `applied` and is not an error. The codes
 * are listed in docs/providers.md. `read_metadata` fills `out`, its `size` set by the caller,
 * released with naula_metadata_release.
 *
 * The account calls, `account_role` to `rename_account`, were appended after the writes and are read only when `size`
 * covers `rename_account` (naula_provider_offers_accounts); `describe` says which of them the host offers, and one it
 * lacks is refused `unsupported_operation`. `account_role` answers a naula_account_role for the token's person, the
 * person's own user account counting as owned. `create_account` makes an organisation the token's person owns, and
 * `rename_account` renames one, keeping every repository's number; a name another account holds is refused
 * `name_taken`.
 *
 * `read_checks` and `rerun` were appended after the account calls and are offered only when `size` covers `rerun`
 * (naula_provider_offers_checks). `read_checks` answers every check the host holds for the whole commit id `commit`,
 * none for a commit without any, and refuses `missing_commit_or_ref` for one the repository does not hold. It is never
 * answered in part: one list it may not read refuses the whole, and one that did not come out whole is refused
 * `checks-incomplete`. On GitHub, runs that test a merge are left out, and of a commit with more than 1000 runs, of which
 * GitHub answers no more, the push runs alone are read. The list is released with naula_check_list_release. `rerun`
 * starts the failed jobs of the check numbered `check` again as its next attempt and needs a token; a check whose number
 * is 0 cannot be run again.
 *
 * `listing_may_hide`, appended after those, answers whether a listing with `token` may lack repositories without a word:
 * 1 for a token that does not say it sees every one its person does, such as a fine-grained token or a CI job's, 0 for
 * one that does and for none, which has nothing to say: that an anonymous listing lacks every private repository, and
 * one by no owner of the account may lack some, is the caller's to know, on every provider. A provider that cannot say
 * leaves it NULL, or has a `size` that does not cover it (naula_provider_tells_hiding).
 *
 * `ci_files`, `ci_made` and `ci_protected` were appended after that. `ci_files` answers the files the host needs to run the
 * jobs of `graph`, the same bytes for the same graph, released with naula_ci_file_list_release. It asks no host and takes
 * no context. A job it cannot express safely is refused, so is a text of the graph that could mean something to the file's
 * own language. The job that runs a repo's programs may read only; the one that commits is a job of its own which runs
 * `naula ci commit` and no program of the repo. `ci_made` is a path with stars that names every file `ci_files` ever
 * makes, so one that no job makes any more is found. A provider that writes none leaves both NULL
 * (naula_provider_writes_ci). `ci_protected`, NULL or a list that ends with NULL, names what the host reads its CI from, a
 * file or a folder at the top of the repo: no job may write there (naula_provider_ci_protected).
 */
typedef struct naula_provider {
    uint32_t size;
    const char *word;
    void *context;
    naula_status (*describe)(void *context, uint32_t *supported, int *anonymous_lookup);
    naula_status (*lookup)(void *context, const char *host, uint64_t number, const char *token, naula_repository *out,
                           naula_refusal *refusal);
    naula_status (*find)(void *context, const char *host, const char *account, const char *name, const char *token,
                         uint64_t *number, naula_refusal *refusal);
    naula_status (*read_file)(void *context, const char *host, uint64_t number, const char *ref, const char *path,
                              const char *token, uint8_t **bytes, size_t *length, naula_refusal *refusal);
    naula_status (*contains)(void *context, const char *host, uint64_t number, const char *ref, const char *commit,
                             const char *token, int *contained, naula_refusal *refusal);
    naula_status (*commit)(void *context, const char *host, uint64_t number, const char *ref, const char *token,
                           naula_commit *out, naula_refusal *refusal);
    naula_status (*list_repos)(void *context, const char *host, const char *account, const char *token,
                               naula_repository **out, size_t *count, naula_refusal *refusal);
    naula_status (*release_index)(void *context, const char *host, uint64_t number, const char *tag,
                                  const char *asset, const char *token, naula_release_index *out,
                                  naula_refusal *refusal);
    naula_status (*create)(void *context, const char *host, const char *account, const char *name,
                           const naula_metadata *metadata, const char *token, uint64_t *number,
                           naula_refusal *refusal);
    naula_status (*rename)(void *context, const char *host, uint64_t number, const char *name, const char *token,
                           naula_refusal *refusal);
    naula_status (*transfer)(void *context, const char *host, uint64_t number, const char *account,
                             const char *token, naula_refusal *refusal);
    naula_status (*archive)(void *context, const char *host, uint64_t number, const char *token,
                            naula_refusal *refusal);
    naula_status (*read_metadata)(void *context, const char *host, uint64_t number, const char *token,
                                  naula_metadata *out, naula_refusal *refusal);
    naula_status (*write_metadata)(void *context, const char *host, uint64_t number, const naula_metadata *wanted,
                                   const char *token, uint32_t *applied, naula_refusal *refusal);
    naula_status (*account_role)(void *context, const char *host, const char *account, const char *token,
                                 uint32_t *role, naula_refusal *refusal);
    naula_status (*create_account)(void *context, const char *host, const char *account, const char *token,
                                   naula_refusal *refusal);
    naula_status (*rename_account)(void *context, const char *host, const char *account, const char *name,
                                   const char *token, naula_refusal *refusal);
    naula_status (*read_checks)(void *context, const char *host, uint64_t number, const char *commit, const char *token,
                                naula_check **out, size_t *count, naula_refusal *refusal);
    naula_status (*rerun)(void *context, const char *host, uint64_t number, uint64_t check, const char *token,
                          naula_refusal *refusal);
    naula_status (*listing_may_hide)(void *context, const char *host, const char *token, int *may_hide,
                                     naula_refusal *refusal);
    naula_status (*ci_files)(const naula_ci_graph *graph, naula_ci_file **out, size_t *count, naula_refusal *refusal);
    const char *ci_made;
    const char *const *ci_protected;
} naula_provider;

/** Whether provider's size covers the writes, so its write members may be read. */
int naula_provider_offers_writes(const naula_provider *provider);

/** Whether provider's size covers the account calls, so they may be read. */
int naula_provider_offers_accounts(const naula_provider *provider);

/** Whether provider's size covers `read_checks` and `rerun`; `describe` says which of them the host offers. */
int naula_provider_offers_checks(const naula_provider *provider);

/** Whether provider says if a listing may hide repositories, so `listing_may_hide` may be called. */
int naula_provider_tells_hiding(const naula_provider *provider);

/** Whether provider writes the host's CI files, so `ci_files` may be called and `ci_made` read. */
int naula_provider_writes_ci(const naula_provider *provider);

/** What of a repo the host reads its CI from, never NULL: a list that ends with NULL. */
const char *const *naula_provider_ci_protected(const naula_provider *provider);

/** The built-in provider at `index`, counted from 0, NULL past the last. */
const naula_provider *naula_provider_built_in(size_t index);

typedef struct naula_providers naula_providers;

/** A registry holding the built-in providers. */
naula_status naula_providers_open(naula_providers **providers);

/**
 * Refuses a provider whose size does not cover its first shape, one whose size covers the writes with a write left
 * NULL, and a second provider for a word. The registry keeps the provider's own size, so a provider of the first
 * shape offers no writes. On a registered provider whose size does not cover them, `read_checks` and `rerun` refuse
 * `unsupported_operation`.
 */
naula_status naula_providers_register(naula_providers *providers, const naula_provider *provider,
                                      naula_refusal *refusal);

/** The provider for `word`, or NULL with a refusal whose fix is NAULA_UNKNOWN_PROVIDER_FIX. */
const naula_provider *naula_providers_find(const naula_providers *providers, const char *word,
                                           naula_refusal *refusal);

void naula_providers_close(naula_providers *providers);

/**
 * Makes every registered provider a rehearsal of itself, for a dry run: reads go to the host, and no write is sent.
 * Each write answers as the host would and is kept, and every later read answers as the host would after it: a
 * transferred repo is looked up and listed under its new account, a renamed one under its new name, a created one
 * under a number far above any a host gives, with nothing in it to read, and written metadata is taken as kept.
 * A commit's checks are always the host's own answer, also after a rehearsed `rerun`.
 * A provider registered afterwards is refused, `providers-rehearsed`.
 */
naula_status naula_providers_rehearse(naula_providers *providers);

/**
 * Makes every registered provider remember, for the life of the registry, what its host answered: a lookup, a find,
 * an account's role and a file read at a full commit id are answered again from memory (a listing is always asked
 * again, so an org move's preflight sees the account as it stands, and so are a commit's checks), and any write through
 * any provider forgets every answer it remembered. A host that answers `rate_limited` is asked nothing more, and every
 * later read there is given that refusal. Call it after naula_providers_rehearse, so a rehearsed write forgets too. A
 * provider registered afterwards is refused, `providers-rehearsed`.
 *
 * @implNote One run asks the same questions many times over (measured: one sync of a two-repo org looked one number up
 * 53 times), and a host's request budget is shared by every run in an hour.
 */
naula_status naula_providers_remember(naula_providers *providers);

/** GitHub and GitHub Enterprise: host NULL or github.com is api.github.com, another host is https://<host>/api/v3. */
const naula_provider *naula_provider_github(void);

/** Gitea and Forgejo, one API under two words: the home names the host, https://<host>/api/v1. */
const naula_provider *naula_provider_gitea(void);
const naula_provider *naula_provider_forgejo(void);

/**
 * A home that is a domain. It supports no NAULA_OP_ operation; what it reads is the identity document, through
 * naula_web_document.
 */
const naula_provider *naula_provider_web(void);

/**
 * Reads https://<domain>/.well-known/repo-identity/<hex>.json, the document `{ "id", "homes" }` a domain serves for
 * the repo whose root commit is hex (40 or 64 lowercase hex). The bytes are released with naula_memory_release.
 * NAULA_NOT_FOUND is answered for a 404 only. A domain that does not resolve is NAULA_UNREACHABLE, refused
 * `host_not_resolved`, and a transfer that did not finish in time is NAULA_TIMED_OUT: neither says the domain is gone,
 * since no transport tells an authoritative NXDOMAIN from an offline machine. A document whose id is another repo's is
 * refused.
 */
naula_status naula_web_document(const char *domain, const char *hex, uint8_t **bytes, size_t *length,
                                naula_refusal *refusal);

#ifdef __cplusplus
}
#endif

#endif
