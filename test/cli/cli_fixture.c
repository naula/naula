#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "cli_fixture.h"
#include "disk.h"
#include "naula/json.h"
#include "naula/memory.h"

#ifndef NAULA_PROGRAM
#error "NAULA_PROGRAM names the test build of the naula program"
#endif
#ifndef NAULA_CMAKE
#error "NAULA_CMAKE names cmake, which removes a case's folder"
#endif

test_case here;
size_t case_number;

int fixture_check_failures(void) {
    return check_failures;
}

void path_in(char *out, const char *relative) {
    snprintf(out, 1024, "%s/%s", here.folder, relative);
}

int run_in(const char *directory, const char *const *arguments, const char *const *environment,
                  naula_run_result *result) {
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    if (naula_run(arguments, directory, environment, result, &refusal) != NAULA_OK) {
        fprintf(stderr, "cannot run %s: %s: %s\n", arguments[0], refusal.code, refusal.detail);
        check_failures++;
        return 0;
    }
    return 1;
}

void git(const char *directory, const char *first, ...) {
    const char *arguments[24] = {"git", first};
    size_t count = 2;
    va_list more;
    va_start(more, first);
    for (const char *each = va_arg(more, const char *); each != NULL && count < 23; each = va_arg(more, const char *)) {
        arguments[count++] = each;
    }
    va_end(more);
    arguments[count] = NULL;
    char author_date[64];
    char committer_date[64];
    here.clock += 60;
    snprintf(author_date, sizeof author_date, "GIT_AUTHOR_DATE=%u +0000", 1700000000u + here.clock);
    snprintf(committer_date, sizeof committer_date, "GIT_COMMITTER_DATE=%u +0000", 1700000000u + here.clock);
    const char *environment[] = {author_date, committer_date, "GIT_AUTHOR_NAME=Fixture",
                                 "GIT_AUTHOR_EMAIL=fixture@example.invalid", "GIT_COMMITTER_NAME=Fixture",
                                 "GIT_COMMITTER_EMAIL=fixture@example.invalid", FIXTURE_GIT_CEILING, NULL};
    naula_run_result result;
    if (run_in(directory, arguments, environment, &result) && result.exit_code != 0) {
        fprintf(stderr, "git %s in %s exited %d: %s\n", first, directory == NULL ? "." : directory, result.exit_code,
                result.error);
        check_failures++;
    }
    naula_run_result_release(&result);
}

void revision(const char *repository, const char *name, char hex[65]) {
    const char *arguments[] = {"git", "rev-parse", name, NULL};
    naula_run_result result;
    hex[0] = '\0';
    if (run_in(repository, arguments, NULL, &result) && result.exit_code == 0) {
        snprintf(hex, 65, "%.*s", (int)strcspn(result.output, "\r\n"), result.output);
    }
    naula_run_result_release(&result);
}

void root_commit(const char *repository, char hex[65]) {
    const char *arguments[] = {"git", "rev-list", "--first-parent", "--max-parents=0", "HEAD", NULL};
    naula_run_result result;
    hex[0] = '\0';
    if (run_in(repository, arguments, NULL, &result) && result.exit_code == 0) {
        snprintf(hex, 65, "%.*s", (int)strcspn(result.output, "\r\n"), result.output);
    }
    naula_run_result_release(&result);
}

static void put_text(const char *path, const char *mode, const char *text) {
    FILE *file = fopen(path, mode);
    CHECK(file != NULL);
    if (file != NULL) {
        fputs(text, file);
        fclose(file);
    }
}

void write_text(const char *path, const char *text) {
    char folder[1024];
    snprintf(folder, sizeof folder, "%s", path);
    char *slash = strrchr(folder, '/');
    if (slash != NULL) {
        *slash = '\0';
        make_folder(folder);
    }
    put_text(path, "wb", text);
}

int exists(const char *path) {
    disk_kind kind = DISK_MISSING;
    unsigned long error = 0;
    return disk_kind_of(path, &kind, &error) == NAULA_OK && kind != DISK_MISSING;
}

int is_link(const char *path) {
    disk_kind kind = DISK_MISSING;
    unsigned long error = 0;
    return disk_kind_of(path, &kind, &error) == NAULA_OK && kind == DISK_LINK;
}

