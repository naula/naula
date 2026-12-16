#ifndef NAULA_STATUS_JUDGE_H
#define NAULA_STATUS_JUDGE_H

#include "status_internal.h"

/** In the order a row says them. */
typedef enum status_code {
    STATUS_UNREADABLE = 0,
    STATUS_NO_REMOTE,
    STATUS_UNPUSHED,
    STATUS_IN_PROGRESS,
    STATUS_CHANGED,
    STATUS_UNTRACKED,
    STATUS_STASHED,
    STATUS_DIVERGED,
    STATUS_BEHIND,
    STATUS_DELETED,
    STATUS_SUBMODULE_MOVED,
    STATUS_NO_UPSTREAM,
    STATUS_CLONED_TWICE,
    STATUS_TAG_ONLY,
    STATUS_ALREADY_THERE
} status_code;

/** The code as the JSON answer writes it. */
const char *status_code_text(status_code code);

/** The first a row's findings fit; `STATUS_FOR_INFORMATION` is listed only when all is asked for. */
typedef enum status_section {
    STATUS_ONLY_HERE = 0,
    STATUS_OUT_OF_DATE = 1,
    STATUS_CANNOT_READ = 2,
    STATUS_FOR_INFORMATION = 3,
    STATUS_NOTHING = 4
} status_section;

/**
 * `count` is the commits, files or stashes, or how far ahead a diverged branch is. `text` is the branch, submodule,
 * operation, local remote or reason, NULL where there is none, and points into the scan, as `worktree` does, which is
 * NULL for the row's own.
 */
typedef struct status_finding {
    status_code code;
    size_t count;
    size_t behind;
    const char *text;
    const char *worktree;
    int by_others;
} status_finding;

typedef struct status_row {
    const status_repo *repo;
    const char *shown;
    int listed;
    status_section section;
    status_finding *findings;
    size_t finding_count;
    size_t clone_group;
} status_row;

typedef struct status_fold_count {
    size_t total;
    size_t with_findings;
} status_fold_count;

/**
 * Every repo of the scan in its order. `clone_group` is 0, or the same number for the rows whose repos have one remote.
 * The counts are of what no row lists; `tag_only` is of unfolded repos whose row leaves that finding out, as the text
 * does until all is asked for. Of the fetches, those of folded repos are left out likewise; `never_fetched` counts the
 * repos with a remote and no fetch on record, whose remote-tracking branches are as old as their clone.
 */
typedef struct status_answer {
    status_row *rows;
    size_t row_count;
    size_t clone_group_count;
    status_fold_count quiet;
    status_fold_count archived;
    status_fold_count nested;
    size_t not_read;
    size_t tag_only;
    size_t nothing;
    int64_t oldest_fetch;
    size_t never_fetched;
} status_answer;

/** Judges the scan, asking neither git nor the disk. The answer points into the scan, which must outlive it. */
naula_status status_judge(const status_scan *scan, int all, status_answer *answer);
void status_answer_release(status_answer *answer);

/** Whether two remote urls name one repository, however each writes its scheme, user, ending and letter case. */
int status_same_remote(const char *left, const char *right);

/** The part of `url` that names the repository, `<host>/<path>`, its length in `*length`. */
const char *status_remote_name(const char *url, size_t *length);

#endif
