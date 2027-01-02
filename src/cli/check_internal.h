#ifndef NAULA_CLI_CHECK_INTERNAL_H
#define NAULA_CLI_CHECK_INTERNAL_H

#include <stddef.h>

#include "cli.h"
#include "naula/org.h"
#include "naula/repo_file.h"
#include "naula/resolve.h"
#include "naula/status.h"

typedef enum check_level { CHECK_ERROR = 1, CHECK_WARNING = 2, CHECK_NOTE = 3 } check_level;

/** One thing the gate found. `line` is text to commit as it stands, NULL when there is none. */
typedef struct check_finding {
    check_level level;
    char code[64];
    char *detail;
    const char *fix;
    char *line;
} check_finding;

#define CHECK_FINDING_LIMIT 256

typedef struct check_findings {
    check_finding items[CHECK_FINDING_LIMIT];
    size_t count;
    int out_of_memory;
    int overflowed;
} check_findings;

/** Past CHECK_FINDING_LIMIT the last slot holds the error `too-many-findings`, so a gate that ran out of room fails. */
void check_add(check_findings *findings, check_level level, const char *code, const char *fix, const char *format,
               ...);

/** Attaches `line` to the finding added last, taking it. */
void check_attach_line(check_findings *findings, char *line);

void check_findings_release(check_findings *findings);

/**
 * The rules a change's own repo.json breaks against the file at the tip it replaces, whatever reads them: `naula check`
 * on the change, and the helper before it pushes the working branch, so a push is refused with the code check gives.
 * `own_id` is the repo's id, which names its own standards in the findings.
 */
void check_file_change(const naula_repo_file *base, const naula_repo_file *change, const char *own_id,
                       check_findings *findings);

/**
 * Why a change without repo.json would shed the repo's rules: its base carries one, the tip `replaced` (empty or NULL
 * for none) does, or a commit `tip` reaches does; NULL when none ever did, which leaves the repo unadopted.
 */
const char *check_deletion_reason(const char *repository, int base_has_file, const char *replaced, const char *tip);

/**
 * Where the version standard's findings go: `repository` is the clone a pinned commit is fetched into when no provider
 * home serves it, and `on_working_branch(decider)` says, asked only once a finding needs it, whether the push is to
 * the working branch, where `standard-behind` fails. `own_id` is the judged repo's id: standards named under it are
 * those of the file under check, never of its tip, so one change raises a standard and the repo's own item of it.
 * `place` is the home the change is pushed to, NULL where none is known: a copy shares the id, so what an org requires
 * of a repo is read from the file under check only where that repo's admitted homes hold the place.
 */
typedef struct check_standard_scope {
    cli_context *context;
    const char *repository;
    const char *own_id;
    const naula_place *place;
    int (*on_working_branch)(void *decider);
    void *decider;
    check_findings *findings;
} check_standard_scope;

/**
 * `at-narrow` for `label` (`dependencies[0]`, `implements[1]`) naming `name`, when its `at` names fewer homes than
 * `resolution` admits, with the line to commit.
 */
void check_at_narrow(check_findings *findings, const char *label, const char *name, const naula_reference *reference,
                     const naula_resolution *resolution);

/**
 * The version rules for every standard each `implements` entry names, judged against the standard of the same name its
 * repo's true tip owns, or `file` itself for an entry naming the scope's `own_id`: `standard-unsupported` below its
 * `oldest`, above its `version`, or a name the repo does not own or has retired, whether pinned or not;
 * `standard-behind` below its `version`; `standard-waived`, a note, for a waived one. A repo not heard, or that its
 * host hides from the credential, is `standard-unverifiable`, and one refused for another reason `standard-unresolved`.
 * Every finding names the standard as `<repo id> <name>`.
 */
void check_implementations(const check_standard_scope *scope, const naula_repo_file *file);

/**
 * The version rules for one dependency resolved as `resolution`, for each standard its repo's true tip owns: the
 * repo.json at the pinned commit stating a version of that name below the standard's `oldest` is
 * `standard-unsupported`, one below its `version` or none at all `standard-behind`, one above it `standard-lowered`;
 * with `pinned` the first two are notes. A standard not heard in full, or a pin that cannot be read, is
 * `standard-unverifiable` or `standard-unresolved`.
 */
void check_dependency_standard(const check_standard_scope *scope, const naula_dependency *dependency, size_t index,
                               const naula_resolution *resolution);

/**
 * The rules of check_dependency_standard for a dependency named by `url`: its working branch's tip and the pinned
 * commit are fetched into the scope's repository and their repo.json read there.
 */
void check_url_dependency_standard(const check_standard_scope *scope, const naula_dependency *dependency,
                                   size_t index);

/** check_dependency_standard for every dependency of `file`, each resolved here, by url included. */
void check_dependency_standards(const check_standard_scope *scope, const naula_repo_file *file);

