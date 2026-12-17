#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli.h"
#include "disk.h"
#include "layout_internal.h"
#include "naula/git.h"
#include "naula/memory.h"
#include "worktrees.h"

/** `git worktree repair` came with git 2.29, and mends a worktree that moved along with its clone from 2.31 on. */
#define REPAIR_MINOR 29
#define REPAIR_BOTH_MINOR 31
#define MODULE_DEPTH 8

static const char GITDIR[] = "gitdir: ";

naula_status cli_git_kind_of(const char *folder, cli_git_kind *kind) {
    char *path = cli_join(folder, ".git");
    disk_kind found = DISK_MISSING;
    unsigned long error = 0;
    naula_status status = path == NULL ? NAULA_OUT_OF_MEMORY : disk_kind_of(path, &found, &error);
    naula_memory_release(path);
    *kind = status != NAULA_OK || found == DISK_MISSING ? CLI_GIT_NONE
            : found == DISK_FOLDER                      ? CLI_GIT_CLONE
                                                        : CLI_GIT_LEADS_ELSEWHERE;
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

/** Drops every `.` and `..` segment of the absolute `path` in place, and turns `\` into `/`. */
static void normalise(char *path) {
    size_t root = layout_filesystem_root_length(path);
    size_t length = root;
    for (size_t index = 0; path[index] != '\0'; index++) {
        path[index] = path[index] == '\\' ? '/' : path[index];
    }
    for (const char *segment = path + root; *segment != '\0';) {
        size_t size = strcspn(segment, "/");
        const char *next = segment + size + (segment[size] == '/');
        if (size == 2 && segment[0] == '.' && segment[1] == '.') {
            while (length > root && path[length - 1] != '/') {
                length--;
            }
            length -= length > root;
        } else if (size > 0 && !(size == 1 && segment[0] == '.')) {
            if (length > root) {
                path[length++] = '/';
            }
            memmove(path + length, segment, size);
            length += size;
        }
        segment = next;
    }
    path[length] = '\0';
}

/** `named` as git means it when a file in `folder` holds it. */
static char *resolved(const char *folder, const char *named) {
    char *path = layout_filesystem_root_length(named) > 0 ? naula_memory_duplicate_text(named) : cli_join(folder, named);
    if (path != NULL) {
        normalise(path);
    }
    return path;
}

/** The first line of the file at `folder`/`name`, NULL where there is none to read. */
static naula_status read_line(const char *folder, const char *name, char **line) {
    *line = NULL;
    char *path = cli_join(folder, name);
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_refusal ignored = cli_fresh_refusal();
    naula_status status = path == NULL ? NAULA_OUT_OF_MEMORY : cli_read_file(path, &bytes, &length, &ignored);
    naula_memory_release(path);
    if (status != NAULA_OK) {
        return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
    }
    char *text = (char *)bytes;
    text[strcspn(text, "\r\n")] = '\0';
    *line = text;
    return NAULA_OK;
}

naula_status cli_git_folder_named_by(const char *folder, char **git_folder) {
    *git_folder = NULL;
    char *line = NULL;
    naula_status status = read_line(folder, ".git", &line);
    if (line != NULL && strncmp(line, GITDIR, sizeof GITDIR - 1) == 0) {
        *git_folder = resolved(folder, line + sizeof GITDIR - 1);
        status = *git_folder == NULL ? NAULA_OUT_OF_MEMORY : status;
    }
    naula_memory_release(line);
    return status;
}

static int is_there(const char *folder, const char *name) {
    char *path = cli_join(folder, name);
    int there = path != NULL && cli_exists(path);
    naula_memory_release(path);
    return there;
}

/** Cuts the trailing `/.git` off the path a `gitdir` file holds, leaving the worktree's folder. */
static void cut_git(char *path) {
    size_t length = strlen(path);
    if (length > 5 && strcmp(path + length - 5, "/.git") == 0) {
        path[length - 5] = '\0';
    }
}

/** The worktree's folder the record at `record` names, read as if the record lay at `lying_at`. */
static naula_status recorded_folder(const char *record, const char *lying_at, char **folder) {
    char *line = NULL;
    *folder = NULL;
    naula_status status = read_line(record, "gitdir", &line);
    if (line != NULL && line[0] != '\0') {
        *folder = resolved(lying_at, line);
        status = *folder == NULL ? NAULA_OUT_OF_MEMORY : status;
    }
    if (*folder != NULL) {
        cut_git(*folder);
    }
    naula_memory_release(line);
    return status;
}

static int is_one_folder(const char *left, const char *right) {
    char *real_left = NULL;
    char *real_right = NULL;
    unsigned long error = 0;
    int same = disk_real_folder(left, &real_left, &error) == NAULA_OK &&
               disk_real_folder(right, &real_right, &error) == NAULA_OK && layout_path_equal(real_left, real_right);
    naula_memory_release(real_left);
    naula_memory_release(real_right);
    return same;
}

/**
 * Whether the worktree at `folder` leads to the record at `record`: by the path it names, or with `through_links` by
 * another path to the same folder.
 */
static naula_status leads_to(const char *folder, const char *record, int through_links, int *leads) {
    char *named = NULL;
    naula_status status = cli_git_folder_named_by(folder, &named);
    *leads = named != NULL && (layout_path_equal(named, record) || (through_links && is_one_folder(named, record)));
    naula_memory_release(named);
    return status;
}

void cli_worktrees_release(cli_worktrees *worktrees) {
    for (size_t index = 0; index < worktrees->count; index++) {
        naula_memory_release(worktrees->paths[index]);
    }
    naula_memory_release(worktrees->paths);
    memset(worktrees, 0, sizeof *worktrees);
}

/** Takes `path` over, or releases it where memory ran out. */
static naula_status keep_path(cli_worktrees *worktrees, char *path) {
    char **grown = naula_memory_reallocate(worktrees->paths, (worktrees->count + 1) * sizeof *grown);
    if (grown == NULL) {
        naula_memory_release(path);
        return NAULA_OUT_OF_MEMORY;
    }
    worktrees->paths = grown;
    worktrees->paths[worktrees->count++] = path;
    return NAULA_OK;
}

typedef naula_status (*record_visitor)(void *context, const char *record);

/** Calls `visit` for each worktree record below the git folder `git_folder`. */
static naula_status visit_records(const char *git_folder, record_visitor visit, void *context) {
    char *records = cli_join(git_folder, "worktrees");
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    naula_status status = records == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    if (records != NULL && disk_names(records, &names, &count, &error) != NAULA_OK) {
        count = 0;
        names = NULL;
    }
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        char *record = cli_join(records, names[index]);
        status = record == NULL ? NAULA_OUT_OF_MEMORY : visit(context, record);
        naula_memory_release(record);
    }
    if (names != NULL) {
        disk_names_release(names, count);
    }
    naula_memory_release(records);
    return status;
}

