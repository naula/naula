#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "check_internal.h"
#include "cli.h"
#include "naula/memory.h"

#define FILE_SIZE_LIMIT (4u * 1024u * 1024u)
#define BINARY_PROBE 8000u

static const char *const build_extensions[] = {".gradle", ".kts", ".ps1", ".sh", ".yml", ".yaml", ".properties",
                                               ".cmake"};
static const char *const source_extensions[] = {".ts", ".tsx", ".mts", ".js", ".mjs", ".c", ".h",
                                                ".java", ".rs", ".lua", ".py"};
static const char *const record_folders[] = {"spec", "specs", "plan", "plans", "archive", "superpowers",
                                             "measurements", "sdd-records"};
static const char *const record_files[] = {"TASKS.md", "ECOSYSTEM.md", "TRAPS.md"};

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash == NULL ? path : slash + 1;
}

static int ends_with(const char *text, const char *ending) {
    size_t length = strlen(text);
    size_t ending_length = strlen(ending);
    return length >= ending_length && strcmp(text + length - ending_length, ending) == 0;
}

static int has_extension(const char *path, const char *const *extensions, size_t count) {
    for (size_t index = 0; index < count; index++) {
        if (ends_with(path, extensions[index])) {
            return 1;
        }
    }
    return 0;
}

static int is_build_file(const char *path) {
    const char *name = base_name(path);
    return has_extension(path, build_extensions, sizeof build_extensions / sizeof build_extensions[0]) ||
           strcmp(name, "CMakeLists.txt") == 0 || strcmp(name, "Makefile") == 0 || strcmp(name, "package.json") == 0 ||
           (strncmp(name, "tsconfig", 8) == 0 && ends_with(name, ".json"));
}

static int is_source_file(const char *path) {
    return has_extension(path, source_extensions, sizeof source_extensions / sizeof source_extensions[0]);
}

static int is_workflow(const char *path) {
    return strncmp(path, ".github/workflows/", 18) == 0;
}

/**
 * Whether a literal in the file executes: a build file, a workflow or source code. Prose never does, Markdown above all,
 * so it may name a repo by owner and name (spisor rev 336); repo.json names its own homes.
 */
static int executes_literals(const char *path) {
    return strcmp(path, "repo.json") != 0 && !ends_with(path, ".md") &&
           (is_build_file(path) || is_workflow(path) || is_source_file(path));
}

static int segment_is_record_folder(const char *segment, size_t length) {
    for (size_t index = 0; index < sizeof record_folders / sizeof record_folders[0]; index++) {
        const char *folder = record_folders[index];
        if (strlen(folder) == length) {
            size_t at = 0;
            while (at < length && tolower((unsigned char)segment[at]) == folder[at]) {
                at++;
            }
            if (at == length) {
                return 1;
            }
        }
    }
    return 0;
}

static int names_a_date(const char *path) {
    for (const char *at = path; *at != '\0'; at++) {
        int matches = 1;
        for (size_t offset = 0; offset < 10 && matches; offset++) {
            char letter = at[offset];
            matches = offset == 4 || offset == 7 ? letter == '-' : letter >= '0' && letter <= '9';
        }
        if (matches) {
            return 1;
        }
    }
    return 0;
}

/** A record keeps what was true when it was written, names included, so the literal rule never reads one. */
static int same_ignoring_case(const char *left, const char *right) {
    for (; *left != '\0' && *right != '\0'; left++, right++) {
        if (tolower((unsigned char)*left) != tolower((unsigned char)*right)) {
            return 0;
        }
    }
    return *left == *right;
}

/** workspace's RECORD_FILE (workspace/src/checks.ts), which matches ignoring case, folders and files alike. */
static int is_record(const char *path) {
    for (size_t index = 0; index < sizeof record_files / sizeof record_files[0]; index++) {
        if (same_ignoring_case(base_name(path), record_files[index])) {
            return 1;
        }
    }
    for (const char *segment = path; *segment != '\0';) {
        const char *end = strchr(segment, '/');
        if (end == NULL) {
            break;
        }
        if (segment_is_record_folder(segment, (size_t)(end - segment))) {
            return 1;
        }
        segment = end + 1;
    }
    return names_a_date(path);
}

static size_t depth_of(const char *path) {
    if (is_workflow(path)) {
        return 0;
    }
    size_t depth = 0;
    for (const char *at = path; *at != '\0'; at++) {
        depth += *at == '/';
    }
    return depth;
}

