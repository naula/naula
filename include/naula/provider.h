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
#define NAULA_OP_PUBLIC_FACTS (1u << 18)

#define NAULA_UNKNOWN_PROVIDER_FIX "install a plugin that provides a resolver"

/** What `account_role` answers of an account for the token's person: absent, or there and his to what degree. */
typedef enum naula_account_role {
    NAULA_ACCOUNT_ABSENT = 0,
    NAULA_ACCOUNT_NONE = 1,
    NAULA_ACCOUNT_MEMBER = 2,
    NAULA_ACCOUNT_OWNER = 3
} naula_account_role;

/** Who may read a repo, as its provider says; UNKNOWN for one that did not say, which is never taken for public. */
typedef enum naula_visibility {
    NAULA_VISIBILITY_UNKNOWN = 0,
    NAULA_VISIBILITY_PUBLIC = 1,
    NAULA_VISIBILITY_PRIVATE = 2
} naula_visibility;

/**
 * What a host may state of a repo beside where it is, as bits of naula_repository's `stated` and `absent`. VISIBILITY is
 * in neither: it is stated unless the `visibility` itself is UNKNOWN. Append only.
 */
typedef enum naula_repository_fact {
    NAULA_FACT_DESCRIPTION = 1u << 0,
    NAULA_FACT_LANGUAGE = 1u << 1,
    NAULA_FACT_TOPICS = 1u << 2,
    NAULA_FACT_IS_FORK = 1u << 3,
    NAULA_FACT_VISIBILITY = 1u << 4,
    NAULA_FACT_SIZE_BYTES = 1u << 5
} naula_repository_fact;

#define NAULA_FACTS_ALL ((1u << 6) - 1u)

/** UNREAD says nothing about the repo: the answer that would tell was not had, or could not be read. */
typedef enum naula_fact_state { NAULA_FACT_UNREAD = 0, NAULA_FACT_ABSENT = 1, NAULA_FACT_STATED = 2 } naula_fact_state;

/**
 * What a provider knows of one repo. `fork_parent` is 0 for a repo that is no fork, `etag` NULL when the answer
 * carried none (kept for the cache). Release with naula_repository_release. First shape ends at `etag`;
 * `visibility`, a naula_visibility, is appended after it.
 *
 * The facts, `description` to `size_bytes`, were appended after that. One is read only once
 * naula_repository_fact_state answers NAULA_FACT_STATED for it: `stated` holds the bits of those the host gave a
 * value, `absent` of those it says the repo has none of, as a repo without a description, and a fact in neither is
 * unread, as every one of a zeroed struct is. So are all facts from a provider built before them, for nobody asked
 * its host. No topics at all is a list the host states, an empty one. `size_bytes` is the size the host counts, in
 * its own steps of 1024 bytes.
 *
 * `is_whole`, appended after the facts, is 1 on an entry of a list that states all a lookup of its number would, whether
 * the repo is archived and what it is a fork of included, so it may stand for one. A provider that does not say leaves 0.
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
    uint32_t visibility;
    char *description;
    char *language;
    char **topics;
    size_t topic_count;
    int is_fork;
    int64_t size_bytes;
    uint32_t stated;
    uint32_t absent;
    int is_whole;
} naula_repository;

naula_fact_state naula_repository_fact_state(const naula_repository *repository, naula_repository_fact fact);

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

typedef enum naula_account_kind {
    NAULA_ACCOUNT_KIND_UNKNOWN = 0,
    NAULA_ACCOUNT_PERSON = 1,
    NAULA_ACCOUNT_ORGANIZATION = 2
} naula_account_kind;

/**
 * Which facts the host's answer stated, in `stated` below. A text that is stated and NULL is one the host has none of; a
 * fact that is not stated is unknown, never empty or 0.
 */
#define NAULA_PUBLIC_TITLE (1u << 0)
#define NAULA_PUBLIC_DESCRIPTION (1u << 1)
#define NAULA_PUBLIC_TOPICS (1u << 2)
#define NAULA_PUBLIC_STARS (1u << 3)