/** Each case works in `<scratch>/c<n>`: a short folder, since git paths inside nested checkouts near MAX_PATH. */
void start_case(void) {
    memset(&here, 0, sizeof here);
    snprintf(here.folder, sizeof here.folder, "%s/c%zu", NAULA_TEST_SCRATCH, case_number);
    remove_folder(here.folder);
    make_folder(here.folder);
}

/** A repo at `<case>/<folder>` on branch main, committed once with every file `files` names, NULL-terminated pairs. */
void make_repo(const char *folder, const char *const *files) {
    char path[1024];
    char config[1100];
    path_in(path, folder);
    git(NULL, "init", "--quiet", "-b", "main", path, NULL);
    snprintf(config, sizeof config, "%s/.git/config", path);
    put_text(config, "ab", "[uploadpack]\n\tallowFilter = true\n");
    for (size_t index = 0; files != NULL && files[index] != NULL; index += 2) {
        char file[1024];
        snprintf(file, sizeof file, "%s/%s", path, files[index]);
        write_text(file, files[index + 1]);
    }
    git(path, "add", "-A", NULL);
    git(path, "commit", "--quiet", "-m", "first", NULL);
}

void commit_file(const char *folder, const char *name, const char *text) {
    char path[1024];
    char file[1024];
    path_in(path, folder);
    snprintf(file, sizeof file, "%s/%s", path, name);
    write_text(file, text);
    git(path, "add", "-A", NULL);
    git(path, "commit", "--quiet", "-m", name, NULL);
}

void serve(unsigned number, const char *account, const char *name, const char *folder, const char *topics) {
    forge_repo *repo = &here.repos[here.repo_count++];
    repo->number = number;
    snprintf(repo->account, sizeof repo->account, "%s", account);
    snprintf(repo->name, sizeof repo->name, "%s", name);
    path_in(repo->path, folder);
    snprintf(repo->topics, sizeof repo->topics, "%s", topics == NULL ? "" : topics);
}

void set_role(const char *account, const char *role) {
    size_t index = 0;
    while (index < here.role_count && strcmp(here.roles[index].account, account) != 0) {
        index++;
    }
    if (index == sizeof here.roles / sizeof here.roles[0]) {
        fprintf(stderr, "no room for the role of %s\n", account);
        check_failures++;
        return;
    }
    here.role_count += index == here.role_count;
    snprintf(here.roles[index].account, sizeof here.roles[index].account, "%s", account);
    snprintf(here.roles[index].role, sizeof here.roles[index].role, "%s", role);
}

void write_forge(void) {
    static char text[TEXT_SIZE * 4 + FORGE_LIMIT * CHECKS_SIZE];
    size_t length = (size_t)snprintf(text, sizeof text, "{\"repos\":[");
    for (size_t index = 0; index < here.repo_count; index++) {
        const forge_repo *repo = &here.repos[index];
        length += (size_t)snprintf(text + length, sizeof text - length,
                                   "%s{\"number\":%u,\"account\":\"%s\",\"name\":\"%s\",\"path\":\"%s\",\"archived\":%s,"
                                   "\"timed_out\":%s,\"gone\":%s,\"forbidden\":%s,\"contents_forbidden\":%s,\"refuse_rename\":%s,\"topics_shown_for_reads\":%u,"
                                   "\"fork_parent\":%u,\"private\":%s,\"refuse_transfer\":%s,\"topics\":[%s],"
                                   "%s\"description\":null,\"language\":null,\"fork\":%s,\"size\":1,\"checks_forbidden\":%s,\"refuse_rerun\":%s,\"checks\":%s%s%s%s}",
                                   index == 0 ? "" : ",", repo->number, repo->account, repo->name, repo->path,
                                   repo->archived ? "true" : "false", repo->timed_out ? "true" : "false",
                                   repo->gone ? "true" : "false", repo->forbidden ? "true" : "false",
                                   repo->contents_forbidden ? "true" : "false", repo->refuse_rename ? "true" : "false",
                                   repo->topics_shown_for_reads, repo->fork_parent,
                                   repo->is_private ? "true" : "false", repo->refuse_transfer ? "true" : "false",
                                   repo->topics, repo->facts, repo->fork_parent != 0 ? "true" : "false",
                                   repo->checks_forbidden ? "true" : "false",
                                   repo->refuse_rerun ? "true" : "false",
                                   repo->checks[0] == '\0' ? "{}" : repo->checks,
                                   repo->address[0] == '\0' ? "" : ",\"address\":\"", repo->address,
                                   repo->address[0] == '\0' ? "" : "\"");
    }
    length += (size_t)snprintf(text + length, sizeof text - length, "],\"addresses\":{");
    for (size_t index = 0; index < here.address_count; index++) {
        length += (size_t)snprintf(text + length, sizeof text - length, "%s\"%s\":\"%s\"", index == 0 ? "" : ",",
                                   here.addresses[index].address, here.addresses[index].path);
    }
    length += (size_t)snprintf(text + length, sizeof text - length, "},\"accounts\":[");
    for (size_t index = 0; index < here.role_count; index++) {
        length += (size_t)snprintf(text + length, sizeof text - length, "%s{\"account\":\"%s\",\"role\":\"%s\"}",
                                   index == 0 ? "" : ",", here.roles[index].account, here.roles[index].role);
    }
    snprintf(text + length, sizeof text - length, "],\"log\":%s}", here.log[0] == '\0' ? "[]" : here.log);
    char path[1024];
    path_in(path, "forge.json");
    write_text(path, text);
}