static int is_comment_line(const char *line, size_t length) {
    size_t at = 0;
    while (at < length && (line[at] == ' ' || line[at] == '\t')) {
        at++;
    }
    return at < length && (line[at] == '#' || line[at] == '*' || (line[at] == '/' && at + 1 < length &&
                                                                    (line[at + 1] == '/' || line[at + 1] == '*')));
}

static int is_word_or_dot(char letter) {
    return isalnum((unsigned char)letter) || letter == '_' || letter == '.';
}

static int is_separator(char letter) {
    return letter == '/' || letter == '\\';
}

/** How many `..` the run starting at `at` climbs, 0 when it is not a run of parent segments. */
static size_t climb_at(const char *line, size_t length, size_t at) {
    if (at > 0 && is_word_or_dot(line[at - 1])) {
        return 0;
    }
    size_t count = 0;
    size_t cursor = at;
    while (cursor + 1 < length && line[cursor] == '.' && line[cursor + 1] == '.') {
        count++;
        cursor += 2;
        if (cursor + 2 < length && is_separator(line[cursor]) && line[cursor + 1] == '.' && line[cursor + 2] == '.') {
            cursor++;
            continue;
        }
        break;
    }
    if (count == 0) {
        return 0;
    }
    char next = cursor < length ? line[cursor] : '\0';
    int ends = next == '\0' || is_separator(next) || next == '"' || next == '\'' || next == ' ' || next == '\t' ||
               next == ')';
    return ends ? count : 0;
}

static int has_root_parent(const char *line, size_t length) {
    static const char *const anchors[] = {"rootDir", "rootProject.projectDir"};
    for (size_t index = 0; index < 2; index++) {
        size_t anchor_length = strlen(anchors[index]);
        for (size_t at = 0; at + anchor_length <= length; at++) {
            if (memcmp(line + at, anchors[index], anchor_length) != 0) {
                continue;
            }
            size_t cursor = at + anchor_length;
            cursor += cursor < length && line[cursor] == '}';
            if ((cursor + 2 < length && is_separator(line[cursor]) && line[cursor + 1] == '.' && line[cursor + 2] == '.') ||
                (cursor + 7 <= length && memcmp(line + cursor, ".parent", 7) == 0)) {
                return 1;
            }
        }
    }
    return 0;
}

static int is_name_letter(char letter) {
    return isalnum((unsigned char)letter) || letter == '_';
}

/**
 * The variable a reference ending at `end` (exclusive) names, `${NAME}`, `$(NAME)` or `$NAME`, into `name`; 0 when the
 * text before `end` is no variable reference.
 */
static int variable_before(const char *line, size_t end, char *name, size_t capacity) {
    if (end == 0) {
        return 0;
    }
    size_t stop = end;
    size_t start = end;
    char closing = line[end - 1];
    if (closing == '}' || closing == ')') {
        char opening = closing == '}' ? '{' : '(';
        stop = end - 1;
        start = stop;
        while (start > 0 && line[start - 1] != opening) {
            start--;
        }
        if (start < 2 || line[start - 2] != '$') {
            return 0;
        }
    } else {
        while (start > 0 && is_name_letter(line[start - 1])) {
            start--;
        }
        if (start == stop || start == 0 || line[start - 1] != '$') {
            return 0;
        }
    }
    snprintf(name, capacity, "%.*s", (int)(stop - start), line + start);
    return 1;
}

static int is_one_of(const char *name, const char *const *names, size_t count) {
    for (size_t index = 0; index < count; index++) {
        if (strcmp(name, names[index]) == 0) {
            return 1;
        }
    }
    return 0;
}

/**
 * Whether the `..` run at `at` climbs out: after a variable naming the repo's root (`CMAKE_SOURCE_DIR`,
 * `PROJECT_SOURCE_DIR`) any climb does; after one naming the file's own folder it is judged as a relative path is;
 * after any other variable it is not judged, since the gate cannot know where that variable points.
 */
static int climbs_out_at(const char *line, size_t length, size_t at, size_t depth) {
    static const char *const roots[] = {"CMAKE_SOURCE_DIR", "PROJECT_SOURCE_DIR"};
    static const char *const here[] = {"CMAKE_CURRENT_SOURCE_DIR", "CMAKE_CURRENT_LIST_DIR"};
    size_t count = climb_at(line, length, at);
    if (count == 0) {
        return 0;
    }
    char name[128];
    if (at > 0 && is_separator(line[at - 1]) && variable_before(line, at - 1, name, sizeof name)) {
        if (is_one_of(name, roots, sizeof roots / sizeof roots[0])) {
            return 1;
        }
        if (!is_one_of(name, here, sizeof here / sizeof here[0])) {
            return 0;
        }
    }
    return count > depth;
}