static naula_status add_living(void *context, const char *record) {
    char *folder = NULL;
    int lives = 0;
    naula_status status = recorded_folder(record, record, &folder);
    if (status == NAULA_OK && folder != NULL) {
        status = leads_to(folder, record, 1, &lives);
    }
    if (status == NAULA_OK && folder != NULL && (lives || is_there(record, "locked"))) {
        return keep_path(context, folder);
    }
    naula_memory_release(folder);
    return status;
}

static naula_status living_in(const char *git_folder, cli_worktrees *worktrees) {
    memset(worktrees, 0, sizeof *worktrees);
    naula_status status = visit_records(git_folder, add_living, worktrees);
    if (status != NAULA_OK) {
        cli_worktrees_release(worktrees);
    }
    return status;
}

naula_status cli_worktrees_of(const char *clone, cli_worktrees *worktrees) {
    char *git_folder = cli_join(clone, ".git");
    memset(worktrees, 0, sizeof *worktrees);
    naula_status status = git_folder == NULL ? NAULA_OUT_OF_MEMORY : living_in(git_folder, worktrees);
    naula_memory_release(git_folder);
    return status;
}

/** Whether this git is at least 2.`minor`, or of a later major version. */
static int git_is_at_least(int minor) {
#if defined(NAULA_TEST_HOOKS)
    char *told = cli_environment("NAULA_TEST_GIT_MINOR");
    if (told != NULL) {
        int lacks = atoi(told) < minor;
        naula_memory_release(told);
        return !lacks;
    }
#endif
    int major_found = 0;
    int minor_found = 0;
    naula_refusal ignored = cli_fresh_refusal();
    return naula_git_version(&major_found, &minor_found, &ignored) == NAULA_OK &&
           (major_found > 2 || (major_found == 2 && minor_found >= minor));
}

