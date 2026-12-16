#include "status_judge.h"

#include <string.h>

#include "naula/memory.h"

const char *status_code_text(status_code code) {
    static const char *const texts[] = {
        "unreadable", "no-remote", "unpushed",        "in-progress", "changed",      "untracked", "stashed",
        "diverged",   "behind",    "deleted",         "submodule-moved", "no-upstream", "cloned-twice", "tag-only",
        "already-there",
    };
    return texts[code];
}

static status_section section_of(status_code code) {
    switch (code) {
        case STATUS_NO_REMOTE:
        case STATUS_UNPUSHED:
        case STATUS_IN_PROGRESS:
        case STATUS_CHANGED:
        case STATUS_UNTRACKED:
        case STATUS_STASHED:
            return STATUS_ONLY_HERE;
        case STATUS_DIVERGED:
        case STATUS_BEHIND:
        case STATUS_DELETED:
        case STATUS_SUBMODULE_MOVED:
            return STATUS_OUT_OF_DATE;
        case STATUS_UNREADABLE:
            return STATUS_CANNOT_READ;
        case STATUS_TAG_ONLY:
        case STATUS_ALREADY_THERE:
            return STATUS_FOR_INFORMATION;
        default:
            return STATUS_NOTHING;
    }
}

/** Adds a finding behind those said before or with it. */
static naula_status add_finding(status_row *row, status_finding finding) {
    status_finding *grown = naula_memory_reallocate(row->findings, (row->finding_count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    row->findings = grown;
    size_t place = row->finding_count++;
    for (; place > 0 && grown[place - 1].code > finding.code; place--) {
        grown[place] = grown[place - 1];
    }
    grown[place] = finding;
    return NAULA_OK;
}

static naula_status add_when(int found, status_row *row, status_finding finding) {
    return found ? add_finding(row, finding) : NAULA_OK;
}

static naula_status judge_tree(status_row *row, const status_tree *tree, const char *worktree) {
    if (tree->unreadable != NULL) {
        return add_finding(row, (status_finding){STATUS_UNREADABLE, 1, 0, tree->unreadable, worktree, 0});
    }
    int diverged = tree->ahead > 0 && tree->behind > 0;
    const status_finding found[] = {
        {STATUS_IN_PROGRESS, 1, 0, tree->in_progress, worktree, 0},
        {STATUS_CHANGED, tree->changed, 0, NULL, worktree, 0},
        {STATUS_UNTRACKED, tree->untracked, 0, NULL, worktree, 0},
        {STATUS_DIVERGED, diverged ? tree->ahead : 0, tree->behind, tree->branch, worktree, 0},
        {STATUS_BEHIND, diverged ? 0 : tree->behind, tree->behind, tree->branch, worktree, 0},
        {STATUS_DELETED, tree->deleted, 0, NULL, worktree, 0},
        {STATUS_SUBMODULE_MOVED, tree->submodules_moved, 0, tree->first_moved_submodule, worktree, 0},
    };
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < sizeof found / sizeof found[0]; index++) {
        int is_there = found[index].code == STATUS_IN_PROGRESS ? found[index].text != NULL : found[index].count > 0;
        status = add_when(is_there, row, found[index]);
    }
    return status;
}

static naula_status judge_branches(status_row *row, const status_repo *repo, int all) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < repo->branch_count; index++) {
        const status_branch *branch = &repo->branches[index];
        status_finding finding = {STATUS_UNPUSHED, branch->kept, 0, branch->name, branch->worktree, branch->by_others};
        if (branch->kept == 0) {
            finding.code = STATUS_ALREADY_THERE;
            finding.count = branch->commits;
        }
        status = add_when(branch->kept > 0 || all, row, finding);
    }
    return status;
}

/** Whether being without an upstream is worth saying: only beside another finding, and where there is a remote. */
static int lacks_an_upstream(const status_row *row, const status_repo *repo) {
    const status_tree *tree = &repo->trees[0];
    return row->finding_count > 0 && repo->far_remote_count > 0 && tree->unreadable == NULL && tree->branch != NULL &&
           tree->upstream == NULL;
}

