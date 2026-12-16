#include <stdio.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"
#include "cli.h"
#include "naula/json.h"
#include "naula/memory.h"
#include "status_print.h"

#define PATH_WIDTH_LIMIT 50
#define BRANCHES_SHOWN 3
#define NESTED_SHOWN 3

/** Prints text that came from a repo: a control character in it would reach the terminal as a command. */
static int print_plain(const char *text, size_t length) {
    for (size_t index = 0; index < length; index++) {
        unsigned char character = (unsigned char)text[index];
        putchar(character < 0x20 || character == 0x7F ? '?' : character);
    }
    return (int)length;
}

static void print_name(const char *text) {
    print_plain(text, strlen(text));
}

static void print_count(size_t count, const char *one, const char *many) {
    printf("%zu %s", count, count == 1 ? one : many);
}

static void print_branch(const status_finding *finding) {
    print_count(finding->count, "commit on ", "commits on ");
    print_name(finding->text == NULL ? "a detached HEAD" : finding->text);
}

static void print_remote(const char *url) {
    size_t length = 0;
    const char *name = status_remote_name(url, &length);
    print_plain(name, length);
}

static void print_finding(const status_finding *finding) {
    switch (finding->code) {
        case STATUS_UNREADABLE:
            print_name(finding->text);
            break;
        case STATUS_NO_REMOTE:
            fputs(finding->text == NULL ? "no remote" : "no remote off this disk (", stdout);
            if (finding->text != NULL) {
                print_name(finding->text);
                putchar(')');
            }
            break;
        case STATUS_UNPUSHED:
            print_branch(finding);
            fputs(finding->by_others ? ", none by you" : "", stdout);
            break;
        case STATUS_IN_PROGRESS:
            printf("an unfinished %s", finding->text);
            break;
        case STATUS_CHANGED:
            print_count(finding->count, "changed file", "changed files");
            break;
        case STATUS_UNTRACKED:
            print_count(finding->count, "untracked file", "untracked files");
            break;
        case STATUS_STASHED:
            print_count(finding->count, "stash", "stashes");
            break;
        case STATUS_DIVERGED:
            printf("%zu ahead, %zu behind", finding->count, finding->behind);
            break;
        case STATUS_BEHIND:
            printf("%zu behind", finding->behind);
            break;
        case STATUS_DELETED:
            print_count(finding->count, "deleted file git still holds", "deleted files git still holds");
            break;
        case STATUS_SUBMODULE_MOVED:
            if (finding->count == 1 && finding->text != NULL) {
                fputs("submodule ", stdout);
                print_name(finding->text);
                fputs(" at another commit", stdout);
            } else {
                printf("%zu submodules at another commit", finding->count);
            }
            break;
        case STATUS_NO_UPSTREAM:
            fputs("no upstream", stdout);
            break;
        case STATUS_CLONED_TWICE:
            break;
        case STATUS_TAG_ONLY:
            print_count(finding->count, "commit only a tag reaches", "commits only a tag reaches");
            break;
        case STATUS_ALREADY_THERE:
            print_branch(finding);
            fputs(" already on the remote", stdout);
            break;
    }
    if (finding->worktree != NULL) {
        fputs(" in ", stdout);
        print_name(finding->worktree);
    }
}

/** How many working trees other than the row's own have a finding. */
static size_t count_worktrees(const status_row *row) {
    size_t count = 0;
    for (size_t index = 0; index < row->finding_count; index++) {
        const char *worktree = row->findings[index].worktree;
        int is_new = worktree != NULL;
        for (size_t before = 0; is_new && before < index; before++) {
            const char *other = row->findings[before].worktree;
            is_new = other == NULL || strcmp(other, worktree) != 0;
        }
        count += is_new;
    }
    return count;
}

/**
 * Every finding but the clones, which have a section of their own, and what only tags reach. Unless all is asked for,
 * only the number is said of what would drown the row: the branches past a few, and the other worktrees when there is
 * more than one.
 */