static int build_line_climbs(const char *line, size_t length, size_t depth) {
    if (is_comment_line(line, length)) {
        return 0;
    }
    if (has_root_parent(line, length)) {
        return 1;
    }
    for (size_t at = 0; at < length; at++) {
        if (line[at] == '.' && climbs_out_at(line, length, at, depth)) {
            return 1;
        }
    }
    return 0;
}

static int source_line_climbs(const char *line, size_t length, size_t depth) {
    static const char opening[] = "new URL(";
    for (size_t at = 0; at + sizeof opening < length; at++) {
        if (memcmp(line + at, opening, sizeof opening - 1) != 0) {
            continue;
        }
        size_t cursor = at + sizeof opening - 1;
        char quote = line[cursor];
        if (quote != '"' && quote != '\'' && quote != '`') {
            continue;
        }
        size_t count = 0;
        cursor++;
        while (cursor + 2 < length && line[cursor] == '.' && line[cursor + 1] == '.' && line[cursor + 2] == '/') {
            count++;
            cursor += 3;
        }
        if (count > depth) {
            return 1;
        }
    }
    return 0;
}

static int is_held_name(const char *name, size_t length, const char *const *names, size_t name_count) {
    for (size_t index = 0; index < name_count; index++) {
        if (strlen(names[index]) != length) {
            continue;
        }
        size_t same = 0;
        while (same < length && tolower((unsigned char)names[index][same]) == tolower((unsigned char)name[same])) {
            same++;
        }
        if (same == length) {
            return 1;
        }
    }
    return 0;
}

static int is_host_letter(char letter) {
    return isalnum((unsigned char)letter) || letter == '.' || letter == '-';
}

/**
 * Whether the `/` just before `at` ends a host, so what follows is a URL's owner and name: a dotted host after
 * `://`, or a dotted host standing as its own word, as `github.com/` is and `include/` is not.
 */
static int follows_a_host(const char *text, size_t at) {
    size_t end = at - 1;
    size_t start = end;
    int dotted = 0;
    while (start > 0 && is_host_letter(text[start - 1])) {
        start--;
        dotted |= text[start] == '.';
    }
    if (start == end || !dotted) {
        return 0;
    }
    if (start >= 3 && memcmp(text + start - 3, "://", 3) == 0) {
        return 1;
    }
    return start == 0 || !is_separator(text[start - 1]);
}

/**
 * `account/name` at `at`, where `name` is one of `names`, the repos the account's org holds, with no `/` on either side
 * but one that ends a host: `.../account/name` and `account/name/...` are paths through a folder, while
 * `github.com/account/name` is a URL's owner and name, `.git` dropped. `@account/name` is a package scope, a
 * compiler-facing coordinate (spec 3.1), never a literal; a name no repo has is a file or a folder.
 */
static int matches_account(const char *text, size_t length, size_t at, const char *account, size_t *end,
                           const char *const *names, size_t name_count) {
    size_t account_length = strlen(account);
    if (at + account_length + 1 >= length ||
        (at > 0 && (is_word_or_dot(text[at - 1]) || text[at - 1] == '-' || text[at - 1] == '@' ||
                    (is_separator(text[at - 1]) && !follows_a_host(text, at))))) {
        return 0;
    }
    for (size_t index = 0; index < account_length; index++) {
        if (tolower((unsigned char)text[at + index]) != tolower((unsigned char)account[index])) {
            return 0;
        }
    }
    size_t cursor = at + account_length;
    if (text[cursor] != '/') {
        return 0;
    }
    size_t name_start = ++cursor;
    while (cursor < length && (is_word_or_dot(text[cursor]) || text[cursor] == '-')) {
        cursor++;
    }
    int continues = cursor < length && text[cursor] == '/';
    while (cursor > name_start && text[cursor - 1] == '.') {
        cursor--;
    }
    if (cursor - name_start > 4 && memcmp(text + cursor - 4, ".git", 4) == 0) {
        cursor -= 4;
    }
    *end = cursor;
    return cursor > name_start && isalnum((unsigned char)text[name_start]) && !continues &&
           is_held_name(text + name_start, cursor - name_start, names, name_count);
}

