#ifndef NAULA_CLI_CHECK_RUN_H
#define NAULA_CLI_CHECK_RUN_H

#include <stddef.h>
#include <stdint.h>

#include "check_internal.h"
#include "cli.h"
#include "naula/org.h"

/** The versions the change adds, kept while the homes they propose are borrowed from them. */
typedef struct version_list {
    naula_repo_file *files;
    size_t count;
    size_t capacity;
} version_list;

/** Accounts the change proposes as homes, each once, borrowed from the change's versions. */
typedef struct proposal_list {
    check_account *items;
    size_t count;
    size_t capacity;
} proposal_list;

/**
 * One run of the gate (spec 12.3), which catches honest mistakes and is no boundary against the repo's own pusher:
 * custody on the reading side is. `home` is the place the change was pushed to. `base` is the commit the change is
 * judged against: a held `--previous` the tip fast-forwards from, else their merge base with the replaced tip kept
 * in `replaced`, else the merge base with the place's working branch; empty when there is none, which judges the
 * change as a first version. Each `*_file` is that commit's format 2 repo.json when it carries one.
 */
typedef struct check_run {
    const cli_arguments *arguments;
    char *repository;
    naula_repo_file file;
    int has_file;
    int no_file;
    char root[65];
    char own_id[80];
    char root_id[80];
    naula_place home;
    int has_home;
    naula_repository home_repository;
    int home_known;
    char base[65];
    naula_repo_file base_file;
    int has_base_file;
    char replaced[65];
    naula_repo_file replaced_file;
    int has_replaced_file;
    char *new_range;
    version_list versions;
    proposal_list proposed;
    check_naming_chain naming;
    check_account_orgs home_orgs;
    int home_orgs_read;
    naula_home *derived;
    size_t derived_count;
    check_findings findings;
} check_run;

void check_add_refusal(check_findings *findings, naula_status status, const naula_refusal *refusal);
void check_out_of_memory(check_findings *findings, naula_status status);
int check_is_unheard(naula_status status);

/** The number `home`'s provider answers for its account and `name`, 0 for none or no answer. */
uint64_t check_find_number(cli_context *context, const naula_home *home, const char *name);

/** Whether `account` is the account of the place the change was pushed to. */
int check_is_home_account(const check_run *run, const check_account *account);

void check_find_places(check_run *run);
void check_look_up_home(check_run *run, cli_context *context);
/** The base and the replaced tip; `context` NULL holds only what the clone already has. */
void check_find_base(check_run *run, cli_context *context);
void check_collect_proposals(check_run *run);
void check_read_orgs(check_run *run, cli_context *context);

/**
 * The homes rule of check_read_orgs alone (spec 7.2, 12.3 step 3): reads the org of the pushed place's account and of
 * every proposed home, and judges each proposal (`home-unheld`, `home-outside-orgs`). Reads nothing when the change
 * proposes no home.
 */
void check_judge_homes(check_run *run, cli_context *context);
void check_missing_file(check_run *run);
void check_run_release_base(check_run *run);

/** The levels `--home`'s account climbs, its own org first, as the library's chain over `levels`; answers the count. */
size_t check_home_chain(const check_run *run, const naula_org_declaration **levels, size_t capacity,
                        naula_org_chain *chain);

/** The homes the run judges the repo by: those its file states, else those its org derives. */
const naula_home *check_homes_of(const check_run *run, size_t *count);

/**
 * The org of the place the change was pushed to, found from its host and never from the file's text, derives the
 * repo's homes (spec 8.2.1): a file stating none is confirmed only where that org places it in the pushed place's
 * account (`homes-underivable`, `home-not-placed`), and a file stating exactly those is noted `homes-derivable`, unless
 * some version of its history states a home the list drops.
 */
void check_derived_homes(check_run *run);

/**
 * A rename keeps the import name (spec 7.1): one that changes the import name, which is `name` where the base leaves
 * `importName` out, is `import-name-would-change`, with the line that keeps it.
 */
void check_import_name_kept(check_run *run);

/** The id rules of spec 12.3 step 5; `context` NULL judges only what the clone's own history can. */
void check_identity(check_run *run, cli_context *context);

/** The branch `--ref` names, `refs/heads/` dropped; NULL when the pushed ref is unknown. */
const char *check_pushed_branch(const check_run *run);

/**
 * The version standard's rules for every `implements` entry (intisy/docs VERSIONS.md), each judged against the
 * standard its repo's true tip declares: `standard-unsupported` below its `oldest`, above its `version`, or naming a
 * repo that declares none; `standard-behind` below its `version`.
 */
void check_implementations(check_run *run, cli_context *context);

/**
 * `standard-behind` for dependency `index`, resolved as `resolution`, when its repo's true tip declares a standard
 * and the repo.json at the pinned commit states a lower version or none.
 */
void check_dependency_standard(check_run *run, cli_context *context, size_t index,
                               const naula_resolution *resolution);

#endif