forge_repo *find_served(unsigned number) {
    for (size_t index = 0; index < here.repo_count; index++) {
        if (here.repos[index].number == number) {
            return &here.repos[index];
        }
    }
    return NULL;
}

/** The served repo of that number; a case naming one the forge lacks fails, and gets a blank repo to read. */
forge_repo *served(unsigned number) {
    static forge_repo nowhere;
    forge_repo *found = find_served(number);
    if (found == NULL) {
        fprintf(stderr, "the forge serves no repo %u\n", number);
        check_failures++;
        memset(&nowhere, 0, sizeof nowhere);
        return &nowhere;
    }
    return found;
}

/** Takes back what the program wrote into the forge, its log and every repo it created, renamed or moved. */
void read_forge(void) {
    char path[1100];
    snprintf(path, sizeof path, "%s/forge.json", here.folder);
    uint8_t *bytes = NULL;
    size_t length = 0;
    unsigned long error = 0;
    cJSON *json = NULL;
    const char *reason = NULL;
    if (disk_file_read(path, &bytes, &length, &error) != NAULA_OK ||
        naula_json_parse(bytes, length, &json, &reason) != NAULA_OK) {
        naula_memory_release(bytes);
        return;
    }
    const cJSON *repo = NULL;
    cJSON_ArrayForEach(repo, cJSON_GetObjectItemCaseSensitive(json, "repos")) {
        unsigned number = (unsigned)cJSON_GetObjectItemCaseSensitive(repo, "number")->valuedouble;
        forge_repo *known = find_served(number);
        if (known == NULL && here.repo_count < FORGE_LIMIT) {
            known = &here.repos[here.repo_count++];
            memset(known, 0, sizeof *known);
            known->number = number;
            snprintf(known->path, sizeof known->path, "%s",
                     cJSON_GetObjectItemCaseSensitive(repo, "path")->valuestring);
        }
        if (known == NULL) {
            continue;
        }
        snprintf(known->account, sizeof known->account, "%s",
                 cJSON_GetObjectItemCaseSensitive(repo, "account")->valuestring);
        snprintf(known->name, sizeof known->name, "%s", cJSON_GetObjectItemCaseSensitive(repo, "name")->valuestring);
        known->archived = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(repo, "archived"));
        known->is_private = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(repo, "private"));
        const cJSON *topics = cJSON_GetObjectItemCaseSensitive(repo, "topics");
        char *text = topics == NULL ? NULL : cJSON_PrintUnformatted(topics);
        if (text != NULL && strlen(text) >= 2) {
            snprintf(known->topics, sizeof known->topics, "%.*s", (int)strlen(text) - 2, text + 1);
        }
        cJSON_free(text);
    }
    char *log = cJSON_PrintUnformatted(cJSON_GetObjectItemCaseSensitive(json, "log"));
    snprintf(here.log, sizeof here.log, "%s", log == NULL ? "" : log);
    cJSON_free(log);
    cJSON_Delete(json);
    naula_memory_release(bytes);
}

