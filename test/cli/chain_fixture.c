#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "chain_fixture.h"

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "naula/memory.h"

int chain_fixture_check_failures(void) {
    return check_failures;
}

void folder_of(const char *name, char *path) {
    char relative[256];
    snprintf(relative, sizeof relative, "forge/%s", name);
    path_in(path, relative);
}

void tip_of(const char *name, char tip[65]) {
    char path[1024];
    folder_of(name, path);
    revision(path, "HEAD", tip);
}

void clone_into_root(const char *name, const char *folder) {
    char relative[256];
    char url[1100];
    char path[1100];
    char below[300];
    snprintf(relative, sizeof relative, "forge/%s", name);
    snprintf(below, sizeof below, "root/%s", folder);
    forge_url(relative, url);
    path_in(path, below);
    git(NULL, "clone", "--quiet", url, path, NULL);
}

void publish_with(unsigned number, const char *name, const char *extra, const char *workflow, const char *checks) {
    char file[TEXT_SIZE];
    char relative[256];
    char folder[256];
    app_file(file, name, "org", extra);
    const char *files[] = {"repo.json", file, workflow == NULL ? NULL : WORKFLOW, workflow, NULL};
    snprintf(relative, sizeof relative, "forge/%s", name);
    make_repo(relative, files);
    serve(number, "org", name, relative, NULL);
    snprintf(served(number)->checks, CHECKS_SIZE, "%s", checks == NULL ? "" : checks);
    snprintf(folder, sizeof folder, "org/%s", name);
    clone_into_root(name, folder);
}

void publish(unsigned number, const char *name, const char *extra) {
    publish_with(number, name, extra, ANY_PUSH, EVERY("passed"));
}

void fork_repo(unsigned number, const char *name, const char *fork, unsigned parent) {
    char path[1024];
    char url[1100];
    char relative[256];
    snprintf(relative, sizeof relative, "forge/%s", name);
    forge_url(relative, url);
    folder_of(fork, path);
    git(NULL, "clone", "--quiet", url, path, NULL);
    git(path, "config", "uploadpack.allowFilter", "true", NULL);
    snprintf(relative, sizeof relative, "forge/%s", fork);
    commit_file(relative, "mine.txt", "mine\n");
    serve(number, "stranger", name, relative, NULL);
    served(number)->fork_parent = parent;
}

void pin(char *out, size_t size, const char *name, unsigned number, const char *more) {
    char path[1024];
    char root[65];
    char tip[65];
    folder_of(name, path);
    root_commit(path, root);
    tip_of(name, tip);
    snprintf(out, size, "{\"id\":\"git:%s\",\"at\":[\"forge:%u\"],\"commit\":\"%s\"%s}", root, number, tip,
             more == NULL ? "" : more);
}

void depend(char *out, size_t size, const char *first, const char *second) {
    snprintf(out, size, ",\"dependencies\":[%s%s%s]", first, second == NULL ? "" : ",", second == NULL ? "" : second);
}

void advance(const char *name) {
    char relative[256];
    snprintf(relative, sizeof relative, "forge/%s", name);
    commit_file(relative, "more.txt", "more\n");
}

void make_diamond(void) {
    char base[512];
    char left[512];
    char right[512];
    char list[1100];
    start_case();
    publish(401, "base", NULL);
    pin(base, sizeof base, "base", 401, NULL);
    depend(list, sizeof list, base, NULL);
    publish(402, "left", list);
    publish(403, "right", list);
    pin(left, sizeof left, "left", 402, NULL);
    pin(right, sizeof right, "right", 403, NULL);
    depend(list, sizeof list, left, right);
    publish(404, "top", list);
    publish(405, "apart", NULL);
    advance("base");
}

void drop_returns(char *text) {
    char *kept = text;
    for (; text != NULL && *text != '\0'; text++) {
        if (*text != '\r') {
            *kept++ = *text;
        }
    }
    if (kept != NULL) {
        *kept = '\0';
    }
}

const cJSON *member(const cJSON *object, const char *name) {
    return cJSON_GetObjectItemCaseSensitive(object, name);
}

const char *text_at(const cJSON *object, const char *name) {
    const cJSON *found = member(object, name);
    return cJSON_IsString(found) ? found->valuestring : "";
}

const cJSON *named(const cJSON *list, const char *name) {
    const cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, list) {
        if (strcmp(text_at(entry, "name"), name) == 0) {
            return entry;
        }
    }
    return NULL;
}

void expect_git(const char *path, const char *const *arguments, const char *wanted, const char *label) {
    const char *environment[] = {"GIT_OPTIONAL_LOCKS=0", NULL};
    naula_run_result result;
    if (run_in(path, arguments, environment, &result)) {
        check_text(result.output, wanted, label);
        naula_run_result_release(&result);
    }
}

void in_root(const char *name, char *path) {
    char below[300];
    snprintf(below, sizeof below, "root/org/%s", name);
    path_in(path, below);
}

void id_of(const char *name, char id[80]) {
    char path[1024];
    char root[65];
    folder_of(name, path);
    root_commit(path, root);
    snprintf(id, 80, "git:%s", root);
}

void go_on(const char *name) {
    static unsigned steps;
    char relative[256];
    char text[40];
    snprintf(relative, sizeof relative, "forge/%s", name);
    snprintf(text, sizeof text, "step %u\n", ++steps);
    commit_file(relative, "step.txt", text);
}

void write_hook(const char *repository, const char *name, const char *text) {
    char path[1200];
    snprintf(path, sizeof path, "%s/%s", repository, name);
    write_text(path, text);
#if !defined(_WIN32)
    const char *allow[] = {"chmod", "+x", path, NULL};
    naula_run_result result;
    if (run_in(NULL, allow, NULL, &result)) {
        naula_run_result_release(&result);
    }
#endif
}
