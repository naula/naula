#ifndef NAULA_CHAIN_H
#define NAULA_CHAIN_H

#include <stddef.h>

#include "checkout_places.h"
#include "cli.h"

/**
 * A pin the chain moves to `target`'s commit `to`, empty while that commit is yet to land. `dependency` is the entry of the
 * repo's file it is, and `path` where that one is checked out, borrowed from the file or NULL.
 */
typedef struct chain_move {
    size_t target;
    char from[65];
    char to[65];
    size_t dependency;
    const char *path;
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
 * folder where no host did. `unread` says why nothing sure is known of the repo, which holds back what depends on it, or
 * NULL. `folders` lie beneath the root, and each of `origins` is a set of places some checkout of it is from. `needs` are
 * the repos of the chain it must not go ahead of. `doubt` is what could not be told of its own pins, which holds it back,
 * or NULL. `step` is where it lands, 0 for a repo that does not: it is current, or is named with its reason in `left_out`,
 * where `is_left_out`, or in `failures`, where `would_fail`.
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
    int would_fail;
    int has_a_pin_left;
    char *doubt;
    size_t *needs;
    size_t need_count;
    size_t step;
    chain_move *moves;
    size_t move_count;
    chain_passed *passed;
    size_t passed_count;
    /** The workflows a push to its working branch starts and one to an update branch does not. */
    char **later;
    size_t later_count;
} chain_repo;

/**
 * A repo no one is to touch, in `left_out`; in `held`, one that lands or would fail, and keeps the pins its task holds.
 */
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

/**
 * A repo of no checkout here that some repo depends on, resolved once for each `at` and commit it is pinned by, since
 * custody starts from both. `unheard` names a home that may know a newer commit, NULL for none.
 */
typedef struct chain_outsider {
    const naula_reference *reference;
    const char *commit;
    naula_resolution resolution;
    char *unread;
    char *unheard;
} chain_outsider;

typedef struct chain {
    cli_context *context;
    const char *root;
    /** Sorted by name, then id, once they are read. */
    chain_repo *repos;
    size_t repo_count;
    int has_starts;
    chain_left_out *left_out;
    size_t left_out_count;
    chain_left_out *held;
    size_t held_count;
    chain_unmoved *unmoved;
    size_t unmoved_count;
    chain_failure *failures;
    size_t failure_count;
    chain_outsider *outsiders;
    size_t outsider_count;
    /** The repos passed over as archived, each once, by the name their host gives them. */
    char **archived;
    size_t archived_count;
    /** The folders whose `.git` git cannot read, each with the reason. */
    char **unreadable;
    size_t unreadable_count;
    size_t step_count;
    size_t landing_count;
    size_t current_count;
    int is_incomplete;
    /** What could not be read, which makes it incomplete, each with the reason. */
    char **unread;
    size_t unread_count;
} chain;

/** Whether the words after `update` ask for the chain, which takes other options. */
int chain_is_asked(int count, char **values);
int chain_command(int count, char **values);

/** `items` with room for one more, zeroed; NULL, with `items` as it was, when memory ran out. */
void *chain_grow(void *items, size_t count, size_t size);

/** Sorts `items`, equal ones keeping their order. */
naula_status chain_sort(void *items, size_t count, size_t size, int (*compare)(const void *left, const void *right));

/** The repo of that id, `repo_count` for none. */
size_t chain_find(const chain *chain, const char *id);
/**
 * The repo the dependency is of, `repo_count` for none: the one of its id, else one that could not be read and whose
 * checkout leads to a place the dependency's `at` names, or to a home of which nobody can say that it is another.
 */
size_t chain_find_target(const chain *chain, const naula_dependency *dependency);
/** The part of `<account>/<name>` a person calls the repo by. */
const char *chain_short_name(const char *name);
/** The repo's short name, or its whole one where another repo the plan knows shares it. */
const char *chain_called(const chain *chain, const char *name);
/** Why something could not be read, naming the option that accepts it where there is one; NULL when memory ran out. */
char *chain_reason(const cli_context *context, const char *id, const naula_refusal *refusal);
/** Takes `reason` over, NULL being a reason no memory was left for. */
naula_status chain_leave_out(chain *chain, size_t repo, char *reason);
void chain_repo_release(chain_repo *repo);
/** Makes the plan incomplete, as what `why` says of `name` could not be read; the same is kept once. */
naula_status chain_note_unread(chain *chain, const char *name, const char *why);
/** Adds a copy of `text` to a list of texts. */
naula_status chain_add_text(char ***list, size_t *count, const char *text);
/** Says in `*words` which home of the resolution was not heard and so may know a newer commit, NULL where all were. */
naula_status chain_unheard_home(const naula_resolution *resolution, char **words);

/** Finds the repos checked out beneath the root and reads each from its home. */
naula_status chain_read(chain *chain, naula_refusal *refusal);

/** Orders the repos and fills what moves, what is left out, what stays and what would fail. */
naula_status chain_plan(chain *chain, naula_refusal *refusal);

/** Weighs each own pin of a repo of the chain, those of the repos before it weighed already. */
naula_status chain_move_pins(chain *chain, size_t repo);
/** Names the pins a task holds which the chain would move: as held in a repo that lands, else as left out. */
naula_status chain_leave_pinned(chain *chain);
#define CHAIN_NAMED_BY_URL "named by url, so naula cannot tell whether it is behind"

/**
 * Lists every dependency named by url that has no line yet, of repos outside the chain too, since none can tell whether it
 * leads to it.
 */
naula_status chain_list_urls(chain *chain);
/** Lists a dependency of which `reason` says what is not known, and the plan as incomplete. */
naula_status chain_list_unproven(chain *chain, size_t repo, const naula_dependency *dependency, const char *reason);
/** Lists the copied entries of repos of the chain. */
naula_status chain_list_copies(chain *chain);
void chain_moves_release(chain *chain);

/**
 * The plan as text or as one line of JSON, which is an event of its own where it `is_landed` next. NAULA_OUT_OF_MEMORY
 * prints nothing.
 */
naula_status chain_print(const chain *chain, int as_json, int is_landed);

#endif