size_t log_holds(const char *entry) {
    char quoted[300];
    snprintf(quoted, sizeof quoted, "\"%s\"", entry);
    size_t count = 0;
    for (const char *at = strstr(here.log, quoted); at != NULL; at = strstr(at + 1, quoted)) {
        count++;
    }
    return count;
}

/** Whether one of the case's own variables sets the variable `entry` (`NAME=value`) names, so it takes its place. */
static int names_variable(const char **entries, const char *entry) {
    size_t length = strcspn(entry, "=");
    for (size_t index = 0; index < CASE_VARIABLES && entries[index] != NULL; index++) {
        if (strncmp(entries[index], entry, length) == 0 && entries[index][length] == '=') {
            return 1;
        }
    }
    return 0;
}

static int asks_first(const char *command) {
    static const char *const asking[] = {"sync", "hold", "release", "clone", "organize"};
    for (size_t index = 0; index < sizeof asking / sizeof asking[0]; index++) {
        if (strcmp(command, asking[index]) == 0) {
            return !names_variable(here.environment, "NAULA_TEST_ANSWER=");
        }
    }
    return 0;
}

int naula(const char *first, ...) {
    const char *arguments[25] = {NAULA_PROGRAM, first};
    size_t count = 2;
    int needs_yes = asks_first(first);
    va_list more;
    va_start(more, first);
    for (const char *each = va_arg(more, const char *); each != NULL && count < 23; each = va_arg(more, const char *)) {
        arguments[count++] = each;
        needs_yes = needs_yes && strcmp(each, "--dry-run") != 0;
    }
    va_end(more);
    if (needs_yes) {
        arguments[count++] = "--yes";
    }
    arguments[count] = NULL;
    return run_program(arguments);
}

int init_and_sync(const char *root, const char *home) {
    int made = naula("init", root, home, NULL);
    return made == 0 ? naula("sync", "--root", root, NULL) : made;
}

/** The answer stays in `here.last` until the next run. */
int run_program(const char *const *arguments) {
    write_forge();
    char forge[1100];
    char cache[1100];
    char banks[1100];
    char secrets[1100];
    snprintf(forge, sizeof forge, "NAULA_TEST_FORGE=%s/forge.json", here.folder);
    snprintf(cache, sizeof cache, "NAULA_CACHE=%s/cache", here.folder);
    snprintf(banks, sizeof banks, "NAULA_MEMORY_BANKS=%s/banks", here.folder);
    snprintf(secrets, sizeof secrets, "NAULA_SECRETS=%s/secrets", here.folder);
    const char *environment[CASE_VARIABLES + 7] = {NULL};
    size_t entry_count = 0;
    for (size_t index = 0; index < CASE_VARIABLES && here.environment[index] != NULL; index++) {
        environment[entry_count++] = here.environment[index];
    }
    const char *defaults[] = {forge, cache, banks, secrets, FIXTURE_CREDENTIAL};
    for (size_t index = 0; index < sizeof defaults / sizeof defaults[0]; index++) {
        if (!names_variable(here.environment, defaults[index])) {
            environment[entry_count++] = defaults[index];
        }
    }
    if (here.fetches_alone) {
        environment[entry_count++] = "NAULA_TEST_FETCH_ALONE=1";
    }
    environment[entry_count] = NULL;
    naula_run_result_release(&here.last);
    if (!run_in(NULL, arguments, environment, &here.last)) {
        return -1;
    }
    read_forge();
    return here.last.exit_code;
}

void expect_exit(int code, int expected, const char *label) {
    if (code != expected) {
        fprintf(stderr, "%s: naula exited %d, expected %d\nstdout:\n%s\nstderr:\n%s\n", label, code, expected,
                here.last.output == NULL ? "" : here.last.output, here.last.error == NULL ? "" : here.last.error);
        check_failures++;
    }
}

void expect_output(const char *text, int wanted, const char *label) {
    int found = (here.last.output != NULL && strstr(here.last.output, text) != NULL) ||
                (here.last.error != NULL && strstr(here.last.error, text) != NULL);
    if (found != wanted) {
        fprintf(stderr, "%s: the output %s \"%s\"\nstdout:\n%s\nstderr:\n%s\n", label, wanted ? "lacks" : "holds", text,
                here.last.output == NULL ? "" : here.last.output, here.last.error == NULL ? "" : here.last.error);
        check_failures++;
    }
}

