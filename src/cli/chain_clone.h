#ifndef NAULA_CHAIN_CLONE_H
#define NAULA_CHAIN_CLONE_H

#include <stddef.h>

#include "cli.h"
#include "disk.h"

/** Where the clone keeps the home's branches. */
#define CHAIN_CLONE_BRANCHES "refs/naula/home/"

/** Fetching, pushing and signing each end after this long, since a person may be needed and none is there. */
#define CHAIN_CLONE_TIME_LIMIT_MILLISECONDS (10u * 60u * 1000u)

/**
 * naula's own clone of one home, at `<cache>/chain/<hex of its url>`, held by this run alone while it is open. Nothing of
 * the user's git configuration runs in it: no hook, no filter, no file monitor, and no file is converted on its way.
 * `is_new` says that this run made it, so nothing in it is damaged by an earlier one.
 */
typedef struct chain_clone {
    char *folder;
    char *name;
    char *path;
    char *url;
    disk_lock *lock;
    int is_sha256;
    int is_new;
} chain_clone;

/** The first `digits` of the hex of sha256 over `text`, with a NUL, into `hex`. */
void chain_clone_hash(const char *text, size_t digits, char *hex);

/** Opens the clone of `url` into the zeroed `clone`, making it where none stands whole; waits for another run's. */
naula_status chain_clone_open(const char *cache_directory, const char *url, int is_sha256, chain_clone *clone,
                              naula_refusal *refusal);
/** Takes the clone anew, for one that turned out to be damaged. */
naula_status chain_clone_renew(chain_clone *clone, naula_refusal *refusal);
void chain_clone_close(chain_clone *clone);

/** Fetches `branch` and every `naula-update/` branch of the home, forgetting those of these it has no more. */
naula_status chain_clone_fetch(const chain_clone *clone, const char *branch, naula_refusal *refusal);

/**
 * Git in the clone and never in a repo around it, with `variables` as naula_run takes them, NULL for none. A git that
 * failed is NAULA_OK with its exit code.
 */
naula_status chain_clone_try(const chain_clone *clone, const char *const *arguments, const char *const *variables,
                             const naula_run_limits *limits, naula_run_result *result, naula_refusal *refusal);

/** chain_clone_try refusing a git that failed, as cli_git does. */
naula_status chain_clone_git(const chain_clone *clone, const char *const *arguments, naula_run_result *result,
                             naula_refusal *refusal);

/** chain_clone_git for an answer of one line, released with naula_memory_release; NULL `line` where none is wanted. */
naula_status chain_clone_ask(const chain_clone *clone, const char *const *arguments, char **line, naula_refusal *refusal);

/**
 * Pushes `commit` to the home's `branch` and to nothing else, whatever the user's configuration pushes along. Nothing here
 * forces it, so git refuses it where the branch holds a commit this one does not. `result` says what became of it.
 */
naula_status chain_clone_push(const chain_clone *clone, const char *commit, const char *branch, naula_run_result *result,
                              naula_refusal *refusal);

/** The commit the home's `branch` was at when it was fetched, empty where it has none. */
naula_status chain_clone_tip(const chain_clone *clone, const char *branch, char tip[65], naula_refusal *refusal);

/** The bytes of repo.json at `commit`, in `result`, and its mode in `mode`. */
naula_status chain_clone_file(const chain_clone *clone, const char *commit, char mode[8], naula_run_result *result,
                              naula_refusal *refusal);

/** Puts the work tree at `commit`, whatever it held. */
naula_status chain_clone_check_out(const chain_clone *clone, const char *commit, naula_refusal *refusal);

#endif
