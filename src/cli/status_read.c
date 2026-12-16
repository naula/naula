#include <stdlib.h>
#include <string.h>

#include "cli.h"
#include "layout_apply_internal.h"
#include "naula/memory.h"
#include "status_git.h"
#include "status_internal.h"

#define FAR_REMOTES_ASKED 16
#define CALL_ARGUMENT_LIMIT 30

static const char *const BROKEN_GIT = ".git is there and git refuses it";

static char folded(char character) {
    return character >= 'A' && character <= 'Z' ? (char)(character - 'A' + 'a') : character;
}

static int starts_with_ignoring_case(const char *text, const char *prefix) {
    for (; *prefix != '\0'; text++, prefix++) {
        if (folded(*text) != folded(*prefix)) {
            return 0;
        }
    }
    return 1;
}

static int same_ignoring_case(const char *left, const char *right) {
    return strlen(left) == strlen(right) && starts_with_ignoring_case(left, right);
}

static int is_slash(char character) {
    return character == '/' || character == '\\';
}

static int is_letter(char character) {
    return folded(character) >= 'a' && folded(character) <= 'z';
}

int status_url_is_local(const char *url) {
    if (starts_with_ignoring_case(url, "file://")) {
        const char *host = url + 7;
        int is_drive = is_letter(host[0]) && host[1] == ':';
        return host[0] == '/' || is_drive || starts_with_ignoring_case(host, "localhost/");
    }
    if (is_slash(url[0])) {
        return !is_slash(url[1]);
    }
    const char *colon = strchr(url, ':');
    if (colon == NULL) {
        return 1;
    }
    int is_drive = colon == url + 1 && is_letter(url[0]);
    const char *slash = strpbrk(url, "/\\");
    return is_drive || (slash != NULL && slash < colon);
}