void app_file(char *out, const char *name, const char *account, const char *extra) {
    snprintf(out, TEXT_SIZE,
             "{\"format\":4,\"name\":\"%s\",\"importName\":\"%s\",\"homes\":[{\"provider\":\"forge\",\"account\":\"%s\"}]%s}\n",
             name, name, account, extra == NULL ? "" : extra);
}

/** The orgs every layout case starts from: alpha the top with docs and a tool, beta beside it, gamma held by none. */
void make_orgs(char alpha_root[65], char beta_app_root[65], char gamma_root[65]) {
    const char *alpha_docs[] = {
        "repo.json",
        "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],"
        "\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],\"rules\":\"RULES.md\","
        "\"projects\":{\"tools\":\"Programs.\"}}}\n",
        "RULES.md", "alpha rules\n", NULL};
    make_repo("alpha-docs", alpha_docs);
    char path[1024];
    path_in(path, "alpha-docs");
    root_commit(path, alpha_root);
    char tool[TEXT_SIZE];
    app_file(tool, "tool", "alpha", ",\"topics\":[\"tools\"]");
    const char *tool_files[] = {"repo.json", tool, NULL};
    make_repo("alpha-tool", tool_files);
    char beta_docs[TEXT_SIZE];
    snprintf(beta_docs, sizeof beta_docs,
             "{\"format\":4,\"name\":\"docs\",\"importName\":\"docs\",\"homes\":[{\"provider\":\"forge\",\"account\":"
             "\"beta\"}],\"org\":{\"name\":\"beta\",\"parent\":{\"id\":\"git:%s\",\"at\":[" AT("101") "]},"
             "\"accounts\":[{\"provider\":\"forge\",\"account\":\"beta\"}],\"rules\":\"RULES.md\"}}\n",
             alpha_root);
    const char *beta_docs_files[] = {"repo.json", beta_docs, "RULES.md", "beta rules\n", NULL};
    make_repo("beta-docs", beta_docs_files);
    char app[TEXT_SIZE];
    app_file(app, "app", "beta", NULL);
    const char *app_files[] = {"repo.json", app, NULL};
    make_repo("beta-app", app_files);
    path_in(path, "beta-app");
    root_commit(path, beta_app_root);
    char thing[TEXT_SIZE];
    app_file(thing, "thing", "gamma", NULL);
    const char *thing_files[] = {"repo.json", thing, NULL};
    make_repo("gamma-thing", thing_files);
    path_in(path, "gamma-thing");
    root_commit(path, gamma_root);
    serve(101, "alpha", "docs", "alpha-docs", NULL);
    serve(102, "alpha", "tool", "alpha-tool", NULL);
    serve(201, "beta", "docs", "beta-docs", NULL);
    serve(202, "beta", "app", "beta-app", NULL);
    serve(301, "gamma", "thing", "gamma-thing", NULL);
}

void init_root(char *root) {
    path_in(root, "root");
    expect_exit(init_and_sync(root, "forge:101"), 0, "init");
}

void set_folder_rules(const char *root, const char *rules) {
    char path[1100];
    static char text[TEXT_SIZE * 2];
    snprintf(path, sizeof path, "%s/.naula.json", root);
    read_text(path, text, sizeof text);
    cJSON *file = cJSON_Parse(text);
    snprintf(text, sizeof text, "[%s]", rules);
    cJSON *folders = cJSON_Parse(text);
    CHECK(file != NULL && folders != NULL);
    cJSON_DeleteItemFromObjectCaseSensitive(file, "folders");
    cJSON_AddItemToObject(file, "folders", folders);
    char *written = cJSON_Print(file);
    write_text(path, written);
    cJSON_free(written);
    cJSON_Delete(file);
}

void expect_path(const char *root, const char *relative, int wanted_link, const char *label) {
    char path[1100];
    snprintf(path, sizeof path, "%s/%s", root, relative);
    if (!exists(path) || (wanted_link && !is_link(path))) {
        fprintf(stderr, "%s: %s is %s\n", label, path, exists(path) ? "not a link" : "missing");
        check_failures++;
    }
}

void expect_absent(const char *root, const char *relative, const char *label) {
    char path[1100];
    snprintf(path, sizeof path, "%s/%s", root, relative);
    if (exists(path)) {
        fprintf(stderr, "%s: %s is still there\n", label, path);
        check_failures++;
    }
}

