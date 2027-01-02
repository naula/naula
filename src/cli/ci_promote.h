#ifndef NAULA_CI_PROMOTE_H
#define NAULA_CI_PROMOTE_H

#include "ci_file.h"
#include "naula/status.h"

/**
 * Merges the commit `repository` has checked out, which has to be on the development branch of its `origin`, into the default
 * branch there, and pushes that one merge, never by force. The merge holds that commit's files, but for those the `writes`
 * of any job name: the default branch keeps its own, since the jobs commit them there. Refused with
 * `ci-default-branch-ahead` is a default branch that holds work the commit lacks, as the merge would drop it. It works in a
 * git folder of its own in `folder` and runs nothing of the repo. People are given as to ci_commit_job, and
 * the merge carries the checks the `marks` of `job` name, as ci_mark_and_push says.
 */
naula_status ci_promote(const char *repository, const ci_file *file, const ci_job *job, const char *folder,
                        naula_refusal *refusal);

#endif
