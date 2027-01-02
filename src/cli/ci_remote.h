#ifndef NAULA_CI_REMOTE_H
#define NAULA_CI_REMOTE_H

#include "ci_commit_git.h"
#include "naula/status.h"

/**
 * The home a job's commit goes to: the `origin` of the checkout, and there the default branch, which the host names.
 * With `NAULA_CI_TOKEN` set git logs in with it, as the user `NAULA_CI_USER`, at that address's host alone and over
 * https alone. The token stands in naula's own environment and in that of a git that talks to the home, and nowhere
 * else: git asks for it by the variable's name, and it is cut from what git says.
 */
typedef struct ci_remote {
    const ci_commit_git *git;
    char *url;
    char *branch;
    /** The setting that hands the token to git, NULL without one. */
    char *login;
} ci_remote;

naula_status ci_remote_open(ci_commit_git *git, const char *repository, ci_remote *remote, naula_refusal *refusal);

/** Fetches the default branch as it stands now, without its history, and answers its commit. */
naula_status ci_remote_fetch_tip(const ci_remote *remote, char tip[65], naula_refusal *refusal);

/** Fetches `commit`, a whole id, without its history. */
naula_status ci_remote_fetch_commit(const ci_remote *remote, const char *commit, naula_refusal *refusal);

/** Fetches both long-lived branches with their history, and answers the default branch's tip and development's. */
naula_status ci_remote_fetch_branches(const ci_remote *remote, char tip[65], char development[65], naula_refusal *refusal);

/** Puts `commit` under `ref` there, or takes `ref` away for NULL. */
naula_status ci_remote_put(const ci_remote *remote, const char *commit, const char *ref, naula_refusal *refusal);

/** Moves the default branch forward to `commit`; refused with git's own words where the host does not take it. */
naula_status ci_remote_push(const ci_remote *remote, const char *commit, naula_refusal *refusal);

void ci_remote_close(ci_remote *remote);

#endif