void checkout_of(const char *hex, char *relative, const char *org) {
    snprintf(relative, 128, "%s%srepos/%.12s", org == NULL ? "" : org, org == NULL ? "" : "/", hex);
}

/** @implNote Most often there is nothing yet, and a program started to find that out is most of what a short case costs. */
void remove_folder(const char *path) {
    if (!exists(path)) {
        return;
    }
    const char *remove[] = {NAULA_CMAKE, "-E", "remove_directory", path, NULL};
    naula_run_result result;
    if (run_in(NULL, remove, NULL, &result)) {
        naula_run_result_release(&result);
    }
}

void make_folder(const char *path) {
    if (exists(path)) {
        return;
    }
    const char *make[] = {NAULA_CMAKE, "-E", "make_directory", path, NULL};
    naula_run_result result;
    if (run_in(NULL, make, NULL, &result)) {
        naula_run_result_release(&result);
    }
}

void bare_clone(const char *from, const char *to) {
    char source[1024];
    char target[1024];
    path_in(source, from);
    path_in(target, to);
    git(NULL, "clone", "--quiet", "--bare", "-c", "uploadpack.allowFilter=true", source, target, NULL);
}

/** The url the test forge serves a fixture folder at, which a clone of it must carry to be recognised as that home. */
void forge_url(const char *folder, char *url) {
    char path[1024];
    path_in(path, folder);
    snprintf(url, 1100, "file://%s%s", path[0] == '/' ? "" : "/", path);
}

void read_text(const char *path, char *out, size_t capacity) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    unsigned long error = 0;
    out[0] = '\0';
    if (disk_file_read(path, &bytes, &length, &error) == NAULA_OK) {
        snprintf(out, capacity, "%.*s", (int)length, (const char *)bytes);
    }
    naula_memory_release(bytes);
}

void expect_text(const char *text, const char *wanted, int present, const char *label) {
    if ((strstr(text, wanted) != NULL) != present) {
        fprintf(stderr, "%s: the text %s \"%s\":\n%s\n", label, present ? "lacks" : "holds", wanted, text);
        check_failures++;
    }
}

void homes_file(char *out, const char *name, const char *first, const char *second, const char *extra) {
    char homes[256];
    snprintf(homes, sizeof homes, "{\"provider\":\"forge\",\"account\":\"%s\"}", first);
    if (second != NULL) {
        size_t length = strlen(homes);
        snprintf(homes + length, sizeof homes - length, ",{\"provider\":\"forge\",\"account\":\"%s\"}", second);
    }
    snprintf(out, TEXT_SIZE, "{\"format\":4,\"name\":\"%s\",\"importName\":\"%s\",\"homes\":[%s]%s}\n", name, name,
             homes, extra == NULL ? "" : extra);
}

void make_alpha_docs(const char *mirror_account) {
    char file[TEXT_SIZE];
    homes_file(file, "docs", "alpha", mirror_account,
               ",\"org\":{\"name\":\"alpha\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"alpha\"}],"
               "\"rules\":\"RULES.md\",\"projects\":{\"tools\":\"Programs.\"}}");
    const char *files[] = {"repo.json", file, "RULES.md", "alpha rules\n", NULL};
    make_repo("alpha-docs", files);
    serve(101, "alpha", "docs", "alpha-docs", NULL);
    if (mirror_account != NULL) {
        bare_clone("alpha-docs", "alpha-docs-mirror.git");
        serve(111, mirror_account, "docs", "alpha-docs-mirror.git", NULL);
    }
}

void expect_same_branch(const char *left, const char *right, int same, const char *label) {
    char one[65];
    char other[65];
    revision(left, "refs/heads/main", one);
    revision(right, "refs/heads/main", other);
    if ((strcmp(one, other) == 0) != same) {
        fprintf(stderr, "%s: main is %s and %s\n", label, one, other);
        check_failures++;
    }
}

void configure_git(const char *text) {
    static char home[1100];
    static char profile[1100];
    char path[1024];
    path_in(path, "home/.gitconfig");
    write_text(path, text);
    path_in(path, "home");
    snprintf(home, sizeof home, "HOME=%s", path);
    snprintf(profile, sizeof profile, "USERPROFILE=%s", path);
    here.environment[0] = home;
    here.environment[1] = profile;
}
