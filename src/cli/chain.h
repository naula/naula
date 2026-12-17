#ifndef NAULA_CHAIN_H
#define NAULA_CHAIN_H

#include <stddef.h>

#include "checkout_places.h"
#include "cli.h"

/** A pin the chain moves to `target`'s commit `to`, empty while that commit is yet to land. */
typedef struct chain_move {
    size_t target;
    char from[65];
    char to[65];
} chain_move;

/**
 * What moving the pin `pin` forward answered: the newest commit that passed, or why none is there. `is_of_this_pin`: the
 * true tip has no CI, so whether it was taken hangs on the pin.
 */
typedef struct chain_passed {
    char pin[65];
    char found[65];
    char *reason;
    int is_of_this_pin;
} chain_passed;

/**
 * One repo checked out beneath the root, however often. `name` is `<account>/<name>` as its host says it, or its first
 * folder where `unread` says why nothing is known of it. `folders` lie beneath the root, and each of `origins` is a set of
 * places some checkout of it is from. `step` is where it lands, 0 for a repo that does not; one that is `is_left_out` is
 * named with its reason in `left_out`.
 */
typedef struct chain_repo {
    char *id;
    char *name;
    char *home;
    char **folders;
    size_t folder_count;
    checkout_places *origins;
    size_t origin_count;
    naula_resolution resolution;
    char *unread;
    int is_start;
    int is_in_chain;
    int is_left_out;
    int has_a_pin_left;
    size_t step;
    chain_move *moves;
    size_t move_count;
    chain_passed *passed;
    size_t passed_count;
} chain_repo;

typedef struct chain_left_out {
    size_t repo;
    char *reason;
} chain_left_out;

typedef enum chain_staying {
    CHAIN_STAYS_BEHIND = 0,
    CHAIN_STAYS_COPIED = 1,
    CHAIN_STAYS_FOR_A_REASON = 2
} chain_staying;

/**
 * A dependency that stays as it is in `repos`. `detail` is the place of a copied entry or the reason, NULL where it is
 * only behind, by `behind` commits at most. `folder` is the word `naula update` takes for it, or for what it is copied in.
 */
typedef struct chain_unmoved {
    char *id;
    char *name;
    chain_staying kind;
    char *detail;
    char *folder;
    size_t behind;
    int is_behind_by_several;
    size_t *repos;
    size_t repo_count;
} chain_unmoved;

typedef struct chain_failure {
    size_t repo;
    char code[64];
    char *detail;
    const char *fix;
} chain_failure;

/** A repo of no checkout here that some repo depends on, resolved once for each `at` it is named by. */
typedef struct chain_outsider {
    const naula_reference *reference;
    naula_resolution resolution;
    char *unread;
} chain_outsider;

typedef struct chain {
    cli_context *context;
    const char *root;
    chain_repo *repos;
    size_t repo_count;
    int has_starts;
    chain_left_out *left_out;
    size_t left_out_count;
    chain_unmoved *unmoved;
    size_t unmoved_count;
    chain_failure *failures;
    size_t failure_count;
    chain_outsider *outsiders;
    size_t outsider_count;
    size_t step_count;
    size_t landing_count;
    size_t current_count;
    int is_incomplete;
} chain;

/** Whether the words after `update` ask for the chain, which takes other options. */
int chain_is_asked(int count, char **values);
int chain_command(int count, char **values);

/** `items` with room for one more, zeroed; NULL, with `items` as it was, when memory ran out. */
void *chain_grow(void *items, size_t count, size_t size);

/** The repo of that id, `repo_count` for none. */
size_t chain_find(const chain *chain, const char *id);
/** The part of `<account>/<name>` a person calls the repo by. */
const char *chain_short_name(const char *name);
/** The repo's short name, or its whole one where another repo the plan knows shares it. */
const char *chain_called(const chain *chain, const char *name);
/** Why something could not be read, naming the option that accepts it where there is one; NULL when memory ran out. */
char *chain_reason(const cli_context *context, const char *id, const naula_refusal *refusal);
/** Takes `reason` over, NULL being a reason no memory was left for. */
naula_status chain_leave_out(chain *chain, size_t repo, char *reason);

/** Finds the repos checked out beneath the root and reads each from its home. */
naula_status chain_read(chain *chain, naula_refusal *refusal);

/** Orders the repos and fills what moves, what is left out, what stays and what would fail. */
naula_status chain_plan(chain *chain, naula_refusal *refusal);

/** Weighs each own pin of a repo of the chain, those of the repos before it weighed already. */
naula_status chain_move_pins(chain *chain, size_t repo);
/** Leaves out the pins a task holds which the chain would move. */
naula_status chain_leave_pinned(chain *chain);
/** Lists the copied entries of repos of the chain. */
naula_status chain_list_copies(chain *chain);
void chain_moves_release(chain *chain);

/** The plan as text or as one line of JSON. NAULA_OUT_OF_MEMORY prints nothing. */
naula_status chain_print(const chain *chain, int as_json);

#endif