static naula_status judge_repo(status_row *row, const status_repo *repo, int all) {
    if (!repo->read) {
        return NAULA_OK;
    }
    int is_whole = repo->unreadable == NULL && repo->trees[0].unreadable == NULL;
    int has_no_remote = repo->far_remote_count == 0 && (is_whole || repo->has_local_remote);
    naula_status status = add_when(repo->unreadable != NULL && repo->trees[0].unreadable == NULL, row,
                                   (status_finding){STATUS_UNREADABLE, 1, 0, repo->unreadable, NULL, 0});
    if (status == NAULA_OK) {
        status = add_when(has_no_remote, row, (status_finding){STATUS_NO_REMOTE, 1, 0, repo->remote, NULL, 0});
    }
    for (size_t index = 0; status == NAULA_OK && index < repo->tree_count; index++) {
        status = judge_tree(row, &repo->trees[index], index == 0 ? NULL : repo->trees[index].shown);
    }
    if (status == NAULA_OK) {
        status = judge_branches(row, repo, all);
    }
    if (status == NAULA_OK) {
        status = add_when(repo->stashes > 0, row, (status_finding){STATUS_STASHED, repo->stashes, 0, NULL, NULL, 0});
    }
    if (status == NAULA_OK) {
        status = add_when(lacks_an_upstream(row, repo), row, (status_finding){STATUS_NO_UPSTREAM, 1, 0, NULL, NULL, 0});
    }
    if (status == NAULA_OK) {
        status = add_when(repo->tag_only > 0, row, (status_finding){STATUS_TAG_ONLY, repo->tag_only, 0, NULL, NULL, 0});
    }
    return status;
}

static char folded(char character) {
    if (character >= 'A' && character <= 'Z') {
        return (char)(character - 'A' + 'a');
    }
    return character == ':' ? '/' : character;
}

const char *status_remote_name(const char *url, size_t *length) {
    const char *scheme = strstr(url, "://");
    const char *name = scheme == NULL ? url : scheme + 3;
    size_t host = strcspn(name, "/");
    for (size_t index = host; index > 0; index--) {
        if (name[index - 1] == '@') {
            name += index;
            break;
        }
    }
    *length = strlen(name);
    while (*length > 0 && name[*length - 1] == '/') {
        --*length;
    }
    if (*length > 4 && strncmp(name + *length - 4, ".git", 4) == 0) {
        *length -= 4;
    }
    return name;
}

int status_same_remote(const char *left, const char *right) {
    size_t left_length = 0;
    size_t right_length = 0;
    const char *first = status_remote_name(left, &left_length);
    const char *second = status_remote_name(right, &right_length);
    if (left_length != right_length) {
        return 0;
    }
    for (size_t index = 0; index < left_length; index++) {
        if (folded(first[index]) != folded(second[index])) {
            return 0;
        }
    }
    return 1;
}

static int may_be_a_clone(const status_repo *repo) {
    return repo->fold == STATUS_NOT_FOLDED && repo->read && repo->far_remote_count > 0 && repo->remote != NULL;
}

static naula_status group_clones(status_answer *answer) {
    for (size_t index = 0; index < answer->row_count; index++) {
        status_row *row = &answer->rows[index];
        if (row->clone_group != 0 || !may_be_a_clone(row->repo)) {
            continue;
        }
        for (size_t other = index + 1; other < answer->row_count; other++) {
            status_row *twin = &answer->rows[other];
            if (twin->clone_group != 0 || !may_be_a_clone(twin->repo) ||
                !status_same_remote(row->repo->remote, twin->repo->remote)) {
                continue;
            }
            row->clone_group = row->clone_group == 0 ? ++answer->clone_group_count : row->clone_group;
            twin->clone_group = row->clone_group;
        }
        for (size_t twin = index; row->clone_group != 0 && twin < answer->row_count; twin++) {
            status_finding finding = {STATUS_CLONED_TWICE, 1, 0, NULL, NULL, 0};
            if (add_when(answer->rows[twin].clone_group == row->clone_group, &answer->rows[twin], finding) != NAULA_OK) {
                return NAULA_OUT_OF_MEMORY;
            }
        }
    }
    return NAULA_OK;
}

