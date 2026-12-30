#ifndef NAULA_CI_COMMIT_H
#define NAULA_CI_COMMIT_H

#include "ci_file.h"
#include "naula/status.h"

/**
 * Commits the files `naula ci run --files` left in `folder` onto the newest tip of the home's default branch and pushes
 * that one commit. It runs no command of ci.json, and works in a git folder of its own beside those files, so the
 * checkout is only read, for its ci.json, its origin and how it lays the files down. Only files `writes` names are
 * written, byte for byte, each with the mode it has at the tip; a file a star names and the job no longer made is
 * removed; a file as the checkout lays it down is unchanged, and nothing is committed where nothing differs. Refused
 * with `ci-changed-meanwhile` when one of those files is at the tip another than where the job started. Its author and
 * committer are `NAULA_CI_AUTHOR` and `NAULA_CI_COMMITTER`, each `name <mail>`, and both must be given.
 */
naula_status ci_commit_job(const char *repository, const ci_job *job, const char *folder, naula_refusal *refusal);

#endif
