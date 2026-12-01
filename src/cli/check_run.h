#ifndef NAULA_CLI_CHECK_RUN_H
#define NAULA_CLI_CHECK_RUN_H

#include <stddef.h>
#include <stdint.h>

#include "check_internal.h"
#include "cli.h"

/** Places to resolve from. A list built by check_add_place owns nothing; check_add_parsed_place owns its texts. */
typedef struct place_list {
    naula_place *items;
    size_t count;
    size_t capacity;
} place_list;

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
 * One run of the gate (spec 12.3). `home` is the place the change was pushed to; `known` the places the clone and
 * the caller name (its `naula-at`, `--at`). The independent base is `truth`: custody resolved from every known place
 * but `home`, whose own history is never read as a witness of its own change. `witnessed` is set when an admitted
 * home other than `home` answered; without one there is no independent base (`unwitnessed-change`). `--previous`
 * only marks which commits are new where no true tip is held; its text decides nothing.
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
    place_list known;
    naula_resolution truth;
    int has_truth;
    int witnessed;
    int home_admitted;
    int tip_held;
    char *new_range;
    version_list versions;
    proposal_list proposed;
    check_naming_chain naming;
    check_account_orgs home_orgs;
    int home_orgs_read;
    int unwitnessed_reported;
    check_findings findings;
} check_run;

void check_add_refusal(check_findings *findings, naula_status status, const naula_refusal *refusal);
void check_out_of_memory(check_findings *findings, naula_status status);
int check_is_unheard(naula_status status);

/** Whether `place` is the place the change was pushed to. */
int check_is_home(const check_run *run, const naula_place *place);

/** Adds `place` unless its number is listed, its texts borrowed; 0 when memory ran out. */
int check_add_place(place_list *places, const naula_place *place);
void check_place_list_release(place_list *places, int owned);

/** The number `home`'s provider answers for its account and `name`, 0 for none or no answer. */
uint64_t check_find_number(cli_context *context, const naula_home *home, const char *name);

/** The error `unwitnessed-change`, once a run, naming what needed an independent base. */
void check_unwitnessed(check_run *run, const char *what);

void check_find_places(check_run *run);
void check_look_up_home(check_run *run, cli_context *context);
void check_find_truth(check_run *run, cli_context *context);
void check_collect_proposals(check_run *run);
void check_read_orgs(check_run *run, cli_context *context);
void check_missing_file(check_run *run);
void check_run_release_places(check_run *run);

/** The id rules of spec 12.3 step 5; `context` NULL judges only what the clone's own history can. */
void check_identity(check_run *run, cli_context *context);

#endif
