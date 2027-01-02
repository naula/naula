#ifndef NAULA_CI_RUN_H
#define NAULA_CI_RUN_H

#include "ci_file.h"
#include "ci_source.h"
#include "naula/status.h"

/** A job of `file`, which ci_graph_read answered, and where a program its shared workflow brings comes from. */
typedef struct ci_run {
    const char *repository;
    const ci_file *file;
    const ci_job *job;
    ci_source *source;
} ci_run;

/** How many jobs one run of `run->job` runs: itself, and after it each one that judges what it wrote for a mark. */
size_t ci_run_part_count(const ci_run *run);

/** The run of the part at `index`, counted from 0, which is the job itself. */
ci_run ci_run_part(const ci_run *run, size_t index);

/** Whether a command that runs on any system names a source of a shared workflow, for which ci_run_job asks its home. */
int ci_job_has_source(const ci_job *job);

/**
 * Places the job's tools, with `--offline` only from the cache, and runs its commands in the repository one after the
 * other, their output shown, up to the first that ends with another code than 0, which `exit_code` then holds. One for other
 * systems alone is left out and said so, and a job of such alone is refused. For a job with `writes` that went through,
 * every file it changed must be named there, and every name without a star must be a plain file git does not ignore. A
 * command sees the variables of ci_environment_build alone. Each job its `marks` names then runs on what it left, with its
 * own tools and login, before anything is judged or handed over. Commits nothing.
 */
naula_status ci_run_job(const ci_run *run, int *exit_code, naula_refusal *refusal);

#endif