static int has_finding(const status_row *row, status_code code) {
    for (size_t index = 0; index < row->finding_count; index++) {
        if (row->findings[index].code == code) {
            return 1;
        }
    }
    return 0;
}

static void place_row(status_row *row, int all) {
    row->section = STATUS_NOTHING;
    for (size_t index = 0; index < row->finding_count; index++) {
        status_section section = section_of(row->findings[index].code);
        row->section = section < row->section ? section : row->section;
    }
    const status_repo *repo = row->repo;
    int is_nested_work = repo->fold == STATUS_NESTED && repo->far_remote_count > 0 && row->section == STATUS_ONLY_HERE;
    int is_shown = all || repo->fold == STATUS_NOT_FOLDED || is_nested_work;
    row->listed = is_shown && row->section != STATUS_NOTHING && (all || row->section != STATUS_FOR_INFORMATION);
}

static void count_fold(status_fold_count *count, const status_row *row) {
    count->total++;
    count->with_findings += row->section < STATUS_FOR_INFORMATION;
}

static void count_unlisted(status_answer *answer, const status_row *row, int all) {
    int has_tag_only = has_finding(row, STATUS_TAG_ONLY);
    answer->tag_only += has_tag_only && !all && row->repo->fold == STATUS_NOT_FOLDED;
    if (!row->repo->read) {
        answer->not_read++;
    } else if (row->listed) {
        return;
    } else if (row->repo->fold == STATUS_QUIET && !all) {
        count_fold(&answer->quiet, row);
    } else if (row->repo->fold == STATUS_ARCHIVED && !all) {
        count_fold(&answer->archived, row);
    } else if (row->repo->fold == STATUS_NESTED && !all) {
        count_fold(&answer->nested, row);
    } else if (row->clone_group == 0 && !has_tag_only) {
        answer->nothing++;
    }
}

static void count_fetch(status_answer *answer, const status_repo *repo) {
    answer->never_fetched += repo->fetched == 0 && repo->read && repo->far_remote_count > 0;
    if (repo->fetched > 0 && (answer->oldest_fetch == 0 || repo->fetched < answer->oldest_fetch)) {
        answer->oldest_fetch = repo->fetched;
    }
}

naula_status status_judge(const status_scan *scan, int all, status_answer *answer) {
    memset(answer, 0, sizeof *answer);
    answer->rows = naula_memory_allocate((scan->count + 1) * sizeof *answer->rows);
    if (answer->rows == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(answer->rows, 0, (scan->count + 1) * sizeof *answer->rows);
    answer->row_count = scan->count;
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < scan->count; index++) {
        status_row *row = &answer->rows[index];
        row->repo = &scan->repos[index];
        row->shown = scan->repos[index].trees[0].shown;
        status = judge_repo(row, row->repo, all);
    }
    if (status == NAULA_OK) {
        status = group_clones(answer);
    }
    for (size_t index = 0; status == NAULA_OK && index < answer->row_count; index++) {
        status_row *row = &answer->rows[index];
        place_row(row, all);
        count_unlisted(answer, row, all);
        if (all || row->repo->fold == STATUS_NOT_FOLDED) {
            count_fetch(answer, row->repo);
        }
    }
    if (status != NAULA_OK) {
        status_answer_release(answer);
    }
    return status;
}

void status_answer_release(status_answer *answer) {
    for (size_t index = 0; index < answer->row_count; index++) {
        naula_memory_release(answer->rows[index].findings);
    }
    naula_memory_release(answer->rows);
    memset(answer, 0, sizeof *answer);
}