/** The first `account/name` in the line, its text copied out; NULL when the line names none. */
static char *literal_in(const char *line, size_t length, const char *const *accounts, size_t account_count,
                        const char *const *names, size_t name_count) {
    for (size_t at = 0; at < length; at++) {
        for (size_t index = 0; index < account_count; index++) {
            size_t end = 0;
            if (matches_account(line, length, at, accounts[index], &end, names, name_count)) {
                return cli_format("%.*s", (int)(end - at), line + at);
            }
        }
    }
    return NULL;
}

/** A step's `uses:` key, as `uses:` or `- uses:` after the indentation; `uses:` anywhere else in a line is not one. */
static int is_uses_line(const char *line, size_t length) {
    size_t at = 0;
    while (at < length && (line[at] == ' ' || line[at] == '\t')) {
        at++;
    }
    if (at < length && line[at] == '-') {
        at++;
        while (at < length && (line[at] == ' ' || line[at] == '\t')) {
            at++;
        }
    }
    return at + 5 <= length && memcmp(line + at, "uses:", 5) == 0;
}

typedef struct file_scan {
    const char *path;
    int climbs;
    int source;
    size_t depth;
    int literals;
    const char *const *accounts;
    size_t account_count;
    const char *const *names;
    size_t name_count;
    check_findings *findings;
} file_scan;

static void scan_line(file_scan *scan, const char *line, size_t length, size_t number) {
    int climbs = scan->source ? source_line_climbs(line, length, scan->depth) : build_line_climbs(line, length, scan->depth);
    if (scan->climbs && climbs) {
        check_add(scan->findings, CHECK_ERROR, "climbs-out", "reach other repos through siblings/, never by a relative path",
                  "%s:%zu climbs out of the repo", scan->path, number);
        scan->climbs = 0;
    }
    if (scan->literals && !(is_workflow(scan->path) && is_uses_line(line, length))) {
        char *literal = literal_in(line, length, scan->accounts, scan->account_count, scan->names, scan->name_count);
        if (literal != NULL) {
            check_add(scan->findings, CHECK_ERROR, "owner-repo-literal",
                      "name the repo by its id in repo.json, never by owner and name",
                      "%s:%zu names %s, a literal owner and name of ours", scan->path, number, literal);
            scan->literals = 0;
        }
        naula_memory_release(literal);
    }
}

static int is_binary(const uint8_t *bytes, size_t length) {
    return memchr(bytes, '\0', length < BINARY_PROBE ? length : BINARY_PROBE) != NULL;
}

static naula_status scan_file(const char *repository, file_scan *scan) {
    char *path = cli_join(repository, scan->path);
    if (path == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_refusal ignored = cli_fresh_refusal();
    naula_status status = cli_read_file(path, &bytes, &length, &ignored);
    naula_memory_release(path);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (status != NAULA_OK || length > FILE_SIZE_LIMIT || is_binary(bytes, length)) {
        naula_memory_release(bytes);
        return NAULA_OK;
    }
    const char *text = (const char *)bytes;
    size_t number = 1;
    for (size_t start = 0; start < length && (scan->climbs || scan->literals); number++) {
        const char *end = memchr(text + start, '\n', length - start);
        size_t line_length = end == NULL ? length - start : (size_t)(end - (text + start));
        size_t trimmed = line_length > 0 && text[start + line_length - 1] == '\r' ? line_length - 1 : line_length;
        scan_line(scan, text + start, trimmed, number);
        start += line_length + 1;
    }
    naula_memory_release(bytes);
    return NAULA_OK;
}

naula_status check_tracked_files(const char *repository, const char *const *accounts, size_t account_count,
                                 size_t product_start, const char *const *names, size_t name_count, check_findings *findings,
                                 naula_refusal *refusal) {
    const char *arguments[] = {"ls-files", "-z", NULL};
    naula_run_result result;
    naula_status status = cli_git(repository, arguments, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    for (size_t start = 0; status == NAULA_OK && start < result.output_length;) {
        const char *path = result.output + start;
        size_t length = strlen(path);
        file_scan scan;
        memset(&scan, 0, sizeof scan);
        scan.path = path;
        scan.source = is_source_file(path);
        scan.climbs = is_build_file(path) || scan.source;
        scan.depth = depth_of(path);
        scan.account_count = is_workflow(path) ? account_count : product_start;
        scan.literals = scan.account_count > 0 && name_count > 0 && executes_literals(path) && !is_record(path);
        scan.accounts = accounts;
        scan.names = names;
        scan.name_count = name_count;
        scan.findings = findings;
        if (scan.climbs || scan.literals) {
            status = scan_file(repository, &scan);
        }
        start += length + 1;
    }
    naula_run_result_release(&result);
    return status;
}
