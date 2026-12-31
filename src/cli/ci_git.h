#ifndef NAULA_CI_GIT_H
#define NAULA_CI_GIT_H

#include "naula/run.h"
#include "naula/status.h"

/**
 * Runs git in the checkout of a job. Every git call of `naula ci run` there is made by this one: an earlier job may have
 * named programs in the repo's own config, and git would start them with naula's environment. It refuses a git that says it
 * could not read something, whatever it exits with; any other exit code is the caller's to judge.
 */
naula_status ci_git_run(const char *repository, const char *const *arguments, naula_run_result *result,
                        naula_refusal *refusal);

/** ci_git_run for a git that has to exit with 0, and is refused with its words where it does not. */
naula_status ci_git_answer(const char *repository, const char *const *arguments, naula_run_result *result,
                           naula_refusal *refusal);

/** ci_git_answer for a git that reads `input`. */
naula_status ci_git_answer_to(const char *repository, const char *const *arguments, const char *input, size_t length,
                              naula_run_result *result, naula_refusal *refusal);

#endif