/** What a host says in public of an account: `name` as the host writes it, `title` the name for people to read. */
typedef struct naula_public_account {
    uint32_t stated;
    naula_account_kind kind;
    char *name;
    char *address;
    char *title;
    char *description;
} naula_public_account;

/** One repo of a listing. The caller goes by `repository.visibility`, whatever the listing was asked for. */
typedef struct naula_public_repository {
    naula_repository repository;
    uint32_t stated;
    int is_fork;
    char *address;
    char *description;
    char **topics;
    size_t topic_count;
    uint64_t stars;
} naula_public_repository;

/** One published release: `version` its tag, `published` in UTC as `2026-01-31T12:00:00Z`, `early` a pre-release. */
typedef struct naula_public_release {
    char *version;
    char published[21];
    int early;
    char *address;
} naula_public_release;

/**
 * Every published release of a repo, and how often their files were downloaded together: `downloads_too_large` is 1, and
 * `downloads` nothing, once that is more than 2^53-1, the largest count JSON says exactly.
 */
typedef struct naula_public_releases {
    naula_public_release *items;
    size_t count;
    uint64_t downloads;
    int downloads_too_large;
} naula_public_releases;

void naula_public_account_release(naula_public_account *account);
void naula_public_repository_list_release(naula_public_repository *repositories, size_t count);
void naula_public_releases_release(naula_public_releases *releases);
void naula_name_list_release(char **names, size_t count);

/**
 * Reads what anyone may read, also with a token that may read more. Each call asks the host anew, takes `context` first,
 * and answers the whole or refuses: a list is never cut short without a word. `account` takes the kind where the caller knows
 * it, which saves a request. `memberships` answers the organisations a person shows to anyone. `repositories` says of each
 * repo who may read it, and a caller leaves out what is not NAULA_VISIBILITY_PUBLIC. `releases` leaves out a draft and
 * refuses a release that does not say whether it is one. `lookup` answers one repo as it is now, so a caller can tell
 * whether it is still public. No order is promised. Lists are released with naula_name_list_release,
 * naula_public_repository_list_release and naula_public_releases_release.
 */
typedef struct naula_public_reader {
    uint32_t size;
    void *context;
    naula_status (*account)(void *context, const char *host, const char *account, naula_account_kind kind,
                            const char *token, naula_public_account *out, naula_refusal *refusal);
    naula_status (*memberships)(void *context, const char *host, const char *person, const char *token, char ***names,
                                size_t *count, naula_refusal *refusal);
    naula_status (*repositories)(void *context, const char *host, const char *account, naula_account_kind kind,
                                 const char *token, naula_public_repository **out, size_t *count,
                                 naula_refusal *refusal);
    naula_status (*releases)(void *context, const char *host, uint64_t number, const char *token,
                             naula_public_releases *out, naula_refusal *refusal);
    naula_status (*lookup)(void *context, const char *host, uint64_t number, const char *token, naula_repository *out,
                           naula_refusal *refusal);
} naula_public_reader;

/**
 * What a host's file has to say of one job of ci.json. `writes` says a second job commits files it made, `minutes` how long
 * its commands may run, 0 where that is the host's to say, and `systems` what it runs on, one machine each, linux-x64 where
 * there is none. `needs` names the jobs of the graph that have to end well in the same run first. `checks` says it is
 * naula's own check of the change, for which the file gives the place, the ref, the tip before and a login;
 * `has_history` that the checkout holds the whole history; `promotes` that it is `naula ci promote`, which pushes;
 * `fetches` that `naula ci fetch` goes first, with a login; `asks_a_home` that it uses a shared workflow, whose home
 * `naula ci check` asks with one. `ci run` asks no host after either. `reads_with_login` says that `ci run` gets a login
 * that can only read as NAULA_CI_LOGIN, for its commands, and `settings` names the host's settings it gets, each as the
 * variable NAULA_SETTING_ with the name behind it. `marks` names the jobs of the graph as whose checks the commit this one
 * makes is marked: the host gives naula, where it pushes, the right to do so and the repo's place as NAULA_CI_PLACE, and
 * `ci run` of a job with `writes` gets the settings and the login of those jobs too, as it runs them.
 */