static void print_findings(const status_row *row, int all) {
    size_t worktrees = count_worktrees(row);
    int names_worktrees = all || worktrees == 1;
    size_t branches = 0;
    size_t hidden = 0;
    const char *separator = "";
    for (size_t index = 0; index < row->finding_count; index++) {
        const status_finding *finding = &row->findings[index];
        int is_branch = finding->code == STATUS_UNPUSHED;
        int is_elsewhere = finding->worktree != NULL && !names_worktrees;
        branches += is_branch && !is_elsewhere;
        int is_for_all = finding->code == STATUS_TAG_ONLY && !all;
        int is_left_out = is_elsewhere || is_for_all || finding->code == STATUS_CLONED_TWICE;
        if (is_branch && !is_elsewhere && !all && branches > BRANCHES_SHOWN) {
            hidden++;
        } else if (!is_left_out) {
            fputs(separator, stdout);
            print_finding(finding);
            separator = "; ";
        }
        int is_last = index + 1 == row->finding_count || row->findings[index + 1].code != STATUS_UNPUSHED;
        if (is_branch && is_last && hidden > 0) {
            printf("; %zu more %s with commits only here", hidden, hidden == 1 ? "branch" : "branches");
        }
    }
    if (worktrees > 0 && !names_worktrees) {
        printf("%s%zu other worktrees with something to say (--all names them)", separator, worktrees);
    }
}

/** The row of the unfolded repo closest around `row`, or NULL. */
static const status_row *repo_around(const status_answer *answer, const status_row *row) {
    const status_row *around = NULL;
    for (size_t index = 0; index < answer->row_count; index++) {
        const status_row *other = &answer->rows[index];
        size_t length = strlen(other->shown);
        int holds_it = other->repo->fold == STATUS_NOT_FOLDED && strncmp(row->shown, other->shown, length) == 0 &&
                       row->shown[length] == '/';
        if (holds_it && (around == NULL || length > strlen(around->shown))) {
            around = other;
        }
    }
    return around;
}

/**
 * Says how many nested checkouts the repo around `row` holds in this section where they are more than a few, once, at
 * the first of them. 0 when the row is to be printed itself.
 */
static int print_as_one_of_many(const status_answer *answer, const status_row *row) {
    const status_row *around = row->repo->fold == STATUS_NESTED ? repo_around(answer, row) : NULL;
    size_t count = 0;
    int is_first = 1;
    for (size_t index = 0; around != NULL && index < answer->row_count; index++) {
        const status_row *other = &answer->rows[index];
        if (other->repo->fold != STATUS_NESTED || !other->listed || other->section != row->section ||
            repo_around(answer, other) != around) {
            continue;
        }
        is_first = is_first && (count > 0 || other == row);
        count++;
    }
    if (count <= NESTED_SHOWN) {
        return 0;
    }
    if (is_first) {
        fputs("  ", stdout);
        print_name(around->shown);
        printf("/...  %zu nested checkouts with work only here (--all names them)\n", count);
    }
    return 1;
}

static int path_width(const status_answer *answer) {
    size_t width = 0;
    for (size_t index = 0; index < answer->row_count; index++) {
        size_t length = strlen(answer->rows[index].shown);
        if (answer->rows[index].listed && length <= PATH_WIDTH_LIMIT && length > width) {
            width = length;
        }
    }
    return (int)width;
}

static void print_heading(const char *heading, int *any) {
    printf("%s%s\n", *any ? "\n" : "", heading);
    *any = 1;
}

static void print_section(const status_answer *answer, status_section section, const char *heading, int all, int *any) {
    int width = path_width(answer);
    int is_open = 0;
    for (size_t index = 0; index < answer->row_count; index++) {
        const status_row *row = &answer->rows[index];
        if (!row->listed || row->section != section) {
            continue;
        }
        if (!is_open) {
            print_heading(heading, any);
            is_open = 1;
        }
        if (!all && print_as_one_of_many(answer, row)) {
            continue;
        }
        fputs("  ", stdout);
        int printed = print_plain(row->shown, strlen(row->shown));
        printf("%*s", printed < width ? width - printed + 2 : 2, "");
        print_findings(row, all);
        putchar('\n');
    }
}

static void print_clones(const status_answer *answer, int *any) {
    for (size_t group = 1; group <= answer->clone_group_count; group++) {
        if (group == 1) {
            print_heading("cloned more than once", any);
        }
        const char *separator = NULL;
        for (size_t index = 0; index < answer->row_count; index++) {
            const status_row *row = &answer->rows[index];
            if (row->clone_group != group) {
                continue;
            }
            if (separator == NULL) {
                fputs("  ", stdout);
                print_remote(row->repo->remote);
                fputs("  ", stdout);
            } else {
                fputs(separator, stdout);
            }
            print_name(row->shown);
            separator = ", ";
        }
        putchar('\n');
    }
}