/** Both folders as the disk knows them, so a clone reached through a link is still told to hold its worktree. */
static int really_holds(const char *outer, const char *inner) {
    char *real_outer = NULL;
    char *real_inner = NULL;
    unsigned long error = 0;
    int holds = disk_real_folder(outer, &real_outer, &error) == NAULA_OK &&
                disk_real_folder(inner, &real_inner, &error) == NAULA_OK && layout_path_encloses(real_outer, real_inner);
    naula_memory_release(real_outer);
    naula_memory_release(real_inner);
    return holds;
}

typedef struct move_judgement {
    const char *clone;
    char *why;
} move_judgement;

static naula_status say_blocked(move_judgement *judged, const char *folder, const char *reason) {
    judged->why = cli_format("its linked worktree %s %s", folder, reason);
    return judged->why == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status judge_record(void *context, const char *record) {
    move_judgement *judged = context;
    char *folder = NULL;
    int lives = 0;
    int is_named = 0;
    if (judged->why != NULL) {
        return NAULA_OK;
    }
    naula_status status = recorded_folder(record, record, &folder);
    if (status == NAULA_OK && folder != NULL) {
        status = leads_to(folder, record, 1, &lives);
    }
    if (status == NAULA_OK && lives) {
        status = leads_to(folder, record, 0, &is_named);
    }
    if (status != NAULA_OK || folder == NULL || (!lives && !is_there(record, "locked"))) {
        naula_memory_release(folder);
        return status;
    }
    int is_inside = layout_path_encloses(judged->clone, folder);
    if (!lives) {
        status = say_blocked(judged, folder, "is locked and away, so git could not mend it; bring it back, or run git "
                                             "worktree unlock and git worktree prune in the clone");
    } else if (is_there(record, "modules")) {
        status = say_blocked(judged, folder, "holds submodules, which git does not mend; remove it with git worktree "
                                             "remove, and add it again once the clone has moved");
    } else if (!is_named || is_inside != really_holds(judged->clone, folder)) {
        status = say_blocked(judged, folder, "is reached through a link, so where it would go cannot be told; remove it "
                                             "with git worktree remove, and add it again once the clone has moved");
    } else if (!git_is_at_least(is_inside ? REPAIR_BOTH_MINOR : REPAIR_MINOR)) {
        status = say_blocked(judged, folder, is_inside ? "lies inside it and needs git 2.31 or newer to be mended"
                                                       : "needs git 2.29 or newer to be mended");
    }
    naula_memory_release(folder);
    return status;
}

/** Looks for a living worktree of a submodule's own repository, which no repair of the clone reaches. */
static naula_status judge_modules(move_judgement *judged, const char *folder, unsigned depth) {
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    if (depth == MODULE_DEPTH || disk_names(folder, &names, &count, &error) != NAULA_OK) {
        return NAULA_OK;
    }
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && judged->why == NULL && index < count; index++) {
        char *path = cli_join(folder, names[index]);
        if (path == NULL) {
            status = NAULA_OUT_OF_MEMORY;
        } else if (!cli_is_folder(path)) {
            status = NAULA_OK;
        } else if (is_there(path, "HEAD")) {
            cli_worktrees living;
            status = living_in(path, &living);
            if (status == NAULA_OK && living.count > 0) {
                status = say_blocked(judged, living.paths[0], "belongs to one of its submodules, which git does not mend; "
                                                              "remove it with git worktree remove");
            }
            cli_worktrees_release(&living);
            char *nested = status == NAULA_OK ? cli_join(path, "modules") : NULL;
            if (nested != NULL) {
                status = judge_modules(judged, nested, depth + 1);
            }
            naula_memory_release(nested);
        } else {
            status = judge_modules(judged, path, depth + 1);
        }
        naula_memory_release(path);
    }
    disk_names_release(names, count);
    return status;
}

naula_status cli_worktrees_block_move(const char *clone, char **why) {
    move_judgement judged = {clone, NULL};
    char *git_folder = cli_join(clone, ".git");
    char *modules = git_folder == NULL ? NULL : cli_join(git_folder, "modules");
    naula_status status =
        modules == NULL ? NAULA_OUT_OF_MEMORY : visit_records(git_folder, judge_record, &judged);
    if (status == NAULA_OK && judged.why == NULL) {
        status = judge_modules(&judged, modules, 0);
    }
    naula_memory_release(modules);
    naula_memory_release(git_folder);
    *why = judged.why;
    return status;
}