/**
 * For each standard the base owns, named as `own_id` and its name: `standard-dropped` for a change deleting it where
 * the base had not retired it, `standard-lowered` for one lowering its version, and `standard-window-closed` for
 * raising its `oldest`.
 */
void check_standard_change(const naula_repo_file *base, const naula_repo_file *change, const char *own_id,
                           check_findings *findings);

/** The `repo-file-deleted` refusal, `why` from check_deletion_reason. */
void check_file_deleted(check_findings *findings, const char *why);

/**
 * Reads the repo's tracked files for the two rules a file's text can break: a relative path that climbs out of the
 * repo, and an `owner/name` of one of `accounts` outside the places that must name one, where `name` is one of
 * `names`, the repos the org holds, and no `/` follows it. The accounts from `product_start` on belong to an org whose
 * repo names are products, so only a workflow is judged by them.
 */
naula_status check_tracked_files(const char *repository, const char *const *accounts, size_t account_count,
                                 size_t product_start, const char *const *names, size_t name_count, check_findings *findings,
                                 naula_refusal *refusal);

/** A provider account, its texts borrowed from the file or resolution it was read from. */
typedef struct check_account {
    const char *provider;
    const char *host;
    const char *account;
} check_account;

int check_same_account(const check_account *left, const check_account *right);

#define CHECK_ACCOUNT_LIMIT 16

/** A set of accounts, each once. */
typedef struct check_accounts {
    check_account items[CHECK_ACCOUNT_LIMIT];
    size_t count;
    int overflowed;
} check_accounts;

void check_accounts_add(check_accounts *accounts, check_account account);
int check_accounts_hold(const check_accounts *accounts, const check_account *account);

/** The provider accounts of the homes admitted at a resolution's true tip, as their hosts answered them. */
void check_accounts_of_resolution(const naula_resolution *resolution, check_accounts *accounts);

/**
 * One org whose `naming` applies to the repo checked. `org` is the org, or the `suborgs` entry, and `declaring` the
 * declaration of the repo that declares it, read at that repo's true tip; `declaring_accounts` are the accounts that
 * repo is an admitted home in there (spec 8.2). `part` is what the repo is to this org: its project when the repo is
 * in it, the org below on the way up, NULL for none; `part_ambiguous` when two topics name projects; `served_part` the
 * project the base version's topics name.
 */
typedef struct check_naming_level {
    const naula_org_declaration *org;
    const naula_org_declaration *declaring;
    check_accounts declaring_accounts;
    char declaring_id[80];
    const char *part;
    int part_ambiguous;
    const char *served_part;
} check_naming_level;

#define CHECK_NAMING_DEPTH 8
#define CHECK_NAMING_LEVEL_LIMIT 32
#define CHECK_NAMING_RESOLUTION_LIMIT 64

/** The levels one account's org climbs through, its own org first; empty when no org holds the account. */
typedef struct check_account_orgs {
    size_t path[CHECK_NAMING_DEPTH];
    size_t length;
} check_account_orgs;

/**
 * The orgs whose naming applies, each once however many accounts reach it; it owns the resolutions the levels point
 * into. `complete` is 0 once a level could not be read or trusted.
 */
typedef struct check_naming_chain {
    check_naming_level levels[CHECK_NAMING_LEVEL_LIMIT];
    size_t count;
    naula_resolution resolutions[CHECK_NAMING_RESOLUTION_LIMIT];
    size_t resolution_count;
    int complete;
} check_naming_chain;

void check_naming_chain_start(check_naming_chain *chain);

/**
 * Adds the orgs holding `account` (spec 8.2): the org whose declaring repo is an admitted home there at its true tip,
 * unless repos there confirm another org; else, for an org's extra account, the one org its repos' `memberOf` confirm
 * where that org lists the account; then each parent that agrees to hold the org below it (it lists it in `suborgs`
 * with an account the org's declaring repo lives in, owns that account, or as a top org holds it in `hold`). Every repo
 * of the account is read from its own home. `stated_member_of`, the checked repo's own, may only add a confirmation
 * and is an error naming another org than the one declaring the account. `topics` place the repo in a project of its
 * own org, `served_topics` (NULL for none) as well, so a move out of shared is checked once more. `orgs`, NULL when
 * not wanted, receives the levels the account climbs. Each cause of an org that could not be read or trusted is an
 * error in `findings`.
 */
naula_status check_naming_add_account(cli_context *context, check_naming_chain *chain, const check_account *account,
                                      const naula_reference *stated_member_of, const naula_metadata *topics,
                                      const naula_metadata *served_topics, check_account_orgs *orgs,
                                      check_findings *findings);
void check_naming_chain_release(check_naming_chain *chain);

/**
 * Every standard marked `required` at the true tip of a standards repo some org of `naming` requires, or in `file` where
 * that repo is the judged one, the union over its levels, must be named by an item of `file`'s `implements` entry for
 * that repo: `standard-missing` where none is, an error where behind is one and a note elsewhere. A repo that cannot be
 * read, or that its host hides from the credential, is `standard-unverifiable`.
 */
