#ifndef NAULA_CI_MARK_H
#define NAULA_CI_MARK_H

#include "ci_remote.h"
#include "ci_texts.h"

/**
 * ci_remote_push for a commit that has to carry the checks `marks` names, which a host asks for before its branch takes it.
 * The host marks only a commit it holds, so it is put under `refs/promotion/<commit>` first, which no rule of a branch
 * covers, and taken from there at the end, whatever came of it. Where the repo is there says `NAULA_CI_PLACE`, as
 * `github:42`, and `NAULA_CI_TOKEN` has to hold the right to mark. Without marks it is that push alone.
 */
naula_status ci_mark_and_push(const ci_remote *remote, const ci_texts *marks, const char *commit, naula_refusal *refusal);

#endif
