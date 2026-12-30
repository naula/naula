#ifndef NAULA_CI_RUN_H
#define NAULA_CI_RUN_H

#include "ci_file.h"
#include "naula/status.h"

/**
 * Runs the job's commands in `repository` one after the other, their output shown, up to the first that ends with another
 * code than 0, which `exit_code` then holds. One for other systems alone is left out and said so, and a job of such alone
 * is refused. For a job with `writes` that went through, every file it changed must be named
 * there, and every name without a star must be a plain file git does not ignore. A command sees
 * the variables of ci_environment_build alone. Commits nothing.
 */
naula_status ci_run_job(const char *repository, const ci_job *job, int *exit_code, naula_refusal *refusal);

#endif