typedef struct naula_ci_job {
    const char *name;
    int push_default;
    int push_development;
    int push_any;
    int pull;
    int tag;
    int manual;
    const char *schedule;
    int writes;
    int minutes;
    const char *const *systems;
    size_t system_count;
    const char *const *needs;
    size_t need_count;
    int checks;
    int promotes;
    int fetches;
    int asks_a_home;
    int has_history;
    int reads_with_login;
    const char *const *settings;
    size_t setting_count;
    const char *const *marks;
    size_t mark_count;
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
 * `public_reader`, appended after that, reads what anyone may read, NULL where the provider has none
 * (naula_provider_offers_facts).
 *
 * `complete_facts`, appended after that, asks for the facts a lookup or a listing left unread in `repository` although
 * the host states them in another answer, and fills in those alone; one already stated or absent stays as it is, and
 * where nothing is unread nothing is asked. It costs requests of its own, so a caller asks it for a repo whose facts it
 * needs, once the answers it had anyway are used up. A refusal leaves them unread. A provider whose lookup tells all its
 * host states leaves it NULL, as GitHub's does (naula_provider_completes_facts).
 *
 * An element of a list is as long as its `size` says, which for a provider built before the facts is shorter than
 * naula's: a registry made to remember or to rehearse answers every list in naula's own size.
 *
 * `ci_files`, `ci_made` and `ci_protected` were appended after that. `ci_files` answers the files the host needs to run the
 * jobs of `graph`, the same bytes for the same graph, released with naula_ci_file_list_release. It asks no host and takes
 * no context. A job it cannot express safely is refused, so is a text of the graph that could mean something to the file's
 * own language. The job that runs a repo's programs may read only; the one that commits is a job of its own which runs
 * `naula ci commit` and no program of the repo. `ci_made` is a path with stars that names every file `ci_files` ever
 * makes, so one that no job makes any more is found. A provider that writes none leaves both NULL
 * (naula_provider_writes_ci). `ci_protected`, NULL or a list that ends with NULL, names what the host reads its CI from, a
 * file or a folder at the top of the repo: no job may write there (naula_provider_ci_protected).
 *
 * `read_known_file`, appended after that, is `read_file` for a caller the host already answered a lookup of `number` in
 * this run: the bytes are not followed by another lookup, while a 404 is settled by one as ever. A provider offers it only
 * where it reads by number, so the bytes are that repository's whatever its name is by now
 * (naula_provider_reads_known_files).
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
    const naula_public_reader *public_reader;
    naula_status (*complete_facts)(void *context, const char *host, const char *token, naula_repository *repository,
                                   naula_refusal *refusal);
    naula_status (*ci_files)(const naula_ci_graph *graph, naula_ci_file **out, size_t *count, naula_refusal *refusal);
    const char *ci_made;
    const char *const *ci_protected;
    naula_status (*read_known_file)(void *context, const char *host, uint64_t number, const char *ref, const char *path,
                                    const char *token, uint8_t **bytes, size_t *length, naula_refusal *refusal);
    /** Says on the host that `commit`, which it holds, passed the check named `check`, as that check itself would. */
    naula_status (*mark_commit)(void *context, const char *host, uint64_t number, const char *commit, const char *check,
                                const char *token, naula_refusal *refusal);
} naula_provider;

/** Whether provider's size covers the writes, so its write members may be read. */
int naula_provider_offers_writes(const naula_provider *provider);

/** Whether provider's size covers the account calls, so they may be read. */
int naula_provider_offers_accounts(const naula_provider *provider);

/** Whether provider's size covers `read_checks` and `rerun`; `describe` says which of them the host offers. */
int naula_provider_offers_checks(const naula_provider *provider);

/** Whether provider says if a listing may hide repositories, so `listing_may_hide` may be called. */
int naula_provider_tells_hiding(const naula_provider *provider);