/** Sets `*text` to a copy of `length` bytes, releasing what it held. */
static naula_status keep(char **text, const char *bytes, size_t length) {
    naula_memory_release(*text);
    *text = cli_format("%.*s", (int)length, bytes);
    return *text == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status keep_text(char **text, const char *value) {
    return keep(text, value, strlen(value));
}

static naula_status grow(void **items, size_t count, size_t size) {
    void *grown = naula_memory_reallocate(*items, (count + 1) * size);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    *items = grown;
    memset((char *)grown + count * size, 0, size);
    return NAULA_OK;
}

/** The next line of `*cursor`, its end cut off, or NULL; `text` is written into. */
static char *next_line(char **cursor) {
    char *line = *cursor;
    if (line == NULL || *line == '\0') {
        return NULL;
    }
    size_t length = strcspn(line, "\n");
    *cursor = line[length] == '\0' ? line + length : line + length + 1;
    line[length] = '\0';
    if (length > 0 && line[length - 1] == '\r') {
        line[length - 1] = '\0';
    }
    return line;
}

/** git's own words for it name the folders above, which hold no answer either and are not what is wrong. */
static naula_status say_broken(char **reason) {
    return *reason != NULL && strncmp(*reason, "not a git repository", 20) == 0 ? keep_text(reason, BROKEN_GIT)
                                                                                : NAULA_OK;
}

static int holds(const char *folder, const char *name) {
    char *path = cli_join(folder, name);
    int found = path != NULL && cli_exists(path);
    naula_memory_release(path);
    return found;
}

/** The file `name` in `folder` as text, NULL when there is none or it cannot be read. */
static char *read_file(const char *folder, const char *name) {
    char *path = cli_join(folder, name);
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_refusal ignored = cli_fresh_refusal();
    naula_status status = path == NULL ? NAULA_OUT_OF_MEMORY : cli_read_file(path, &bytes, &length, &ignored);
    naula_memory_release(path);
    return status == NAULA_OK ? (char *)bytes : NULL;
}

/** Whether a line of a git config names a url off this disk, or another file that might. */
static int may_lead_off_this_disk(char *line) {
    line += strspn(line, " \t");
    if (starts_with_ignoring_case(line, "[include") || strchr(line, '\\') != NULL) {
        return 1;
    }
    char *value = starts_with_ignoring_case(line, "url") || strchr(line, ']') != NULL ? strchr(line, '=') : NULL;
    if (value == NULL) {
        return 0;
    }
    value += 1 + strspn(value + 1, " \t\"");
    return !status_url_is_local(value);
}

int status_is_surely_local(const char *path) {
    char *directory = cli_join(path, ".git");
    char *config = directory != NULL && cli_is_folder(directory) && !holds(directory, "worktrees") &&
                           !holds(directory, "commondir") && !holds(directory, "config.worktree")
                       ? read_file(directory, "config")
                       : NULL;
    int is_local = config != NULL;
    char *cursor = config;
    for (char *line = next_line(&cursor); is_local && line != NULL; line = next_line(&cursor)) {
        is_local = !may_lead_off_this_disk(line);
    }
    naula_memory_release(config);
    naula_memory_release(directory);
    return is_local;
}

/** An ordinary `.git` folder is the git directory itself, so git is asked only where the rest could not tell. */
static naula_status open_ordinary(status_tree *tree, const char *directory) {
    tree->is_main = 1;
    naula_status status = keep_text(&tree->git_directory, directory);
    return status == NAULA_OK ? keep_text(&tree->common_directory, directory) : status;
}

/**
 * @implNote Where a `.git` is broken git goes on to the folders above, and answers for the repo around it as if it had
 * been asked for that one. Only the prefix, which is empty at the top of a working tree alone, tells the two apart.
 */
static naula_status ask_directories(status_tree *tree) {
    const char *arguments[] = {"rev-parse", "--show-prefix", "--absolute-git-dir", "--git-common-dir", NULL};
    naula_run_result result;
    naula_status status = status_git(tree->path, arguments, &result, &tree->unreadable);
    if (status != NAULA_OK || tree->unreadable != NULL) {
        return status == NAULA_OK ? say_broken(&tree->unreadable) : status;
    }
    char *cursor = result.output;
    char *prefix = next_line(&cursor);
    char *directory = next_line(&cursor);
    char *common = next_line(&cursor);
    if (prefix == NULL || common == NULL || *cursor != '\0' || prefix[0] != '\0') {
        status = keep_text(&tree->unreadable, BROKEN_GIT);
    } else {
        status = keep_text(&tree->git_directory, directory);
        tree->is_main = status == NAULA_OK && !holds(directory, "commondir");
        if (status == NAULA_OK) {
            int is_whole = is_slash(common[0]) || (is_letter(common[0]) && common[1] == ':');
            tree->common_directory = tree->is_main ? naula_memory_duplicate_text(directory)
                                     : is_whole    ? naula_memory_duplicate_text(common)
                                                   : cli_join(tree->path, common);
            status = tree->common_directory == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
        }
    }
    naula_run_result_release(&result);
    return status;
}

naula_status status_open_tree(status_tree *tree) {
    char *directory = cli_join(tree->path, ".git");
    if (directory == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    int is_ordinary = cli_is_folder(directory) && !holds(directory, "commondir") && status_git_can_stay(tree->path);
    naula_status status = is_ordinary ? open_ordinary(tree, directory) : ask_directories(tree);
    naula_memory_release(directory);
    return status;
}

static naula_status read_branch_header(status_tree *tree, const char *header) {
    static const char oid[] = "branch.oid ";
    static const char head[] = "branch.head ";
    static const char upstream[] = "branch.upstream ";
    static const char distance[] = "branch.ab ";
    if (strncmp(header, oid, sizeof oid - 1) == 0 && header[sizeof oid - 1] != '(') {
        return keep_text(&tree->head, header + sizeof oid - 1);
    }
    if (strncmp(header, head, sizeof head - 1) == 0 && strcmp(header + sizeof head - 1, "(detached)") != 0) {
        return keep_text(&tree->branch, header + sizeof head - 1);
    }
    if (strncmp(header, upstream, sizeof upstream - 1) == 0) {
        return keep_text(&tree->upstream, header + sizeof upstream - 1);
    }
    if (strncmp(header, distance, sizeof distance - 1) == 0) {
        char *rest = NULL;
        tree->ahead = (size_t)strtoull(header + sizeof distance, &rest, 10);
        tree->behind = rest[0] == ' ' && rest[1] == '-' ? (size_t)strtoull(rest + 2, NULL, 10) : 0;
    }
    return NAULA_OK;
}

static const char *skip_fields(const char *entry, unsigned count) {
    for (; count > 0 && entry != NULL; count--) {
        entry = strchr(entry, ' ');
        entry = entry == NULL ? NULL : entry + 1;
    }
    return entry;
}

/** An ordinary entry, `1 XY sub mH mI mW hH hI path`: a submodule only checked out elsewhere is no edit of this repo. */
static naula_status read_ordinary_entry(status_tree *tree, const char *entry) {
    int moved = strlen(entry) > 8 && entry[2] == '.' && entry[5] == 'S' && entry[6] == 'C';
    if (!moved) {
        int is_deleted = strlen(entry) > 3 && entry[2] == '.' && entry[3] == 'D';
        tree->deleted += is_deleted;
        tree->changed += !is_deleted;
        return NAULA_OK;
    }
    tree->submodules_moved++;
    const char *path = skip_fields(entry, 8);
    return tree->first_moved_submodule != NULL || path == NULL ? NAULA_OK
                                                               : keep_text(&tree->first_moved_submodule, path);
}

static naula_status read_entries(status_tree *tree, const naula_run_result *result) {
    naula_status status = NAULA_OK;
    int has_distance = 0;
    for (size_t at = 0; status == NAULA_OK && at < result->output_length; at += strlen(result->output + at) + 1) {
        const char *entry = result->output + at;
        if (entry[0] == '#') {
            has_distance |= strncmp(entry, "# branch.ab ", 12) == 0;
            status = read_branch_header(tree, entry + 2);
        } else if (entry[0] == '1') {
            status = read_ordinary_entry(tree, entry);
        } else if (entry[0] == '2') {
            tree->changed++;
            at += strlen(entry) + 1;
        } else if (entry[0] == 'u') {
            tree->changed++;
        } else if (entry[0] == '?') {
            tree->untracked++;
        }
    }
    if (!has_distance) {
        naula_memory_release(tree->upstream);
        tree->upstream = NULL;
    }
    return status;
}

/** A rebase stopped at a conflict leaves the marks of the pick it was making too, so it is looked for first. */
static const char *unfinished_operation(const char *git_directory) {
    static const char *const marks[][2] = {
        {"rebase-merge", "rebase"},           {"rebase-apply", "rebase"}, {"MERGE_HEAD", "merge"},
        {"CHERRY_PICK_HEAD", "cherry-pick"}, {"REVERT_HEAD", "revert"},  {"BISECT_LOG", "bisect"},
    };
    for (size_t index = 0; index < sizeof marks / sizeof marks[0]; index++) {
        if (holds(git_directory, marks[index][0])) {
            return marks[index][1];
        }
    }
    return NULL;
}

naula_status status_read_tree(status_tree *tree) {
    const char *arguments[] = {"status", "--porcelain=v2", "--branch", "-z", "--untracked-files=normal",
                               "--ignore-submodules=dirty", NULL};
    naula_run_result result;
    naula_status status = status_git(tree->path, arguments, &result, &tree->unreadable);
    if (status != NAULA_OK || tree->unreadable != NULL) {
        return status == NAULA_OK ? say_broken(&tree->unreadable) : status;
    }
    status = read_entries(tree, &result);
    naula_run_result_release(&result);
    tree->in_progress = unfinished_operation(tree->git_directory);
    return status;
}

static naula_status add_far_remote(status_repo *repo, const char *name, size_t length) {
    naula_status status = grow((void **)&repo->far_remotes, repo->far_remote_count, sizeof *repo->far_remotes);
    if (status == NAULA_OK) {
        status = keep(&repo->far_remotes[repo->far_remote_count], name, length);
        repo->far_remote_count += status == NAULA_OK;
    }
    if (status == NAULA_OK && strcmp(repo->far_remotes[repo->far_remote_count - 1], "origin") == 0) {
        char *origin = repo->far_remotes[repo->far_remote_count - 1];
        repo->far_remotes[repo->far_remote_count - 1] = repo->far_remotes[0];
        repo->far_remotes[0] = origin;
    }
    return status;
}

/** The one remote a repo is shown with: one off this disk before one on it, then origin, then the first by name. */
typedef struct shown_remote {
    const char *name;
    size_t length;
    const char *url;
    int is_far;
} shown_remote;

static int is_shown_before(const shown_remote *left, const shown_remote *right) {
    if (right->url == NULL || left->is_far != right->is_far) {
        return right->url == NULL || left->is_far;
    }
    int left_is_origin = left->length == 6 && strncmp(left->name, "origin", 6) == 0;
    int right_is_origin = right->length == 6 && strncmp(right->name, "origin", 6) == 0;
    if (left_is_origin != right_is_origin) {
        return left_is_origin;
    }
    size_t shorter = left->length < right->length ? left->length : right->length;
    int order = strncmp(left->name, right->name, shorter);
    return order < 0 || (order == 0 && left->length < right->length);
}

/** `git config` answers outside a repo too, from the user's own file, so finding no remote does not say there is one. */
static naula_status confirm_repo(status_repo *repo) {
    const char *arguments[] = {"rev-parse", "--git-dir", NULL};
    naula_run_result result;
    naula_status status = status_git(repo->trees[0].path, arguments, &result, &repo->unreadable);
    naula_run_result_release(&result);
    return status == NAULA_OK && repo->unreadable != NULL ? say_broken(&repo->unreadable) : status;
}

naula_status status_read_remotes(status_repo *repo) {
    const char *arguments[] = {"config", "-z", "--get-regexp", "^remote\\..*\\.url$", NULL};
    naula_run_result result;
    naula_status status = status_git_with_input(repo->trees[0].path, arguments, NULL, 0, 1, &result, &repo->unreadable);
    if (status != NAULA_OK || repo->unreadable != NULL) {
        return status == NAULA_OK ? say_broken(&repo->unreadable) : status;
    }
    shown_remote shown = {NULL, 0, NULL, 0};
    for (size_t at = 0; status == NAULA_OK && at < result.output_length; at += strlen(result.output + at) + 1) {
        const char *entry = result.output + at;
        const char *url = strchr(entry, '\n');
        size_t key = url == NULL ? 0 : (size_t)(url - entry);
        if (key <= strlen("remote..url")) {
            continue;
        }
        shown_remote each = {entry + strlen("remote."), key - strlen("remote..url"), url + 1, 0};
        each.is_far = !status_url_is_local(each.url);
        repo->has_local_remote |= !each.is_far;
        if (each.is_far) {
            status = add_far_remote(repo, each.name, each.length);
        }
        shown = is_shown_before(&each, &shown) ? each : shown;
    }
    if (status == NAULA_OK && shown.url != NULL) {
        status = keep_text(&repo->remote, shown.url);
    }
    naula_run_result_release(&result);
    return status == NAULA_OK && repo->far_remote_count == 0 ? confirm_repo(repo) : status;
}

static int is_among(const status_repo *repo, const status_tree *tree) {
    for (size_t index = 0; index < repo->tree_count; index++) {
        const char *known = repo->trees[index].git_directory;
        if (known != NULL && tree->git_directory != NULL && apply_same_path(known, tree->git_directory)) {
            return 1;
        }
    }
    return 0;
}

void status_tree_release(status_tree *tree) {
    naula_memory_release(tree->path);
    naula_memory_release(tree->shown);
    naula_memory_release(tree->git_directory);
    naula_memory_release(tree->common_directory);
    naula_memory_release(tree->first_moved_submodule);
    naula_memory_release(tree->head);
    naula_memory_release(tree->branch);
    naula_memory_release(tree->upstream);
    naula_memory_release(tree->unreadable);
}

/** One entry of `git worktree list`; `head` is NULL unless it is detached. */
typedef struct listed_worktree {
    const char *path;
    const char *head;
    int is_detached;
    int is_bare;
} listed_worktree;

/** Opens the worktree; a folder that is gone, or that another repo has taken since, leaves only its detached HEAD. */
static naula_status open_worktree(const status_repo *repo, const listed_worktree *listed, status_tree *tree) {
    naula_status status = keep_text(&tree->path, listed->path);
    if (status == NAULA_OK) {
        status = keep_text(&tree->shown, listed->path);
    }
    if (status == NAULA_OK && cli_is_folder(listed->path)) {
        status = status_open_tree(tree);
    }
    const char *common = tree->common_directory;
    tree->is_gone = tree->unreadable == NULL &&
                    (common == NULL || !apply_same_path(common, repo->trees[0].common_directory));
    if (status == NAULA_OK && tree->is_gone && listed->is_detached && listed->head != NULL) {
        status = keep_text(&tree->head, listed->head);
    }
    return status;
}

static naula_status add_worktree(status_repo *repo, const listed_worktree *listed) {
    status_tree tree;
    memset(&tree, 0, sizeof tree);
    tree.outside_root = 1;
    naula_status status = open_worktree(repo, listed, &tree);
    int holds_nothing = tree.is_gone && tree.head == NULL;
    int is_new = status == NAULA_OK && !holds_nothing && (tree.is_gone || !is_among(repo, &tree));
    if (is_new) {
        status = grow((void **)&repo->trees, repo->tree_count, sizeof *repo->trees);
    }
    if (is_new && status == NAULA_OK) {
        repo->trees[repo->tree_count++] = tree;
        return NAULA_OK;
    }
    status_tree_release(&tree);
    return status;
}

naula_status status_add_worktrees(status_repo *repo) {
    if (!holds(repo->trees[0].common_directory, "worktrees")) {
        return NAULA_OK;
    }
    const char *arguments[] = {"worktree", "list", "--porcelain", NULL};
    naula_run_result result;
    char *reason = NULL;
    naula_status status = status_git(repo->trees[0].path, arguments, &result, &reason);
    if (status != NAULA_OK || reason != NULL) {
        naula_memory_release(reason);
        return status;
    }
    char *cursor = result.output;
    listed_worktree listed = {NULL, NULL, 0, 0};
    for (char *line = next_line(&cursor); status == NAULA_OK && line != NULL; line = next_line(&cursor)) {
        if (strncmp(line, "worktree ", 9) == 0) {
            listed = (listed_worktree){line + 9, NULL, 0, 0};
        } else if (strncmp(line, "HEAD ", 5) == 0) {
            listed.head = line + 5;
        }
        listed.is_detached |= strcmp(line, "detached") == 0;
        listed.is_bare |= strcmp(line, "bare") == 0;
        if (line[0] == '\0' && listed.path != NULL && !listed.is_bare) {
            status = add_worktree(repo, &listed);
        }
    }
    naula_run_result_release(&result);
    return status;
}

/** Arguments for one git call, `texts` holding those made for it. */
typedef struct argument_list {
    const char *items[CALL_ARGUMENT_LIMIT];
    size_t count;
    char *texts[FAR_REMOTES_ASKED];
    size_t text_count;
} argument_list;

static void add_argument(argument_list *list, const char *argument) {
    if (list->count + 1 < CALL_ARGUMENT_LIMIT) {
        list->items[list->count++] = argument;
        list->items[list->count] = NULL;
    }
}

static void release_arguments(argument_list *list) {
    for (size_t index = 0; index < list->text_count; index++) {
        naula_memory_release(list->texts[index]);
    }
}

/** Takes out what remotes off this disk hold; past the number asked for, a commit is reported rather than missed. */
static naula_status add_far_remotes(argument_list *list, const status_repo *repo) {
    if (repo->far_remote_count > 0 && !repo->has_local_remote) {
        add_argument(list, "--remotes");
        return NAULA_OK;
    }
    for (size_t index = 0; index < repo->far_remote_count && index < FAR_REMOTES_ASKED; index++) {
        char *text = cli_format("--remotes=%s", repo->far_remotes[index]);
        if (text == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        list->texts[list->text_count++] = text;
        add_argument(list, text);
    }
    return NAULA_OK;
}

static const char *folder_of(const status_repo *repo) {
    for (size_t index = 0; index < repo->tree_count; index++) {
        if (repo->trees[index].unreadable == NULL && !repo->trees[index].is_gone) {
            return repo->trees[index].path;
        }
    }
    return NULL;
}

/** The number git answers, or 0 with the repo's `unreadable` set. */
static naula_status ask_count(status_repo *repo, const char *const *arguments, size_t *count) {
    naula_run_result result;
    *count = 0;
    naula_status status = status_git(folder_of(repo), arguments, &result, &repo->unreadable);
    if (status == NAULA_OK && repo->unreadable == NULL) {
        *count = (size_t)strtoull(result.output, NULL, 10);
        naula_run_result_release(&result);
    }
    return status;
}

static size_t count_lines(const naula_run_result *result) {
    size_t lines = 0;
    for (size_t index = 0; index < result->output_length; index++) {
        lines += result->output[index] == '\n';
    }
    return lines;
}

typedef enum stash_evidence { STASH_NONE = 0, STASH_UNKNOWN = 1, STASH_CERTAIN = 2 } stash_evidence;

/** What the repo's files alone say of a stash: nothing where a table holds the refs, or the packed ones are unread. */
static stash_evidence look_for_a_stash(const status_repo *repo) {
    const char *common = NULL;
    for (size_t index = 0; common == NULL && index < repo->tree_count; index++) {
        common = repo->trees[index].common_directory;
    }
    if (common == NULL || holds(common, "reftable")) {
        return STASH_UNKNOWN;
    }
    if (holds(common, "refs/stash")) {
        return STASH_CERTAIN;
    }
    char *packed = read_file(common, "packed-refs");
    stash_evidence evidence = packed == NULL                          ? holds(common, "packed-refs")
                              : strstr(packed, " refs/stash\n") != NULL ? STASH_CERTAIN
                                                                      : STASH_NONE;
    naula_memory_release(packed);
    return evidence;
}

static naula_status count_stashes(status_repo *repo) {
    stash_evidence evidence = look_for_a_stash(repo);
    if (evidence == STASH_NONE) {
        return NAULA_OK;
    }
    const char *arguments[] = {"stash", "list", "--format=%H", NULL};
    naula_run_result result;
    naula_status status = status_git(folder_of(repo), arguments, &result, &repo->unreadable);
    if (status == NAULA_OK && repo->unreadable == NULL) {
        size_t listed = count_lines(&result);
        repo->stashes = listed == 0 && evidence == STASH_CERTAIN ? 1 : listed;
        naula_run_result_release(&result);
    }
    return status;
}

/** A HEAD no branch is checked out at, which alone may hold commits. */
static int is_detached(const status_tree *tree) {
    return tree->unreadable == NULL && tree->head != NULL && tree->branch == NULL;
}

static naula_status count_tag_only(status_repo *repo) {
    argument_list list = {{"rev-list", "--count", "--tags", "--not", "--branches", NULL}, 5, {NULL}, 0};
    naula_status status = add_far_remotes(&list, repo);
    for (size_t index = 0; index < repo->tree_count; index++) {
        if (is_detached(&repo->trees[index])) {
            add_argument(&list, repo->trees[index].head);
        }
    }
    add_argument(&list, "--");
    status = status == NAULA_OK ? ask_count(repo, list.items, &repo->tag_only) : status;
    release_arguments(&list);
    return status;
}

/** Whether `hash` is among the changes `cherry` says the remote has already, each on a line `- <hash>`. */
static int is_already_there(const char *cherry, const char *hash) {
    size_t length = strlen(hash);
    for (const char *line = cherry; line != NULL && *line != '\0';) {
        if (line[0] == '-' && strncmp(line + 2, hash, length) == 0) {
            return 1;
        }
        line = strchr(line, '\n');
        line = line == NULL ? NULL : line + 1;
    }
    return 0;
}

/**
 * Counts the commits of `log`, one line `<hash>\t<author's email>` each, into `branch`. git never lists a merge in
 * `cherry`, so one stays in, conflicts resolved by hand and all.
 */
static void count_commits(char *log, const char *cherry, const char *email, status_branch *branch) {
    int any_mine = 0;
    char *cursor = log;
    for (char *hash = next_line(&cursor); hash != NULL; hash = next_line(&cursor)) {
        char *author = strchr(hash, '\t');
        if (author == NULL) {
            continue;
        }
        *author++ = '\0';
        branch->commits++;
        if (!is_already_there(cherry, hash)) {
            branch->kept++;
            any_mine |= email == NULL || same_ignoring_case(author, email);
        }
    }
    branch->by_others = branch->kept > 0 && !any_mine;
}

/** What `git cherry` says of `revision` against `against`, or NULL where it cannot say, which leaves every commit in. */
static naula_status ask_cherry(const status_repo *repo, const char *against, const char *revision, char **cherry) {
    *cherry = NULL;
    if (against == NULL) {
        return NAULA_OK;
    }
    const char *arguments[] = {"cherry", against, revision, NULL};
    naula_run_result result;
    char *reason = NULL;
    naula_status status = status_git(folder_of(repo), arguments, &result, &reason);
    if (status == NAULA_OK && reason == NULL) {
        *cherry = naula_memory_duplicate_text(result.output);
        status = *cherry == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
        naula_run_result_release(&result);
    }
    naula_memory_release(reason);
    return status;
}

/** Adds `revision` as `name`, or as the detached HEAD of `worktree`, when it holds a commit no far remote does. */
static naula_status add_unpushed(status_repo *repo, const char *revision, const char *against, const char *name,
                                 const char *worktree, const char *email) {
    argument_list list = {{"log", "--no-show-signature", "--no-color", "--format=%H%x09%ae", revision, "--not", NULL},
                          6, {NULL}, 0};
    if (name == NULL) {
        add_argument(&list, "--branches");
    }
    naula_status status = add_far_remotes(&list, repo);
    if (status == NAULA_OK && list.count == 6) {
        list.items[--list.count] = NULL;
    }
    add_argument(&list, "--");
    naula_run_result result;
    memset(&result, 0, sizeof result);
    if (status == NAULA_OK) {
        status = status_git(folder_of(repo), list.items, &result, &repo->unreadable);
    }
    release_arguments(&list);
    if (status != NAULA_OK || repo->unreadable != NULL || result.output_length == 0) {
        naula_run_result_release(&result);
        return status;
    }
    char *cherry = NULL;
    status = ask_cherry(repo, against, revision, &cherry);
    if (status == NAULA_OK) {
        status = grow((void **)&repo->branches, repo->branch_count, sizeof *repo->branches);
    }
    if (status == NAULA_OK) {
        status_branch *branch = &repo->branches[repo->branch_count++];
        status = name == NULL ? NAULA_OK : keep_text(&branch->name, name);
        if (status == NAULA_OK && worktree != NULL) {
            status = keep_text(&branch->worktree, worktree);
        }
        count_commits(result.output, cherry, email, branch);
    }
    naula_memory_release(cherry);
    naula_run_result_release(&result);
    return status;
}

/** Whether the full name `reference` is a branch of one of the remotes off this disk. */
static int is_on_a_far_remote(const status_repo *repo, const char *reference) {
    static const char remotes[] = "refs/remotes/";
    if (strncmp(reference, remotes, sizeof remotes - 1) != 0) {
        return 0;
    }
    const char *name = reference + sizeof remotes - 1;
    for (size_t index = 0; index < repo->far_remote_count; index++) {
        size_t length = strlen(repo->far_remotes[index]);
        if (strncmp(name, repo->far_remotes[index], length) == 0 && name[length] == '/') {
            return 1;
        }
    }
    return 0;
}

/** Each branch on a line `<short name>\t<full name>\t<upstream's full name>\t<[gone] when the upstream is>`. */
static naula_status add_unpushed_branches(status_repo *repo, const char *default_branch, const char *email) {
    const char *arguments[] = {"for-each-ref", "--format=%(refname:lstrip=2)%09%(refname)%09%(upstream)%09%(upstream:track)",
                               "refs/heads", NULL};
    naula_run_result result;
    naula_status status = status_git(folder_of(repo), arguments, &result, &repo->unreadable);
    if (status != NAULA_OK || repo->unreadable != NULL) {
        return status;
    }
    char *cursor = result.output;
    for (char *name = next_line(&cursor); status == NAULA_OK && repo->unreadable == NULL && name != NULL;
         name = next_line(&cursor)) {
        char *fields[3] = {NULL, NULL, NULL};
        char *rest = name;
        for (size_t index = 0; index < 3 && rest != NULL; index++) {
            rest = strchr(rest, '\t');
            if (rest != NULL) {
                *rest++ = '\0';
                fields[index] = rest;
            }
        }
        if (fields[2] == NULL) {
            continue;
        }
        int follows = is_on_a_far_remote(repo, fields[1]) && strcmp(fields[2], "[gone]") != 0;
        status = add_unpushed(repo, fields[0], follows ? fields[1] : default_branch, name, NULL, email);
    }
    naula_run_result_release(&result);
    return status;
}

static naula_status read_email(const status_repo *repo, char **email) {
    const char *arguments[] = {"config", "user.email", NULL};
    naula_run_result result;
    char *reason = NULL;
    *email = NULL;
    naula_status status = status_git(folder_of(repo), arguments, &result, &reason);
    if (status == NAULA_OK && reason == NULL) {
        size_t length = strcspn(result.output, "\r\n");
        status = length == 0 ? NAULA_OK : keep(email, result.output, length);
        naula_run_result_release(&result);
    }
    naula_memory_release(reason);
    return status;
}

/** The commits a branch, a tag or a detached HEAD holds and no far remote does: at 0, every one is safe. */
static naula_status count_not_far(status_repo *repo, size_t *count) {
    argument_list list = {{"rev-list", "--count", "--branches", "--tags", NULL}, 4, {NULL}, 0};
    for (size_t index = 0; index < repo->tree_count; index++) {
        if (is_detached(&repo->trees[index])) {
            add_argument(&list, repo->trees[index].head);
        }
    }
    add_argument(&list, "--not");
    size_t before = list.count;
    naula_status status = add_far_remotes(&list, repo);
    if (list.count == before) {
        list.items[--list.count] = NULL;
    }
    add_argument(&list, "--");
    if (status == NAULA_OK) {
        status = ask_count(repo, list.items, count);
    }
    release_arguments(&list);
    return status;
}

static naula_status read_unpushed(status_repo *repo) {
    char *email = NULL;
    char *default_branch = NULL;
    naula_status status = read_email(repo, &email);
    if (status == NAULA_OK && repo->far_remote_count > 0) {
        default_branch = cli_format("refs/remotes/%s/HEAD", repo->far_remotes[0]);
        status = default_branch == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    if (status == NAULA_OK) {
        status = add_unpushed_branches(repo, default_branch, email);
    }
    for (size_t index = 0; status == NAULA_OK && repo->unreadable == NULL && index < repo->tree_count; index++) {
        const status_tree *tree = &repo->trees[index];
        if (is_detached(tree)) {
            status = add_unpushed(repo, tree->head, default_branch, NULL, index == 0 ? NULL : tree->shown, email);
        }
    }
    naula_memory_release(email);
    naula_memory_release(default_branch);
    return status;
}

/** A fetch that failed leaves the file empty, its time no fetch's. */
static void take_later(int64_t *latest, const char *folder) {
    char *path = cli_join(folder, "FETCH_HEAD");
    char *fetched = read_file(folder, "FETCH_HEAD");
    int is_fetch = fetched != NULL && fetched[0] != '\0';
    naula_memory_release(fetched);
    int64_t seconds = 0;
    if (path != NULL && is_fetch && cli_modified_time(path, &seconds) == NAULA_OK && seconds > *latest) {
        *latest = seconds;
    }
    naula_memory_release(path);
}

naula_status status_read_repo(status_repo *repo) {
    if (folder_of(repo) == NULL) {
        return keep_text(&repo->unreadable, repo->trees[0].unreadable);
    }
    for (size_t index = 0; index < repo->tree_count; index++) {
        if (repo->trees[index].git_directory != NULL) {
            take_later(&repo->fetched, repo->trees[index].git_directory);
        }
        if (repo->trees[index].common_directory != NULL) {
            take_later(&repo->fetched, repo->trees[index].common_directory);
        }
    }
    size_t not_far = 0;
    naula_status status = count_stashes(repo);
    if (status == NAULA_OK && repo->unreadable == NULL) {
        status = count_not_far(repo, &not_far);
    }
    if (status == NAULA_OK && repo->unreadable == NULL && not_far > 0) {
        status = count_tag_only(repo);
    }
    if (status == NAULA_OK && repo->unreadable == NULL && not_far > repo->tag_only) {
        status = read_unpushed(repo);
    }
    return status;
}

void status_scan_release(status_scan *scan) {
    for (size_t index = 0; index < scan->count; index++) {
        status_repo *repo = &scan->repos[index];
        for (size_t tree = 0; tree < repo->tree_count; tree++) {
            status_tree_release(&repo->trees[tree]);
        }
        for (size_t remote = 0; remote < repo->far_remote_count; remote++) {
            naula_memory_release(repo->far_remotes[remote]);
        }
        for (size_t branch = 0; branch < repo->branch_count; branch++) {
            naula_memory_release(repo->branches[branch].name);
            naula_memory_release(repo->branches[branch].worktree);
        }
        naula_memory_release(repo->trees);
        naula_memory_release(repo->far_remotes);
        naula_memory_release(repo->branches);
        naula_memory_release(repo->remote);
        naula_memory_release(repo->unreadable);
    }
    naula_memory_release(scan->repos);
    memset(scan, 0, sizeof *scan);
}