/** A clone that moved, and where it was; every record is looked at from both places. */
typedef struct moved_clone {
    const char *from;
    const char *to;
    naula_refusal *refusal;
} moved_clone;

/** `path` where the move took it, when it lay inside the clone; else a copy of it. */
static char *carried(const moved_clone *moved, const char *path) {
    if (!layout_path_encloses(moved->from, path)) {
        return naula_memory_duplicate_text(path);
    }
    return cli_format("%s%s", moved->to, path + strlen(moved->from));
}

/** The worktree's folder now: as the record says where it lies, or as it said where it lay before the move. */
static naula_status folder_now(const moved_clone *moved, const char *record, const char *old_record, char **folder) {
    char *named = NULL;
    *folder = NULL;
    naula_status status = recorded_folder(record, record, &named);
    if (status == NAULA_OK && named != NULL && !is_there(named, ".git")) {
        naula_memory_release(named);
        status = recorded_folder(record, old_record, &named);
    }
    if (status == NAULA_OK && named != NULL) {
        *folder = carried(moved, named);
        status = *folder == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    naula_memory_release(named);
    return status;
}

/** Whether the two sides name each other; `is_ours` where the worktree leads to this clone, here or where it was. */
static naula_status judge_pair(const char *record, const char *old_record, const char *folder, int *agree,
                               int *is_ours) {
    int leads_here = 0;
    int leads_there = 0;
    char *named = NULL;
    naula_status status = leads_to(folder, record, 0, &leads_here);
    if (status == NAULA_OK) {
        status = leads_to(folder, old_record, 0, &leads_there);
    }
    if (status == NAULA_OK) {
        status = recorded_folder(record, record, &named);
    }
    *is_ours = leads_here || leads_there;
    *agree = leads_here && named != NULL && layout_path_equal(named, folder);
    naula_memory_release(named);
    return status;
}

#if defined(NAULA_TEST_HOOKS)
/** NAULA_TEST_DIE_AT_MENDING ends the process, as a kill would, before the worktree of that count, from 1, is mended. */
static void die_for_test(void) {
    static unsigned long mended;
    char *last = cli_environment("NAULA_TEST_DIE_AT_MENDING");
    if (last != NULL && ++mended == strtoul(last, NULL, 10)) {
        _Exit(70);
    }
    naula_memory_release(last);
}
#else
static void die_for_test(void) {
}
#endif

static naula_status settle_record(void *context, const char *record) {
    const moved_clone *moved = context;
    char *old_record = cli_format("%s%s", moved->from, record + strlen(moved->to));
    char *folder = NULL;
    int agree = 0;
    int is_ours = 0;
    naula_status status = old_record == NULL ? NAULA_OUT_OF_MEMORY : folder_now(moved, record, old_record, &folder);
    if (status == NAULA_OK && folder != NULL) {
        status = judge_pair(record, old_record, folder, &agree, &is_ours);
    }
    if (status == NAULA_OK && is_ours && !agree) {
        const char *arguments[] = {"worktree", "repair", folder, NULL};
        naula_run_result result;
        naula_refusal failed = cli_fresh_refusal();
        die_for_test();
        status = cli_git(moved->to, arguments, &result, &failed);
        if (status == NAULA_OK) {
            naula_run_result_release(&result);
        }
        status = status == NAULA_OUT_OF_MEMORY ? status : judge_pair(record, old_record, folder, &agree, &is_ours);
        if (status == NAULA_OK && !agree) {
            naula_refuse(moved->refusal, "worktree-not-mended",
                         "run git worktree repair with that folder in the clone, then naula sync again to resume",
                         "%s moved to %s, and its linked worktree %s does not lead to it yet: %s", moved->from, moved->to,
                         folder, failed.detail);
            status = NAULA_REFUSED;
        }
    }
    naula_memory_release(folder);
    naula_memory_release(old_record);
    return status;
}

naula_status cli_worktrees_settle(const char *from, const char *to, naula_refusal *refusal) {
    moved_clone moved = {from, to, refusal};
    char *git_folder = cli_join(to, ".git");
    naula_status status = git_folder == NULL ? NAULA_OUT_OF_MEMORY : visit_records(git_folder, settle_record, &moved);
    naula_memory_release(git_folder);
    return status;
}
