#ifndef NAULA_CI_WORKFLOWS_H
#define NAULA_CI_WORKFLOWS_H

#include "cJSON.h"
#include "naula/status.h"

/** Beside the ci.json of `.naula`; each file in it holds jobs and nothing else. */
#define CI_WORKFLOWS_FOLDER "workflows"

/**
 * Adds the jobs of `<folder>/workflows/<name>.json` to those of `root`, the ci.json of `folder`, file by file in the
 * order of their names, so the rest of naula reads one list. Refused with `ci-workflow-invalid`, naming the file, for
 * one that holds anything but jobs, and with `ci-job-twice` for a job named before. Adds nothing where the folder is
 * not there.
 */
naula_status ci_workflows_join(const char *folder, cJSON *root, naula_refusal *refusal);

#endif