static void print_fold(const status_fold_count *count, const char *name, const char **separator) {
    if (count->total == 0) {
        return;
    }
    printf("%s%zu %s", *separator, count->total, name);
    if (count->with_findings > 0) {
        printf(", %zu with something to say", count->with_findings);
    }
    *separator = "; ";
}

static void print_summary(const status_answer *answer, int any) {
    size_t folded = answer->quiet.total + answer->archived.total + answer->nested.total;
    int has_lines = folded + answer->not_read + answer->tag_only + answer->nothing + answer->never_fetched > 0 ||
                    answer->oldest_fetch != 0;
    if (any && has_lines) {
        putchar('\n');
    }
    if (folded > 0) {
        const char *separator = "";
        print_fold(&answer->quiet, "quiet", &separator);
        print_fold(&answer->archived, "archived", &separator);
        print_fold(&answer->nested, "nested", &separator);
        puts(" (--all lists them)");
    }
    if (answer->not_read > 0) {
        printf("%zu nested with no remote off this disk, not read (--all reads them)\n", answer->not_read);
    }
    if (answer->tag_only > 0) {
        printf("%zu %s commits only a tag reaches (--all lists them)\n", answer->tag_only,
               answer->tag_only == 1 ? "holds" : "hold");
    }
    if (answer->nothing > 0) {
        printf("%zu %s nothing to say\n", answer->nothing, answer->nothing == 1 ? "has" : "have");
    }
    time_t oldest = (time_t)answer->oldest_fetch;
    const struct tm *day = answer->oldest_fetch == 0 ? NULL : gmtime(&oldest);
    char text[16];
    const char *separator = "";
    if (day != NULL && strftime(text, sizeof text, "%Y-%m-%d", day) > 0) {
        printf("remotes as last fetched, the oldest %s", text);
        separator = "; ";
    }
    if (answer->never_fetched > 0) {
        printf("%s%zu with no fetch on record", separator, answer->never_fetched);
    }
    fputs(day != NULL || answer->never_fetched > 0 ? "\n" : "", stdout);
}

void status_print_text(const status_answer *answer, const char *root, int all) {
    if (answer->row_count == 0) {
        printf("no repos beneath ");
        print_name(root);
        putchar('\n');
        return;
    }
    int any = 0;
    print_section(answer, STATUS_ONLY_HERE, "work only on this disk", all, &any);
    print_section(answer, STATUS_OUT_OF_DATE, "out of date", all, &any);
    print_section(answer, STATUS_CANNOT_READ, "cannot be read", all, &any);
    print_section(answer, STATUS_FOR_INFORMATION, "for information", all, &any);
    print_clones(answer, &any);
    print_summary(answer, any);
}

/** JSON is UTF-8 whatever bytes a name on disk holds, so one that is not has each byte outside ASCII replaced. */
static int add_text(cJSON *object, const char *name, const char *text) {
    if (text == NULL) {
        return 1;
    }
    if (naula_json_is_valid_utf8((const uint8_t *)text, strlen(text))) {
        return cJSON_AddStringToObject(object, name, text) != NULL;
    }
    char *copy = naula_memory_duplicate_text(text);
    for (char *each = copy; each != NULL && *each != '\0'; each++) {
        *each = (unsigned char)*each < 0x80 ? *each : '?';
    }
    int added = copy != NULL && cJSON_AddStringToObject(object, name, copy) != NULL;
    naula_memory_release(copy);
    return added;
}

/** The url without the user and password it may carry. */
static int add_remote(cJSON *object, const char *url) {
    if (url == NULL) {
        return 1;
    }
    size_t length = 0;
    const char *scheme = strstr(url, "://");
    const char *name = status_remote_name(url, &length);
    char *shown = scheme == NULL ? naula_memory_duplicate_text(url)
                                 : cli_format("%.*s%s", (int)(scheme + 3 - url), url, name);
    int added = shown != NULL && add_text(object, "remote", shown);
    naula_memory_release(shown);
    return added;
}

static int add_number(cJSON *object, const char *name, size_t number) {
    return cJSON_AddNumberToObject(object, name, (double)number) != NULL;
}