void check_required_standards(const check_standard_scope *scope, const check_naming_chain *naming,
                              const naula_repo_file *file);

/** Whether a level of `orgs` lists `account` as one of its accounts or one of its `suborgs` entries' accounts. */
int check_naming_lists_account(const check_naming_chain *chain, const check_account_orgs *orgs,
                               const check_account *account);

/** Whether an org of the chain holds the account and states that its repo names are products. */
int check_naming_names_products(const check_naming_chain *chain, const check_account *account);

/** Every rule a level of `chain` states about the name alone: its words, its role, the names kept for shared. */
void check_naming_name(const check_naming_chain *chain, const naula_repo_file *file, check_findings *findings);

/**
 * The accounts a level's `unique` reaches: its own, its `suborgs` entries', and its declaring repo's; `overflowed` when
 * more than `capacity` were listed, which leaves the rest unchecked.
 */
size_t check_naming_unique_accounts(const check_naming_level *level, check_account *accounts, size_t capacity,
                                    int *overflowed);

/** Whether a level makes the repo shared and states applications, so its dependencies must be placed. */
int check_naming_needs_dependencies(const check_naming_chain *chain);

/**
 * Refuses a dependency of a shared repo that some level of `chain` places in one of its applications, and one that
 * cannot be placed: a `url` dependency, one whose resolution answered `status` other than NAULA_OK or not CURRENT,
 * and one whose project or sub-org is ambiguous or whose own org could not be read. The dependency is placed by every
 * account its admitted homes sit in.
 */
void check_naming_dependency(cli_context *context, const check_naming_chain *chain, const naula_dependency *dependency,
                             size_t index, naula_status status, const naula_resolution *resolution,
                             check_findings *findings);

/**
 * The orgs holding one account, its own first, as `naula check` reads them (spec 8.2): found from the hosts, never from
 * a repo's own text. `chain` holds no level when no org holds the account or one could not be read or trusted, and
 * `read` tells the two apart.
 */
typedef struct cli_org_chain {
    check_naming_chain *naming;
    int read;
    const naula_org_declaration *levels[CHECK_NAMING_DEPTH];
    naula_org_chain chain;
    char declaring_id[80];
    char declaring_ids[CHECK_NAMING_DEPTH][80];
} cli_org_chain;

naula_status cli_org_of_account(cli_context *context, const naula_home *account, cli_org_chain *out);
void cli_org_chain_release(cli_org_chain *out);

/**
 * cli_org_of_account read once for each account, since it reads every repo of the account. Kept until
 * cli_kept_answers_forget, which cli_reconcile calls before a write and after one; one that could not be read is read
 * again. `orgs` stays the context's.
 */
naula_status cli_kept_org_of_account(cli_context *context, const naula_home *account, const cli_org_chain **orgs);
void cli_kept_orgs_forget(cli_context *context);

/** Whether the clone holds `commit` as a commit. */
int check_git_has_commit(const char *repository, const char *commit);

/** Whether `ancestor` is `descendant` or one of its ancestors, merges included. */
int check_git_is_ancestor(const char *repository, const char *ancestor, const char *descendant);

/** The repo.json at `commit`, format 2 or 3, into `file`; 0 when that commit holds none or one naula cannot read. */
int check_git_file_at(const char *repository, const char *commit, naula_repo_file *file);

/**
 * The commits `range` reaches that change repo.json, newest first, one per line, read to the root and never capped;
 * `first_parent` keeps to the first-parent line. Released with naula_memory_release; NULL when git failed.
 */
char *check_git_versions(const char *repository, const char *range, int first_parent);

/** Whether a commit `tip` reaches, merges included, carries a repo.json naula reads, read to the root. */
int check_git_ever_adopted(const char *repository, const char *tip);

/** The best common ancestor of `left` and `right` into `base`; 0 when they share none. */
int check_git_merge_base(const char *repository, const char *left, const char *right, char base[65]);

/** Fetches the whole commit `commit` from the clone url `url` into the clone without touching any of its refs. */
naula_status check_git_fetch_commit(const char *repository, const char *url, const char *commit,
                                    naula_refusal *refusal);

/** `git ls-remote --heads` of the clone url `url`, one `<commit>\t<ref>` per line; NULL when git failed. */
char *check_git_served_branches(const char *repository, const char *url);

/** Fetches `branch` of the clone url `url` into the clone without touching any of its refs, answering its tip. */
naula_status check_git_fetch_branch(const char *repository, const char *url, const char *branch, char tip[65],
                                    naula_refusal *refusal);

/** Every `naula-at` place the clone's origin remote keeps, one per line, NULL for none. */
char *check_git_naula_at(const char *repository);

/** Calls `each` for every whole commit in the newline-separated `commits`, stopping when it answers 0. */
void check_each_commit(const char *commits, int (*each)(void *context, const char *commit), void *context);

#endif
