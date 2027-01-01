#include <stdio.h>
#include <string.h>

#include "cli.h"
#include "disk.h"
#include "git_address.h"
#include "naula/git.h"
#include "naula/memory.h"
#include "repo_file_references.h"

#define ANSWER_LIMIT_MILLISECONDS (5u * 60u * 1000u)

char *cli_repository(const cli_arguments *arguments) {
    return cli_absolute_path(arguments->repo == NULL ? "." : arguments->repo);
}

static void trim(char *text) {
    size_t length = strlen(text);
    while (length > 0 && (text[length - 1] == '\n' || text[length - 1] == '\r')) {
        text[--length] = '\0';
    }
}

naula_status cli_working_branch(const char *repository, char **branch, naula_refusal *refusal) {
    const char *development[] = {"rev-parse", "--verify", "--quiet", "refs/heads/development", NULL};
    const char *current[] = {"symbolic-ref", "--quiet", "--short", "HEAD", NULL};
    naula_run_result result;
    *branch = NULL;
    naula_status status = naula_git_run(repository, development, NULL, 0, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    int has_development = result.exit_code == 0;
    naula_run_result_release(&result);
    if (has_development) {
        *branch = naula_memory_duplicate_text("development");
        return *branch == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    status = cli_git(repository, current, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    trim(result.output);
    *branch = naula_memory_duplicate_text(result.output);
    naula_run_result_release(&result);
    return *branch == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

naula_status cli_read_repo_file(const char *repository, naula_repo_file *file, naula_refusal *refusal) {
    memset(file, 0, sizeof *file);
    file->size = sizeof *file;
    char *path = cli_join(repository, "repo.json");
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_status status = path == NULL ? NAULA_OUT_OF_MEMORY : cli_read_file(path, &bytes, &length, refusal);
    if (status == NAULA_OK) {
        status = naula_repo_file_parse(bytes, length, file, refusal);
    }
    naula_memory_release(bytes);
    naula_memory_release(path);
    return status;
}

naula_status cli_read_repo_bytes(const char *repository, cli_repo_bytes *read, naula_refusal *refusal) {
    char *path = cli_join(repository, "repo.json");
    naula_status status = path == NULL ? NAULA_OUT_OF_MEMORY : cli_read_file(path, &read->bytes, &read->length, refusal);
    naula_memory_release(path);
    return status;
}

naula_status cli_write_repo_file_over(const char *repository, const naula_repo_file *file, const cli_repo_bytes *read,
                                      int *changed, naula_refusal *refusal) {
    cli_repo_bytes now = {NULL, 0};
    naula_status status = cli_read_repo_bytes(repository, &now, refusal);
    if (status == NAULA_OK && (now.length != read->length || memcmp(now.bytes, read->bytes, now.length) != 0)) {
        naula_refuse(refusal, "repo-file-changed", "run it again", "repo.json was changed while naula worked on it");
        status = NAULA_REFUSED;
    }
    naula_memory_release(now.bytes);
    return status == NAULA_OK ? cli_write_repo_file(repository, file, changed, refusal) : status;
}

naula_status cli_write_repo_file(const char *repository, const naula_repo_file *file, int *changed,
                                 naula_refusal *refusal) {
    char *text = NULL;
    size_t length = 0;
    *changed = 0;
    char place[REPO_FILE_PLACE_NAME_SIZE];
    if (repo_file_find_no_address(file, place, sizeof place)) {
        naula_refuse(refusal, "address-unknown", "name another home of it, or run again once its host gives one",
                     "%s has no address, and repo.json holds no place without one", place);
        return NAULA_REFUSED;
    }
    naula_status status = naula_repo_file_write(file, &text, &length);
    if (status != NAULA_OK) {
        if (status != NAULA_OUT_OF_MEMORY) {
            naula_refuse(refusal, "repo-file-unwritable", "fix the members the file would hold by hand",
                         "the repo.json naula made is not one the format allows");
        }
        return status;
    }
    char *path = cli_join(repository, "repo.json");
    uint8_t *before = NULL;
    size_t before_length = 0;
    naula_refusal ignored = cli_fresh_refusal();
    status = path == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    int same = status == NAULA_OK && cli_read_file(path, &before, &before_length, &ignored) == NAULA_OK &&
               before_length == length && memcmp(before, text, length) == 0;
    if (status == NAULA_OK && !same) {
        status = cli_refuse_links_below(repository, "repo.json", refusal);
    }
    if (status == NAULA_OK && !same) {
        unsigned long error = 0;
        if (disk_file_replace(repository, "repo.json", (const uint8_t *)text, length, DISK_FOR_PLAN_STEP, &error) !=
            NAULA_OK) {
            char why[256];
            disk_error_text(error, why, sizeof why);
            naula_refuse(refusal, "repo-file-unwritable", "check the folder can be written", "cannot write %s: %s",
                         path, why);
            status = NAULA_REFUSED;
        }
        *changed = status == NAULA_OK;
    }
    naula_memory_release(before);
    naula_memory_release(path);
    naula_memory_release(text);
    return status;
}

naula_status cli_remote_tip(const char *url, const char *branch, char tip[65], naula_refusal *refusal) {
    tip[0] = '\0';
    if (!cli_clone_url_is_allowed(url) && (url == NULL || !git_address_is_plain(url))) {
        naula_refuse(refusal, "clone-url-refused", "ask the host for an https or ssh url",
                     "it has no url naula hands to git");
        return NAULA_REFUSED;
    }
    char *ref = branch == NULL ? naula_memory_duplicate_text("HEAD") : cli_format("refs/heads/%s", branch);
    if (ref == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    const char *arguments[] = {"ls-remote", "--end-of-options", url, ref, NULL};
    naula_run_limits limits = {sizeof limits, ANSWER_LIMIT_MILLISECONDS, NULL, NULL};
    naula_run_result result;
    naula_status status = naula_git_run_limited(NULL, arguments, NULL, 0, &limits, &result, refusal);
    naula_memory_release(ref);
    if (status == NAULA_OK && result.exit_code != 0) {
        cli_git_refusal(arguments, &result, refusal);
        naula_run_result_release(&result);
        status = NAULA_REFUSED;
    }
    if (status != NAULA_OK) {
        cli_refusal_conceal(refusal, url);
        return status;
    }
    size_t length = strspn(result.output, "0123456789abcdef");
    if (length == 40 || length == 64) {
        snprintf(tip, 65, "%.*s", (int)length, result.output);
    } else {
        naula_refuse(refusal, "branch-missing", "push the branch first", "it holds no branch %s",
                     branch == NULL ? "HEAD" : branch);
        status = NAULA_REFUSED;
    }
    naula_run_result_release(&result);
    return status;
}

const char *cli_dependency_label(const naula_dependency *dependency) {
    return dependency->reference.id != NULL ? dependency->reference.id : dependency->reference.url;
}

void cli_refusal_name(naula_refusal *refusal, const naula_dependency *dependency) {
    naula_refusal said = *refusal;
    naula_refuse(refusal, said.code, said.fix, "%s: %s", cli_dependency_label(dependency), said.detail);
}

naula_status cli_remote_urls(const char *repository, char **urls, size_t *count, naula_refusal *refusal) {
    const char *list[] = {"remote", NULL};
    naula_run_result result;
    *count = 0;
    naula_status status = cli_git(repository, list, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    char *names[CLI_REMOTE_LIMIT];
    size_t name_count = 0;
    for (char *line = strtok(result.output, "\r\n"); line != NULL && name_count < CLI_REMOTE_LIMIT;
         line = strtok(NULL, "\r\n")) {
        names[name_count++] = line;
    }
    for (size_t index = 1; index < name_count; index++) {
        if (strcmp(names[index], "origin") == 0) {
            char *first = names[0];
            names[0] = names[index];
            names[index] = first;
        }
    }
    for (size_t index = 0; status == NAULA_OK && index < name_count; index++) {
        const char *get[] = {"remote", "get-url", names[index], NULL};
        naula_run_result url;
        status = cli_git(repository, get, &url, refusal);
        if (status == NAULA_OK) {
            url.output[strcspn(url.output, "\r\n")] = '\0';
            urls[*count] = naula_memory_duplicate_text(url.output);
            status = urls[*count] == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
            *count += status == NAULA_OK;
            naula_run_result_release(&url);
        }
    }
    naula_run_result_release(&result);
    return status;
}

naula_status cli_fetch_listed(cli_context *context, const naula_repository *listed, size_t count) {
    const char **urls = naula_memory_allocate((count + 1) * sizeof *urls);
    size_t allowed = 0;
    if (urls == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (size_t index = 0; index < count; index++) {
        if (listed[index].clone_url != NULL) {
            urls[allowed++] = listed[index].clone_url;
        }
    }
    cli_history_fetch_together(context->history, urls, allowed);
    naula_memory_release((void *)urls);
    return NAULA_OK;
}

naula_status cli_read_listed_file(cli_context *context, const naula_place *place, const char *url, const char *branch,
                                  uint8_t **bytes, size_t *length, naula_refusal *refusal) {
    int known = 0;
    if (naula_providers_is_spent(context->providers, place->provider, place->host, refusal)) {
        return NAULA_REFUSED;
    }
    naula_status status = cli_history_tip_file(context->history, url, branch, &known, bytes, length, refusal);
    if (status == NAULA_OK && known) {
        return *bytes == NULL ? NAULA_NOT_FOUND : NAULA_OK;
    }
    return status == NAULA_OUT_OF_MEMORY ? status : cli_read_home_file(context, place, branch, bytes, length, refusal);
}