/** The member a finding's text is written as; NULL where the code leaves it to another member. */
static const char *text_member(status_code code) {
    switch (code) {
        case STATUS_UNPUSHED:
        case STATUS_ALREADY_THERE:
        case STATUS_DIVERGED:
        case STATUS_BEHIND:
            return "branch";
        case STATUS_SUBMODULE_MOVED:
            return "submodule";
        case STATUS_IN_PROGRESS:
            return "operation";
        case STATUS_UNREADABLE:
            return "reason";
        default:
            return NULL;
    }
}

static int is_counted(status_code code) {
    return code == STATUS_UNPUSHED || code == STATUS_ALREADY_THERE || code == STATUS_CHANGED ||
           code == STATUS_UNTRACKED || code == STATUS_DELETED || code == STATUS_STASHED || code == STATUS_DIVERGED ||
           code == STATUS_SUBMODULE_MOVED || code == STATUS_TAG_ONLY;
}

static int add_clones(cJSON *object, const status_answer *answer, const status_row *row) {
    cJSON *also = cJSON_AddArrayToObject(object, "also");
    for (size_t index = 0; also != NULL && index < answer->row_count; index++) {
        const status_row *other = &answer->rows[index];
        if (other == row || other->clone_group != row->clone_group) {
            continue;
        }
        cJSON *path = cJSON_CreateString(other->shown);
        if (path == NULL || !cJSON_AddItemToArray(also, path)) {
            cJSON_Delete(path);
            return 0;
        }
    }
    return also != NULL;
}

static cJSON *finding_json(const status_answer *answer, const status_row *row, const status_finding *finding) {
    cJSON *object = cJSON_CreateObject();
    const char *member = text_member(finding->code);
    int has_behind = finding->code == STATUS_BEHIND || finding->code == STATUS_DIVERGED;
    int made = object != NULL && cJSON_AddStringToObject(object, "code", status_code_text(finding->code)) != NULL &&
               (!is_counted(finding->code) || add_number(object, "count", finding->count)) &&
               (!has_behind || add_number(object, "behind", finding->behind)) &&
               (member == NULL || add_text(object, member, finding->text)) &&
               add_text(object, "worktree", finding->worktree) &&
               (!finding->by_others || cJSON_AddBoolToObject(object, "byOthers", 1) != NULL) &&
               (finding->code != STATUS_CLONED_TWICE || add_clones(object, answer, row));
    if (!made) {
        cJSON_Delete(object);
        return NULL;
    }
    return object;
}

static const char *fold_text(status_fold fold) {
    static const char *const texts[] = {NULL, "nested", "archived", "quiet"};
    return texts[fold];
}

static cJSON *row_json(const status_answer *answer, const status_row *row) {
    cJSON *object = cJSON_CreateObject();
    int made = object != NULL && add_text(object, "path", row->shown) && add_remote(object, row->repo->remote) &&
               add_text(object, "folded", fold_text(row->repo->fold)) &&
               (row->repo->read || cJSON_AddBoolToObject(object, "read", 0) != NULL);
    cJSON *findings = made ? cJSON_AddArrayToObject(object, "findings") : NULL;
    made = findings != NULL;
    for (size_t index = 0; made && index < row->finding_count; index++) {
        cJSON *finding = finding_json(answer, row, &row->findings[index]);
        made = finding != NULL && cJSON_AddItemToArray(findings, finding);
        if (!made) {
            cJSON_Delete(finding);
        }
    }
    if (!made) {
        cJSON_Delete(object);
        return NULL;
    }
    return object;
}

naula_status status_print_json(const status_answer *answer, const char *root) {
    cJSON *object = cJSON_CreateObject();
    int made = object != NULL && add_text(object, "root", root) && cJSON_AddBoolToObject(object, "fetched", 0) != NULL &&
               cJSON_AddBoolToObject(object, "complete", 1) != NULL;
    cJSON *repos = made ? cJSON_AddArrayToObject(object, "repos") : NULL;
    made = repos != NULL;
    for (size_t index = 0; made && index < answer->row_count; index++) {
        cJSON *repo = row_json(answer, &answer->rows[index]);
        made = repo != NULL && cJSON_AddItemToArray(repos, repo);
        if (!made) {
            cJSON_Delete(repo);
        }
    }
    char *printed = made ? cJSON_PrintUnformatted(object) : NULL;
    cJSON_Delete(object);
    if (printed == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    puts(printed);
    cJSON_free(printed);
    return NAULA_OK;
}