/** Whether provider can ask for the facts its other answers leave unread, so `complete_facts` may be called. */
int naula_provider_completes_facts(const naula_provider *provider);

/** Whether provider reads a file of a repository already looked up in one request, so `read_known_file` may be called. */
int naula_provider_reads_known_files(const naula_provider *provider);

/** Whether provider answers public facts, so the calls of its `public_reader` may be made. */
int naula_provider_offers_facts(const naula_provider *provider);

/** Whether provider writes the host's CI files, so `ci_files` may be called and `ci_made` read. */
int naula_provider_writes_ci(const naula_provider *provider);

/** Whether provider says on its host that a commit passed a check, so `mark_commit` may be called. */
int naula_provider_marks_commits(const naula_provider *provider);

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
 * under a number far above any a host gives, with nothing in it to read, and written metadata is taken as kept: the
 * description, topics and visibility are the repo's facts from then on.
 * A commit's checks are always the host's own answer, also after a rehearsed `rerun`.
 * A provider registered afterwards is refused, `providers-rehearsed`.
 */
naula_status naula_providers_rehearse(naula_providers *providers);

/**
 * Makes every registered provider remember, for the life of the registry, what its host answered: a lookup, a find, an
 * account's role and a file are answered again from memory, and so is the lookup of a repo a listing told all of
 * (`is_whole`). A listing is always asked again, so an org move's preflight sees the account as it stands, and so are a
 * commit's checks; only what a host has is remembered, so a repo, a file or a name it lacks is asked for again. Any
 * write through a provider forgets every answer that provider remembered. A host that answers `rate_limited` is asked
 * nothing more, and every later read there is given that refusal. Call it before naula_providers_rehearse: a rehearsed
 * write changes nothing at a host, so what the host answered then stays remembered below it. A provider registered
 * afterwards is refused, `providers-rehearsed`.
 *
 * @implNote One run asks the same questions many times over (measured: one sync of a two-repo org looked one number up
 * 53 times), and a host's request budget is shared by every run in an hour.
 */
naula_status naula_providers_remember(naula_providers *providers);

/** Forgets every remembered answer, for a write no provider carried, as a git push is. Nothing where none remembers. */
void naula_providers_forget(naula_providers *providers);

/**
 * Forgets what others can change under a run most easily, or what it did not ask for itself: the files read by branch, and
 * the lookups a listing answered. What a run then decides a write by is asked of the host again.
 */
void naula_providers_forget_passing(naula_providers *providers);

/**
 * Whether `host` of the provider named `provider` answered `rate_limited` in this run, so that it is asked nothing more;
 * `refusal` then takes what it answered. An answer had without asking it must not hide that from who would have asked.
 */
int naula_providers_is_spent(const naula_providers *providers, const char *provider, const char *host,
                             naula_refusal *refusal);

/**
 * Takes a listing of `account` that lacks no repository the token can find, until a write through a provider forgets it: a
 * `find` of a name it holds is answered from it, and naula_providers_lacks_name from the names it lacks. Only the caller
 * can know that a listing lacks nothing (`listing_may_hide`, `account_role`).
 */
void naula_providers_keep_names(naula_providers *providers, const char *provider, const char *host, const char *account,
                                const char *token, const naula_repository *listed, size_t count);

/** Whether such a listing of `account` is kept. */
int naula_providers_keeps_names(const naula_providers *providers, const char *provider, const char *host,
                                const char *account, const char *token);

/**
 * Whether a kept listing of `account` holds no repository named `name`, in any letters. `find` never answers this from
 * memory, since somebody may make the repository a moment later; it is for a search among repositories that exist, and
 * no ground to write on. Never so for a host that is asked nothing more (naula_providers_is_spent).
 */
int naula_providers_lacks_name(const naula_providers *providers, const char *provider, const char *host,
                               const char *account, const char *name, const char *token);

/** Forgets that kept listings lack nothing, for a caller about to write or that rehearsed a write. */
void naula_providers_forget_names(naula_providers *providers);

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
