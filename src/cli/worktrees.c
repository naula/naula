#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli.h"
#include "disk.h"
#include "layout_internal.h"
#include "naula/git.h"
#include "naula/memory.h"
#include "worktrees.h"

#define GITDIR "gitdir: "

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

/** What `name` in `folder` is, DISK_MISSING where the system does not say. */
static naula_status kind_in(const char *folder, const char *name, disk_kind *kind) {
    char *path = cli_join(folder, name);
    unsigned long error = 0;
    *kind = DISK_MISSING;
    naula_status status = path == NULL ? NAULA_OUT_OF_MEMORY : disk_kind_of(path, kind, &error);
    naula_memory_release(path);
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

static naula_status look_for(const char *folder, const char *name, int *is_there) {
    disk_kind kind = DISK_MISSING;
    naula_status status = kind_in(folder, name, &kind);
    *is_there = kind != DISK_MISSING;
    return status;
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

/** How a worktree leads to a record: not at all, by the very path, or by another path to the same folder. */
typedef enum lead { LEADS_NOT, LEADS, LEADS_THROUGH_A_LINK } lead;

static naula_status lead_of(const char *folder, const char *record, lead *how) {
    char *named = NULL;
    naula_status status = cli_git_folder_named_by(folder, &named);
    *how = named == NULL                       ? LEADS_NOT
           : layout_path_equal(named, record) ? LEADS
           : is_one_folder(named, record)     ? LEADS_THROUGH_A_LINK
                                              : LEADS_NOT;
    naula_memory_release(named);
    return status;
}

void cli_paths_release(cli_paths *paths) {
    for (size_t index = 0; index < paths->count; index++) {
        naula_memory_release(paths->items[index]);
    }
    naula_memory_release(paths->items);
    memset(paths, 0, sizeof *paths);
}

/** Takes `path` over, or releases it where memory ran out; NULL is memory that ran out. */
static naula_status take_path(cli_paths *paths, char *path) {
    char **grown = path == NULL ? NULL : naula_memory_reallocate(paths->items, (paths->count + 1) * sizeof *grown);
    if (grown == NULL) {
        naula_memory_release(path);
        return NAULA_OUT_OF_MEMORY;
    }
    paths->items = grown;
    paths->items[paths->count++] = path;
    return NAULA_OK;
}

naula_status cli_paths_add(cli_paths *paths, const char *path) {
    return take_path(paths, naula_memory_duplicate_text(path));
}

/** The records git keeps of the worktrees of the repository whose git folder is `git_folder`. */
static naula_status records_of(const char *git_folder, cli_paths *records) {
    memset(records, 0, sizeof *records);
    char *folder = cli_join(git_folder, "worktrees");
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    naula_status status = folder == NULL ? NAULA_OUT_OF_MEMORY : disk_names(folder, &names, &count, &error);
    if (status != NAULA_OK) {
        names = NULL;
        count = 0;
        status = status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
    }
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        status = take_path(records, cli_join(folder, names[index]));
    }
    if (names != NULL) {
        disk_names_release(names, count);
    }
    naula_memory_release(folder);
    return status;
}

/** Whether the file holds more than one line, as a path with a line break in it makes, which naula reads no further. */
static naula_status holds_a_line_break(const char *folder, const char *name, int *holds) {
    char *path = cli_join(folder, name);
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_refusal ignored = cli_fresh_refusal();
    *holds = 0;
    naula_status status = path == NULL ? NAULA_OUT_OF_MEMORY : cli_read_file(path, &bytes, &length, &ignored);
    naula_memory_release(path);
    if (status != NAULA_OK) {
        return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
    }
    while (length > 0 && strchr(" \t\r\n", bytes[length - 1]) != NULL) {
        length--;
    }
    *holds = memchr(bytes, '\n', length) != NULL || memchr(bytes, '\r', length) != NULL;
    naula_memory_release(bytes);
    return NAULA_OK;
}

/** Every git folder in a tree, its submodules' included, and every folder there whose `.git` is a file. */
typedef struct git_tree {
    cli_paths git_folders;
    cli_paths leading;
    char *unread;
} git_tree;

static void release_tree(git_tree *tree) {
    cli_paths_release(&tree->git_folders);
    cli_paths_release(&tree->leading);
    naula_memory_release(tree->unread);
}

static int holds_name(char *const *names, size_t count, const char *name) {
    for (size_t index = 0; index < count; index++) {
        if (strcmp(names[index], name) == 0) {
            return 1;
        }
    }
    return 0;
}

static void release_names(char **names, size_t count) {
    for (size_t index = 0; index < count; index++) {
        naula_memory_release(names[index]);
    }
    naula_memory_release(names);
}

/** Adds every git folder below a `modules` folder to `found`; a submodule's name may hold folders of its own. */
static naula_status add_modules(const char *modules, cli_paths *found) {
    cli_paths waiting = {NULL, 0};
    naula_status status = cli_paths_add(&waiting, modules);
    for (size_t next = 0; status == NAULA_OK && next < waiting.count; next++) {
        char **names = NULL;
        size_t count = 0;
        char *reason = NULL;
        status = cli_subfolders(waiting.items[next], &names, &count, &reason);
        naula_memory_release(reason);
        for (size_t index = 0; status == NAULA_OK && index < count; index++) {
            char *path = cli_join(waiting.items[next], names[index]);
            int is_git_folder = 0;
            status = path == NULL ? NAULA_OUT_OF_MEMORY : look_for(path, "HEAD", &is_git_folder);
            naula_status taken = take_path(is_git_folder ? found : &waiting, path);
            status = status == NAULA_OK ? taken : status;
        }
        release_names(names, count);
    }
    cli_paths_release(&waiting);
    return status;
}

/** Adds the git folder at `path` and those of the submodules in it and in its linked worktrees. */
static naula_status add_git_folder(git_tree *tree, char *path) {
    size_t next = tree->git_folders.count;
    naula_status status = take_path(&tree->git_folders, path);
    for (; status == NAULA_OK && next < tree->git_folders.count; next++) {
        cli_paths holders = {NULL, 0};
        status = records_of(tree->git_folders.items[next], &holders);
        if (status == NAULA_OK) {
            status = cli_paths_add(&holders, tree->git_folders.items[next]);
        }
        for (size_t index = 0; status == NAULA_OK && index < holders.count; index++) {
            char *modules = cli_join(holders.items[index], "modules");
            disk_kind kind = DISK_MISSING;
            status = modules == NULL ? NAULA_OUT_OF_MEMORY : kind_in(holders.items[index], "modules", &kind);
            if (status == NAULA_OK && kind == DISK_FOLDER) {
                status = add_modules(modules, &tree->git_folders);
            }
            naula_memory_release(modules);
        }
        cli_paths_release(&holders);
    }
    return status;
}

static naula_status look_into(git_tree *tree, const char *folder, cli_paths *waiting) {
    cli_git_kind kind = CLI_GIT_NONE;
    char **names = NULL;
    size_t count = 0;
    char *reason = NULL;
    naula_status status = cli_git_kind_of(folder, &kind);
    if (status == NAULA_OK) {
        status = cli_subfolders(folder, &names, &count, &reason);
    }
    if (reason != NULL && tree->unread == NULL) {
        tree->unread = cli_format("%s: %s", folder, reason);
        status = tree->unread == NULL ? NAULA_OUT_OF_MEMORY : status;
    }
    int is_bare = 0;
    if (status == NAULA_OK && kind == CLI_GIT_NONE && holds_name(names, count, "objects") &&
        holds_name(names, count, "refs")) {
        status = look_for(folder, "HEAD", &is_bare);
    }
    if (status == NAULA_OK && kind == CLI_GIT_LEADS_ELSEWHERE) {
        status = cli_paths_add(&tree->leading, folder);
    } else if (status == NAULA_OK && (kind == CLI_GIT_CLONE || is_bare)) {
        status = add_git_folder(tree, is_bare ? naula_memory_duplicate_text(folder) : cli_join(folder, ".git"));
    }
    for (size_t index = 0; status == NAULA_OK && !is_bare && index < count; index++) {
        if (strcmp(names[index], ".git") != 0) {
            status = take_path(waiting, cli_join(folder, names[index]));
        }
    }
    release_names(names, count);
    naula_memory_release(reason);
    return status;
}

/** Looks through the whole tree at `folder`, following no link. */
static naula_status read_tree(const char *folder, git_tree *tree) {
    memset(tree, 0, sizeof *tree);
    cli_paths waiting = {NULL, 0};
    naula_status status = cli_paths_add(&waiting, folder);
    while (status == NAULA_OK && waiting.count > 0) {
        char *next = waiting.items[--waiting.count];
        status = look_into(tree, next, &waiting);
        naula_memory_release(next);
    }
    cli_paths_release(&waiting);
    return status;
}

static naula_status ask(const char *folder, const char *const *arguments, char **why) {
    naula_run_result result;
    naula_refusal failed = cli_fresh_refusal();
    naula_status status = cli_git(folder, arguments, &result, &failed);
    *why = NULL;
    if (status == NAULA_OK) {
        naula_run_result_release(&result);
        return NAULA_OK;
    }
    *why = status == NAULA_OUT_OF_MEMORY ? NULL : naula_memory_duplicate_text(failed.detail);
    return *why == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/** Asks git whether the worktree at `folder` works, changing nothing in it; NULL in `why` where it does. */
static naula_status ask_git(const char *folder, char **why) {
    const char *arguments[] = {"--no-optional-locks", "status", "--porcelain", "--untracked-files=no",
                               "--ignore-submodules=all", NULL};
    return ask(folder, arguments, why);
}

/** Whether git calls the clone bare, as one is marked whose linked worktrees alone are worked in. */
static naula_status is_marked_bare(const char *clone, int *is_bare) {
    const char *arguments[] = {"rev-parse", "--is-bare-repository", NULL};
    naula_run_result result;
    naula_refusal ignored = cli_fresh_refusal();
    *is_bare = 0;
    naula_status status = cli_git(clone, arguments, &result, &ignored);
    if (status == NAULA_OK) {
        *is_bare = strncmp(result.output, "true", 4) == 0;
        naula_run_result_release(&result);
    }
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

/** ask_git of a clone, with a command that reads every record it keeps, as a fetch does. A bare one has no status. */
static naula_status ask_git_in_clone(const char *clone, char **why) {
    const char *list[] = {"--no-optional-locks", "worktree", "list", "--porcelain", NULL};
    naula_status status = ask_git(clone, why);
    int is_bare = 0;
    if (status == NAULA_OK && *why != NULL) {
        status = is_marked_bare(clone, &is_bare);
    }
    if (is_bare) {
        naula_memory_release(*why);
        *why = NULL;
    }
    return status == NAULA_OK && *why == NULL ? ask(clone, list, why) : status;
}

/** `lost` are the records of worktrees nobody found. */
typedef struct judging {
    const char *clone;
    const char *target;
    const git_tree *tree;
    const cli_paths *known;
    cli_move_judgement *made;
    int repair_takes_over;
    cli_paths lost;
} judging;

static naula_status block(judging *judged, const char *folder, const char *reason) {
    judged->made->why = cli_format("the linked worktree %s %s", folder, reason);
    return judged->made->why == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static disk_writability writability(const char *folder, const char *name) {
    char *path = cli_join(folder, name);
    disk_writability found = path == NULL ? DISK_READ_ONLY : disk_file_writability(path);
    naula_memory_release(path);
    return found;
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

/** Whether the pair can be mended once the clone has moved, and works now, so a failure afterwards is the move's. */
static naula_status judge_pair(judging *judged, const char *record, const char *folder) {
    int folder_moves = layout_path_encloses(judged->clone, folder);
    int record_moves = layout_path_encloses(judged->clone, record);
    disk_writability written[] = {writability(folder, ".git"), writability(record, "gitdir")};
    char *why = NULL;
    int holds_submodules = 0;
    naula_status status = look_for(record, "modules", &holds_submodules);
    if (status != NAULA_OK) {
        return status;
    }
    if (holds_submodules && !(folder_moves && record_moves)) {
        return block(judged, folder, "holds submodules, whose own folders naula does not mend, so the clone stays while "
                                     "that worktree has them");
    }
    if (folder_moves != really_holds(judged->clone, folder)) {
        return block(judged, folder, "is reached through a link, so where it would go cannot be told, and the clone stays "
                                     "while it is");
    }
    if (written[0] == DISK_HELD_OPEN || written[1] == DISK_HELD_OPEN) {
        return block(judged, folder, "cannot be mended after the move while a program holds its .git, or the clone's "
                                     "record of it, open; close that program, then run again");
    }
    if (written[0] != DISK_WRITABLE || written[1] != DISK_WRITABLE) {
        return block(judged, folder, "cannot be mended after the move, since its .git, or the clone's record of it, is "
                                     "read-only; make both writable");
    }
    status = ask_git(folder, &why);
    if (status == NAULA_OK && why != NULL) {
        judged->made->why = cli_format("git already fails in the linked worktree %s, so the clone stays until that is "
                                       "mended: %s",
                                       folder, why);
        status = judged->made->why == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    naula_memory_release(why);
    return status;
}

/** Puts `folder` in the place of the same folder found by another path, where no link lies on the way to it. */
static naula_status prefer_real_path(char **found, const char *folder) {
    char *real = NULL;
    unsigned long error = 0;
    int is_real = disk_real_folder(folder, &real, &error) == NAULA_OK && layout_path_equal(real, folder);
    naula_memory_release(real);
    if (!is_real) {
        return NAULA_OK;
    }
    char *copy = naula_memory_duplicate_text(folder);
    if (copy == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_memory_release(*found);
    *found = copy;
    return NAULA_OK;
}

/**
 * Adds `folder` to `found` where its `.git` leads to the record and it is not there yet. Two paths to one folder, as a
 * link left where it lay makes, are that one worktree and never two.
 */
static naula_status add_leading(const char *record, const char *folder, cli_paths *found, int *through_a_link) {
    lead how = LEADS_NOT;
    for (size_t index = 0; index < found->count; index++) {
        if (layout_path_equal(found->items[index], folder)) {
            return NAULA_OK;
        }
        if (is_one_folder(found->items[index], folder)) {
            return prefer_real_path(&found->items[index], folder);
        }
    }
    naula_status status = lead_of(folder, record, &how);
    *through_a_link |= how == LEADS_THROUGH_A_LINK;
    return status == NAULA_OK && how != LEADS_NOT ? cli_paths_add(found, folder) : status;
}

#if defined(_WIN32)
#define HIDDEN_HINT " (git hides that file: take the attribute off with attrib -H first, and put it back with attrib +H)"
#else
#define HIDDEN_HINT ""
#endif

/** The folder whose `.git` leads to the record, `named` by it or found elsewhere; more than one blocks the move. */
static naula_status find_worktree(judging *judged, const char *record, const char *named, char **folder) {
    const cli_paths *searched[] = {&judged->tree->leading, judged->known};
    cli_paths found = {NULL, 0};
    int through_a_link = 0;
    *folder = NULL;
    naula_status status = named == NULL ? NAULA_OK : add_leading(record, named, &found, &through_a_link);
    for (size_t list = 0; list < 2; list++) {
        for (size_t index = 0; status == NAULA_OK && index < searched[list]->count; index++) {
            status = add_leading(record, searched[list]->items[index], &found, &through_a_link);
        }
    }
    if (status == NAULA_OK && found.count > 1) {
        judged->made->why = cli_format("%s and %s both lead to the clone as the one linked worktree %s, as a copied folder "
                                       "does, and git can keep only one; rename the .git file in the one that is the copy, "
                                       "which leaves its files as they are",
                                       found.items[0], found.items[1], record);
        status = judged->made->why == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    } else if (status == NAULA_OK && through_a_link) {
        judged->made->why = cli_format("the linked worktree %s leads to its clone through a link, which naula does not "
                                       "follow; write the real path there: its .git must hold the line gitdir: %s%s",
                                       found.items[0], record, HIDDEN_HINT);
        status = judged->made->why == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    } else if (status == NAULA_OK && found.count == 1) {
        *folder = naula_memory_duplicate_text(found.items[0]);
        status = *folder == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    cli_paths_release(&found);
    return status;
}

static naula_status block_line_break(judging *judged, const char *where) {
    judged->made->why = cli_format("%s holds a path with a line break, which naula does not follow, so the clone stays "
                                   "while a folder is named so",
                                   where);
    return judged->made->why == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/** A pair whose record is out of date is corrected before the move, so the mending after it finds the worktree. */
static naula_status take_pair(judging *judged, const char *record, const char *named, const char *folder) {
    if (strpbrk(folder, "\r\n") != NULL) {
        return block_line_break(judged, folder);
    }
    naula_status status = judge_pair(judged, record, folder);
    if (status == NAULA_OK && judged->made->why == NULL && (named == NULL || !layout_path_equal(named, folder))) {
        status = cli_paths_add(&judged->made->stale_records, record);
        status = status == NAULA_OK ? cli_paths_add(&judged->made->true_folders, folder) : status;
    }
    return status;
}

/** `path`, which lies below `inner`, as a path below `outer`; a copy where it lies elsewhere. */
static char *carried(const char *inner, const char *outer, const char *path) {
    return layout_path_encloses(inner, path) ? cli_format("%s%s", outer, path + strlen(inner))
                                             : naula_memory_duplicate_text(path);
}

/**
 * Names a worktree whose folder is gone, with what mends it once the clone has moved if it was only moved by hand. `git
 * worktree repair` goes over every record of the clone, so it is named only where none of them leads to another clone's
 * worktree; nothing that drops the record is ever named, since the record holds the worktree's index and commits.
 */
static naula_status add_away(judging *judged, const char *record, const char *named) {
    char *new_record = carried(judged->clone, judged->target, record);
    const char *git_folder = new_record == NULL ? NULL : strstr(new_record, "/.git/worktrees/");
    int is_clones = git_folder != NULL && strchr(git_folder + strlen("/.git/worktrees/"), '/') == NULL;
    char *advice = new_record == NULL ? NULL
                   : is_clones && !judged->repair_takes_over
                       ? cli_format("no linked worktree is there, though its clone has a record of one; if you moved it by "
                                    "hand, run this once the clone is moved and before any other worktree is made: git -C "
                                    "\"%.*s\" worktree repair \"<its folder>\"",
                                    (int)(git_folder - new_record), new_record)
                       : cli_format("no linked worktree is there, though its clone has a record of one; if you moved it by "
                                    "hand, write two files once the clone is moved: <its folder>/.git must hold the "
                                    "line gitdir: %s%s, and %s/gitdir the line <its folder>/.git",
                                    new_record, HIDDEN_HINT, new_record);
    int holds_submodules = 0;
    naula_status status = look_for(record, "modules", &holds_submodules);
    if (advice != NULL && holds_submodules) {
        char *longer = cli_format("%s; each submodule in it keeps its own folder below %s/modules, whose config must then "
                                  "name the submodule's folder as core.worktree, and whose path the submodule's .git must "
                                  "hold after gitdir:",
                                  advice, new_record);
        naula_memory_release(advice);
        advice = longer;
    }
    naula_memory_release(new_record);
    if (status == NAULA_OK) {
        status = advice == NULL ? NAULA_OUT_OF_MEMORY : cli_paths_add(&judged->made->away, named);
    }
    if (status != NAULA_OK) {
        naula_memory_release(advice);
        return status;
    }
    return take_path(&judged->made->away_advice, advice);
}

/** How long the part of a record's path is that names the git folder it is in. */
static size_t git_length_of(const char *record) {
    return (size_t)(strrchr(record, '/') - record) - strlen("/worktrees");
}

/**
 * Whether the record, were it at `lying_at`, would name the git folder it is in, for which git itself writes `../..`. A
 * record that names another stops every command that reads all of them, `git fetch` included, and not only those in its
 * worktree.
 */
static naula_status names_its_clone(const char *record, const char *lying_at, int *does) {
    char *line = NULL;
    *does = 1;
    naula_status status = read_line(record, "commondir", &line);
    char *named = line == NULL ? NULL : resolved(lying_at, line);
    char *own = line == NULL ? NULL : cli_format("%.*s", (int)git_length_of(lying_at), lying_at);
    if (line != NULL) {
        status = named == NULL || own == NULL ? NAULA_OUT_OF_MEMORY : status;
        *does = status == NAULA_OK && layout_path_equal(named, own);
    }
    naula_memory_release(own);
    naula_memory_release(named);
    naula_memory_release(line);
    return status;
}

/** Keeps the clone for the record of a worktree nobody found, which would stop git in the clone once that moved. */
static naula_status judge_lost_record(judging *judged, const char *record, const char *named) {
    char *moved = carried(judged->clone, judged->target, record);
    int survives = 1;
    naula_status status = moved == NULL ? NAULA_OUT_OF_MEMORY : names_its_clone(record, moved, &survives);
    naula_memory_release(moved);
    if (status != NAULA_OK || survives) {
        return status;
    }
    judged->made->why = cli_format("the linked worktree %s is away, and the clone's record of it names the clone by a path "
                                   "the move would break, which would stop git fetch in it; %s/commondir must hold ../.. "
                                   "alone",
                                   named, record);
    return judged->made->why == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/** A worktree that is locked while its folder is away keeps the clone. */
static naula_status judge_away(judging *judged, const char *record, const char *named) {
    int is_locked = 0;
    naula_status status = look_for(record, "locked", &is_locked);
    if (status != NAULA_OK) {
        return status;
    }
    if (is_locked) {
        judged->made->why = cli_format("the linked worktree %s is locked and away, so it could not be mended; bring it "
                                       "back, then run again, or, where that folder is gone for good, let the clone move "
                                       "without it, its record kept: git --git-dir=\"%.*s\" worktree unlock \"%s\"",
                                       named, (int)git_length_of(record), record, named);
        return judged->made->why == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    return add_away(judged, record, named);
}

static naula_status judge_record(judging *judged, const char *record) {
    char *named = NULL;
    char *folder = NULL;
    int is_broken = 0;
    naula_status status = holds_a_line_break(record, "gitdir", &is_broken);
    if (status != NAULA_OK || is_broken) {
        return status == NAULA_OK ? block_line_break(judged, record) : status;
    }
    status = recorded_folder(record, record, &named);
    if (status == NAULA_OK) {
        status = find_worktree(judged, record, named, &folder);
    }
    if (status == NAULA_OK && folder != NULL) {
        status = take_pair(judged, record, named, folder);
    } else if (status == NAULA_OK && judged->made->why == NULL) {
        status = cli_paths_add(&judged->lost, record);
        if (status == NAULA_OK && named != NULL) {
            status = judge_lost_record(judged, record, named);
        }
        int is_taken = 1;
        if (named != NULL && status == NAULA_OK && judged->made->why == NULL) {
            status = look_for(named, ".git", &is_taken);
        }
        if (status == NAULA_OK && !is_taken) {
            status = judge_away(judged, record, named);
        }
    }
    naula_memory_release(folder);
    naula_memory_release(named);
    return status;
}

static int names_a_relative_path(const char *folder) {
    char *line = NULL;
    int is_relative = read_line(folder, ".git", &line) == NAULA_OK && line != NULL &&
                      strncmp(line, GITDIR, sizeof GITDIR - 1) == 0 &&
                      layout_filesystem_root_length(line + sizeof GITDIR - 1) == 0;
    naula_memory_release(line);
    return is_relative;
}

/** A folder whose `.git` leads, across the edge of what moves, to a git folder that is no record of a worktree. */
static naula_status judge_other(judging *judged, const char *folder, const char *git_folder) {
    int folder_moves = layout_path_encloses(judged->clone, folder);
    int target_moves = layout_path_encloses(judged->clone, git_folder);
    int is_relative = names_a_relative_path(folder);
    int survives = folder_moves && target_moves ? is_relative : folder_moves ? !is_relative : !target_moves;
    if (survives) {
        return NAULA_OK;
    }
    judged->made->why = cli_format("the .git of %s leads to %s, by a path the move would break; move them by hand", folder,
                                   git_folder);
    return judged->made->why == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/** Whether a record of the repository names a folder whose `.git` leads elsewhere, which a repair would take over. */
static naula_status find_takeover(const cli_paths *records, int *takes_over) {
    naula_status status = NAULA_OK;
    *takes_over = 0;
    for (size_t index = 0; status == NAULA_OK && index < records->count; index++) {
        char *named = NULL;
        lead how = LEADS_NOT;
        status = recorded_folder(records->items[index], records->items[index], &named);
        if (status == NAULA_OK && named != NULL) {
            int is_taken = 0;
            status = lead_of(named, records->items[index], &how);
            if (status == NAULA_OK && how == LEADS_NOT) {
                status = look_for(named, ".git", &is_taken);
            }
            *takes_over |= is_taken;
        }
        naula_memory_release(named);
    }
    return status;
}

/** Judges a folder whose `.git` is a file, where the records of the clone and what it holds do not answer for it. */
static naula_status judge_leading(judging *judged, const char *folder) {
    char *record = NULL;
    char *named = NULL;
    lead how = LEADS_NOT;
    naula_status status = cli_git_folder_named_by(folder, &record);
    int folder_moves = layout_path_encloses(judged->clone, folder);
    int record_moves = record != NULL && layout_path_encloses(judged->clone, record);
    if (status != NAULA_OK || record == NULL || !cli_is_folder(record) || (!folder_moves && !record_moves)) {
        naula_memory_release(record);
        return status;
    }
    int is_a_worktrees = 0;
    status = look_for(record, "gitdir", &is_a_worktrees);
    if (status == NAULA_OK && !is_a_worktrees) {
        status = judge_other(judged, folder, record);
    } else if (status == NAULA_OK && !record_moves) {
        status = recorded_folder(record, record, &named);
        if (status == NAULA_OK && named != NULL && !layout_path_equal(named, folder)) {
            status = lead_of(named, record, &how);
        }
        status = status != NAULA_OK ? status
                 : how != LEADS_NOT && !is_one_folder(named, folder)
                     ? block(judged, folder, "is a copy of another one, which its clone keeps a record of, and git can "
                                             "keep only one; rename the .git file in the one that is the copy, which "
                                             "leaves its files as they are")
                     : take_pair(judged, record, named, folder);
    }
    naula_memory_release(named);
    naula_memory_release(record);
    return status;
}

static naula_status judge_tree(judging *judged) {
    const cli_paths *leading[] = {&judged->tree->leading, judged->known};
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && judged->made->why == NULL && index < judged->tree->git_folders.count;
         index++) {
        cli_paths records = {NULL, 0};
        status = records_of(judged->tree->git_folders.items[index], &records);
        if (status == NAULA_OK) {
            status = find_takeover(&records, &judged->repair_takes_over);
        }
        for (size_t each = 0; status == NAULA_OK && judged->made->why == NULL && each < records.count; each++) {
            status = judge_record(judged, records.items[each]);
        }
        cli_paths_release(&records);
    }
    for (size_t list = 0; list < 2; list++) {
        for (size_t index = 0; status == NAULA_OK && judged->made->why == NULL && index < leading[list]->count; index++) {
            status = judge_leading(judged, leading[list]->items[index]);
        }
    }
    return status;
}

static naula_status block_unread(judging *judged, const naula_refusal *why) {
    judged->made->why = cli_format("naula cannot tell whether a setting names a path the move would break, so the clone "
                                   "stays until that can be read: %s",
                                   why->detail);
    return judged->made->why == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/** Whether `bytes`, lowered in place since git reads a setting's name in any case, holds either word. */
static int holds_either(uint8_t *bytes, const char *first, const char *second) {
    for (uint8_t *each = bytes; *each != '\0'; each++) {
        *each = *each >= 'A' && *each <= 'Z' ? (uint8_t)(*each + 32) : *each;
    }
    return strstr((const char *)bytes, first) != NULL || strstr((const char *)bytes, second) != NULL;
}

/** Whether the configuration might set `core.worktree`, itself or through a file it includes; none there sets nothing. */
static naula_status might_set_a_worktree(judging *judged, const char *config, int *might) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_refusal why = cli_fresh_refusal();
    *might = 0;
    naula_status status = cli_read_file(config, &bytes, &length, &why);
    if (status == NAULA_OK) {
        *might = holds_either(bytes, "worktree", "include");
        naula_memory_release(bytes);
    }
    return status == NAULA_OK || status == NAULA_OUT_OF_MEMORY ? status
           : status == NAULA_NOT_FOUND                         ? NAULA_OK
                                                               : block_unread(judged, &why);
}

/** `target` as a path from `folder`, both absolute; a copy of `target` where they share no drive. */
static char *path_from(const char *folder, const char *target) {
    size_t root = layout_filesystem_root_length(folder);
    size_t shared = 0;
    size_t at = root;
    if (layout_filesystem_root_length(target) != root || (root > 1 && (folder[0] | 32) != (target[0] | 32))) {
        return naula_memory_duplicate_text(target);
    }
    for (size_t index = root;; index++) {
        int folder_ends = folder[index] == '\0' || folder[index] == '/';
        int target_ends = target[index] == '\0' || target[index] == '/';
        if (folder_ends && target_ends) {
            at = index;
            shared = index;
        }
        if (folder[index] == '\0' || target[index] == '\0' || folder[index] != target[index]) {
            break;
        }
    }
    const char *rest = shared == 0 ? target + root : target + at + (target[at] == '/');
    char *path = naula_memory_duplicate_text(rest);
    const char *above = shared == 0 ? folder + root : folder + at;
    size_t levels = shared == 0 && *above != '\0';
    for (const char *each = above; *each != '\0'; each++) {
        levels += *each == '/';
    }
    for (; path != NULL && levels > 0; levels--) {
        char *longer = cli_format(path[0] == '\0' ? "..%s" : "../%s", path);
        naula_memory_release(path);
        path = longer;
    }
    return path;
}

/** What to write in place of a `core.worktree` that leads to `now`; NULL is memory that ran out. */
static char *way_to_lead(const judging *judged, const char *git_folder, const char *config, const char *now) {
    char *own = cli_join(judged->clone, ".git");
    int is_own_folder = own != NULL && layout_path_equal(own, git_folder) && layout_path_equal(now, judged->clone);
    char *path = layout_path_encloses(judged->clone, now) ? path_from(git_folder, now) : naula_memory_duplicate_text(now);
    char *way = own == NULL || path == NULL ? NULL
                : is_own_folder
                    ? cli_format("that is only the clone's own folder, and git works the same without it: git config --file "
                                 "\"%s\" --unset core.worktree",
                                 config)
                    : cli_format("write the same folder as a path the move keeps: git config --file \"%s\" core.worktree "
                                 "\"%s\"",
                                 config, path);
    naula_memory_release(path);
    naula_memory_release(own);
    return way;
}

/** Blocks the move where `value`, a `core.worktree` the file at `config` sets for `git_folder`, would lead elsewhere. */
static naula_status judge_own_folder(judging *judged, const char *git_folder, const char *config, const char *value) {
    char *moved = carried(judged->clone, judged->target, git_folder);
    char *now = resolved(git_folder, value);
    char *then = moved == NULL ? NULL : resolved(moved, value);
    char *wanted = now == NULL ? NULL : carried(judged->clone, judged->target, now);
    naula_status status = then == NULL || wanted == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    if (status == NAULA_OK && !layout_path_equal(then, wanted)) {
        char *way = way_to_lead(judged, git_folder, config, now);
        judged->made->why = way == NULL ? NULL
                                        : cli_format("core.worktree in %s is %s, a path the move would break; %s", config,
                                                     value, way);
        naula_memory_release(way);
        status = judged->made->why == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    naula_memory_release(wanted);
    naula_memory_release(then);
    naula_memory_release(now);
    naula_memory_release(moved);
    return status;
}

#define GIT_CONFIG_NOT_SET 1

/** @implNote Most configurations say nothing of it, and git is started only for one that might. */
static naula_status judge_configuration(judging *judged, const char *git_folder, const char *name) {
    char *config = cli_join(git_folder, name);
    if (config == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    const char *arguments[] = {"config", "--file", config, "--includes", "--get", "core.worktree", NULL};
    naula_run_result result;
    naula_refusal why = cli_fresh_refusal();
    int might = 0;
    naula_status status = might_set_a_worktree(judged, config, &might);
    if (status == NAULA_OK && might) {
        status = naula_git_run(NULL, arguments, NULL, 0, &result, &why);
        if (status != NAULA_OK) {
            status = status == NAULA_OUT_OF_MEMORY ? status : block_unread(judged, &why);
        } else {
            if (result.exit_code == 0) {
                result.output[strcspn(result.output, "\r\n")] = '\0';
                status = judge_own_folder(judged, git_folder, config, result.output);
            } else if (result.exit_code != GIT_CONFIG_NOT_SET) {
                cli_git_refusal(arguments, &result, &why);
                status = block_unread(judged, &why);
            }
            naula_run_result_release(&result);
        }
    }
    naula_memory_release(config);
    return status;
}

/** Whether the git folder is that of a submodule in a worktree nobody found, which git in the clone never looks at. */
static int is_of_a_lost_worktree(const judging *judged, const char *git_folder) {
    for (size_t index = 0; index < judged->lost.count; index++) {
        if (layout_path_encloses(judged->lost.items[index], git_folder)) {
            return 1;
        }
    }
    return 0;
}

/** Whether the clone works now, so a failure after the move is the move's, and no setting of it names its old place. */
static naula_status judge_itself(judging *judged) {
    static const char *const names[] = {"config", "config.worktree"};
    naula_status status = NAULA_OK;
    for (size_t index = 0; index < judged->tree->git_folders.count; index++) {
        const char *git_folder = judged->tree->git_folders.items[index];
        int is_judged = !is_of_a_lost_worktree(judged, git_folder);
        for (size_t name = 0; is_judged && status == NAULA_OK && judged->made->why == NULL && name < 2; name++) {
            status = judge_configuration(judged, git_folder, names[name]);
        }
    }
    char *why = NULL;
    if (status == NAULA_OK && judged->made->why == NULL) {
        status = ask_git_in_clone(judged->clone, &why);
    }
    if (why != NULL) {
        judged->made->why = cli_format("git already fails in it, so it stays until that is mended: %s", why);
        status = judged->made->why == NULL ? NAULA_OUT_OF_MEMORY : status;
        naula_memory_release(why);
    }
    return status;
}

/** Looks for a line break in the clone's own paths and in every `.git` file there, none of which naula could follow. */
static naula_status judge_line_breaks(judging *judged) {
    const cli_paths *lists[] = {&judged->tree->git_folders, &judged->tree->leading};
    naula_status status = NAULA_OK;
    for (size_t list = 0; list < 2; list++) {
        for (size_t index = 0; status == NAULA_OK && judged->made->why == NULL && index < lists[list]->count; index++) {
            const char *path = lists[list]->items[index];
            int is_broken = strpbrk(path, "\r\n") != NULL;
            if (!is_broken && list == 1) {
                status = holds_a_line_break(path, ".git", &is_broken);
            }
            if (status == NAULA_OK && is_broken) {
                status = block_line_break(judged, path);
            }
        }
    }
    return status;
}

naula_status cli_worktrees_judge_move(const char *clone, const char *target, const cli_paths *known,
                                      cli_move_judgement *judgement) {
    memset(judgement, 0, sizeof *judgement);
    git_tree tree;
    naula_status status = read_tree(clone, &tree);
    if (status == NAULA_OK && tree.unread != NULL) {
        judgement->why = cli_format("a folder in it cannot be read, so no linked worktree of it is known: %s", tree.unread);
        status = judgement->why == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    } else if (status == NAULA_OK) {
        judging judged = {clone, target, &tree, known, judgement, 0, {NULL, 0}};
        status = judge_line_breaks(&judged);
        status = status == NAULA_OK && judgement->why == NULL ? judge_tree(&judged) : status;
        status = status == NAULA_OK && judgement->why == NULL ? judge_itself(&judged) : status;
        cli_paths_release(&judged.lost);
    }
    release_tree(&tree);
    if (status != NAULA_OK) {
        cli_move_judgement_release(judgement);
    }
    return status;
}

void cli_move_judgement_release(cli_move_judgement *judgement) {
    naula_memory_release(judgement->why);
    cli_paths_release(&judgement->stale_records);
    cli_paths_release(&judgement->true_folders);
    cli_paths_release(&judgement->away);
    cli_paths_release(&judgement->away_advice);
    memset(judgement, 0, sizeof *judgement);
}

#if defined(NAULA_TEST_HOOKS)
/** NAULA_TEST_DIE_AT_MENDING ends the process, as a kill would, before the file of that count, from 1, is written. */
static void die_for_test(void) {
    static unsigned long written;
    char *last = cli_environment("NAULA_TEST_DIE_AT_MENDING");
    if (last != NULL && ++written == strtoul(last, NULL, 10)) {
        _Exit(70);
    }
    naula_memory_release(last);
}

/** While NAULA_TEST_MENDING_FAILS is set the first worktree a run mends is said not to work, as the move's fault. */
static int fails_for_test(void) {
    static int has_failed;
    char *fails = cli_environment("NAULA_TEST_MENDING_FAILS");
    int now = fails != NULL && !has_failed;
    has_failed |= now;
    naula_memory_release(fails);
    return now;
}
#else
static void die_for_test(void) {
}

static int fails_for_test(void) {
    return 0;
}
#endif

/** Makes the one line file `name` in `folder` name `target`, relative where it was and unwritten where it does already. */
static naula_status point(const char *folder, const char *name, const char *prefix, const char *target,
                          naula_refusal *refusal) {
    char *line = NULL;
    naula_status status = read_line(folder, name, &line);
    size_t skipped = line != NULL && strncmp(line, prefix, strlen(prefix)) == 0 ? strlen(prefix) : 0;
    int is_relative = line != NULL && line[skipped] != '\0' && layout_filesystem_root_length(line + skipped) == 0;
    char *named = status != NAULA_OK ? NULL : is_relative ? path_from(folder, target) : naula_memory_duplicate_text(target);
    char *text = named == NULL ? NULL : cli_format("%s%s\n", prefix, named);
    if (status == NAULA_OK && text == NULL) {
        status = NAULA_OUT_OF_MEMORY;
    }
    if (status == NAULA_OK && (line == NULL || strncmp(line, text, strlen(line)) != 0 || text[strlen(line)] != '\n')) {
        unsigned long error = 0;
        die_for_test();
        status = disk_file_replace(folder, name, (const uint8_t *)text, strlen(text), DISK_FOR_NAULA_FILE, &error);
        if (status != NAULA_OK && status != NAULA_OUT_OF_MEMORY) {
            char reason[256];
            disk_error_text(error, reason, sizeof reason);
            naula_refuse(refusal, "worktree-not-mended", "close the program that holds the file open, or make it "
                                                         "writable, then run naula sync again",
                         "cannot write %s/%s, which links a worktree to its clone: %s", folder, name, reason);
            status = NAULA_REFUSED;
        }
    }
    naula_memory_release(text);
    naula_memory_release(named);
    naula_memory_release(line);
    return status;
}

static naula_status point_record(const char *record, const char *folder, naula_refusal *refusal) {
    char *target = cli_join(folder, ".git");
    naula_status status = target == NULL ? NAULA_OUT_OF_MEMORY : point(record, "gitdir", "", target, refusal);
    naula_memory_release(target);
    return status;
}

naula_status cli_worktrees_correct(const char *record, const char *folder, naula_refusal *refusal) {
    return point_record(record, folder, refusal);
}

/** A folder that moved, and where it was: what lies in it is looked at from both places. */
typedef struct moved_folder {
    const char *from;
    const char *to;
    naula_refusal *refusal;
} moved_folder;

static const char MEND_THE_RECORD[] = "the file commondir in the clone's record of it must hold ../.. alone, as git writes "
                                      "it, and names the clone by a path the move breaks; the next naula sync tries again";
static const char MEND_THE_WORKTREE[] = "look for the clone's old place by its full path, in the clone's configuration or "
                                        "the worktree's, and write it relative, or rename the .git file in that worktree, "
                                        "and the clone moves without it; the next naula sync tries again";

static const char MEND_THE_CLONE[] = "look for its old place by its full path, in its configuration, and write it relative; "
                                     "the next naula sync tries again";

static naula_status mend(const moved_folder *moved, const char *record, const char *folder) {
    char *why = NULL;
    int names_it = 1;
    naula_status status = point(folder, ".git", GITDIR, record, moved->refusal);
    if (status == NAULA_OK) {
        status = point_record(record, folder, moved->refusal);
    }
    if (status == NAULA_OK) {
        status = ask_git(folder, &why);
    }
    if (status == NAULA_OK) {
        status = names_its_clone(record, record, &names_it);
    }
    if (status == NAULA_OK && (why != NULL || fails_for_test())) {
        naula_refuse(moved->refusal, "worktree-not-mended", names_it ? MEND_THE_WORKTREE : MEND_THE_RECORD,
                     "once the clone is at %s, git fails in its linked worktree %s: %s", moved->to, folder,
                     why == NULL ? "(a test says so)" : why);
        status = NAULA_REFUSED;
    }
    naula_memory_release(why);
    return status;
}

/** Whether the `.git` of `folder`, which lay at `old_folder`, leads to the record, at its place now or before. */
static naula_status led_here(const char *folder, const char *old_folder, const char *record, const char *old_record,
                             int *leads) {
    char *line = NULL;
    const char *places[] = {folder, old_folder};
    *leads = 0;
    naula_status status = read_line(folder, ".git", &line);
    for (size_t index = 0; status == NAULA_OK && line != NULL && index < 2; index++) {
        char *named = strncmp(line, GITDIR, sizeof GITDIR - 1) == 0 ? resolved(places[index], line + sizeof GITDIR - 1)
                                                                    : NULL;
        *leads |= named != NULL && (layout_path_equal(named, record) || layout_path_equal(named, old_record));
        naula_memory_release(named);
    }
    naula_memory_release(line);
    return status;
}

/** Mends the worktree the record names, read where the record lies now and where it lay, once it leads back. */
static naula_status settle_record(const moved_folder *moved, const char *record) {
    char *old_record = carried(moved->to, moved->from, record);
    const char *places[] = {record, old_record};
    int is_mended = 0;
    naula_status status = old_record == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && !is_mended && index < 2; index++) {
        char *named = NULL;
        status = recorded_folder(record, places[index], &named);
        char *folder = named == NULL ? NULL : carried(moved->from, moved->to, named);
        char *old_folder = folder == NULL ? NULL : carried(moved->to, moved->from, folder);
        int leads = 0;
        if (status == NAULA_OK && named != NULL) {
            status = old_folder == NULL ? NAULA_OUT_OF_MEMORY
                                        : led_here(folder, old_folder, record, old_record, &leads);
        }
        if (status == NAULA_OK && leads) {
            status = mend(moved, record, folder);
            is_mended = 1;
        }
        naula_memory_release(old_folder);
        naula_memory_release(folder);
        naula_memory_release(named);
    }
    naula_memory_release(old_record);
    return status;
}

/** Mends a worktree that moved along although its clone did not: its record lies outside and names where it was. */
static naula_status settle_foreign(const moved_folder *moved, const char *folder) {
    char *old_folder = carried(moved->to, moved->from, folder);
    char *line = NULL;
    naula_status status = old_folder == NULL ? NAULA_OUT_OF_MEMORY : read_line(folder, ".git", &line);
    const char *places[] = {folder, old_folder};
    int is_mended = 0;
    for (size_t index = 0; status == NAULA_OK && !is_mended && line != NULL && index < 2; index++) {
        char *record = strncmp(line, GITDIR, sizeof GITDIR - 1) == 0 ? resolved(places[index], line + sizeof GITDIR - 1)
                                                                     : NULL;
        char *named = NULL;
        if (record != NULL && !layout_path_encloses(moved->to, record) && !layout_path_encloses(moved->from, record)) {
            status = recorded_folder(record, record, &named);
        }
        if (named != NULL && (layout_path_equal(named, folder) || layout_path_equal(named, old_folder))) {
            status = mend(moved, record, folder);
            is_mended = 1;
        }
        naula_memory_release(named);
        naula_memory_release(record);
    }
    naula_memory_release(line);
    naula_memory_release(old_folder);
    return status;
}

/** Asks git in the moved clone itself, whose worktrees may all work where it does not. */
static naula_status check_clone(const moved_folder *moved) {
    cli_git_kind kind = CLI_GIT_NONE;
    char *why = NULL;
    naula_status status = cli_git_kind_of(moved->to, &kind);
    if (status == NAULA_OK && kind == CLI_GIT_CLONE) {
        status = ask_git_in_clone(moved->to, &why);
    }
    if (status == NAULA_OK && why != NULL) {
        naula_refuse(moved->refusal, "worktree-not-mended", MEND_THE_CLONE, "once the clone is at %s, git fails in it: %s",
                     moved->to, why);
        status = NAULA_REFUSED;
    }
    naula_memory_release(why);
    return status;
}

naula_status cli_worktrees_settle(const char *from, const char *to, naula_refusal *refusal) {
    moved_folder moved = {from, to, refusal};
    git_tree tree;
    naula_status status = read_tree(to, &tree);
    for (size_t index = 0; status == NAULA_OK && index < tree.git_folders.count; index++) {
        cli_paths records = {NULL, 0};
        status = records_of(tree.git_folders.items[index], &records);
        for (size_t each = 0; status == NAULA_OK && each < records.count; each++) {
            status = settle_record(&moved, records.items[each]);
        }
        cli_paths_release(&records);
    }
    for (size_t index = 0; status == NAULA_OK && index < tree.leading.count; index++) {
        status = settle_foreign(&moved, tree.leading.items[index]);
    }
    release_tree(&tree);
    return status == NAULA_OK ? check_clone(&moved) : status;
}
