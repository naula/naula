#ifndef NAULA_CI_CLEAN_H
#define NAULA_CI_CLEAN_H

#include "ci_before.h"

/**
 * Refuses a checkout where a file `writes` names is not as the commit in `before` has it, since what a person or an earlier
 * run left there could not be told from the job's own work: one changed, staged or in no commit is
 * `ci-file-changed-before`. The bytes are compared, so what the index says of a file (`skip-worktree`,
 * `assume-unchanged`) hides none, and one that a checkout lays down in other bytes (`eol`, `ident`) counts as the same.
 * No filter is started: a file one with a program of its own converts is judged by its bytes alone and refused with
 * `ci-file-filtered`.
 */
naula_status ci_clean_check(const char *repository, const ci_job *job, const ci_before *before, naula_refusal *refusal);

/** The refusal of `path` as one that is not as the commit has it. */
naula_status ci_clean_refuse(const char *path, naula_refusal *refusal);

#endif
