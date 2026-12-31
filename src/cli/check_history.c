#include <stdio.h>
#include <string.h>

#include "check_internal.h"
#include "naula/git.h"
#include "naula/memory.h"

static int run_git(const char *repository, const char *const *arguments, naula_run_result *result) {
    naula_refusal refusal = cli_fresh_refusal();
    if (naula_git_run(repository, arguments, NULL, 0, result, &refusal) != NAULA_OK) {
        return 0;
    }
    if (result->exit_code != 0) {
        naula_run_result_release(result);
        return 0;
    }
    return 1;
}

static int read_commit_line(const char *output, char commit[65]) {
    size_t length = strcspn(output, "\r\n");
    if (length != 40 && length != 64) {
        return 0;
    }
    memcpy(commit, output, length);
    commit[length] = '\0';
    return 1;
}

int check_git_has_commit(const char *repository, const char *commit) {
    char *object = cli_format("%s^{commit}", commit);
    if (object == NULL) {
        return 0;
    }
    const char *arguments[] = {"cat-file", "-e", "--end-of-options", object, NULL};
    naula_run_result result;
    int found = run_git(repository, arguments, &result);
    naula_memory_release(object);
    if (found) {
        naula_run_result_release(&result);
    }
    return found;
}

int check_git_is_ancestor(const char *repository, const char *ancestor, const char *descendant) {
    int contained = 0;
    naula_refusal refusal = cli_fresh_refusal();
    return naula_git_is_ancestor(repository, ancestor, descendant, &contained, &refusal) == NAULA_OK && contained;
}

int check_git_file_at(const char *repository, const char *commit, naula_repo_file *file) {
    memset(file, 0, sizeof *file);
    file->size = sizeof *file;
    char *object = cli_format("%s:repo.json", commit);
    if (object == NULL) {
        return 0;
    }
    const char *arguments[] = {"cat-file", "blob", object, NULL};
    naula_run_result result;
    int read = run_git(repository, arguments, &result);
    naula_memory_release(object);
    if (!read) {
        return 0;
    }
    naula_refusal refusal = cli_fresh_refusal();
    int parsed =
        naula_repo_file_parse_past((const uint8_t *)result.output, result.output_length, file, &refusal) == NAULA_OK;
    naula_run_result_release(&result);
    if (!parsed) {
        naula_repo_file_release(file);
        memset(file, 0, sizeof *file);
        file->size = sizeof *file;
    }
    return parsed;
}

char *check_git_versions(const char *repository, const char *range, int first_parent) {
    const char *plain[] = {"log", "--full-history", "--format=%H", "--end-of-options", range, "--", "repo.json", NULL};
    const char *first[] = {"log", "--first-parent", "--full-history", "--format=%H", "--end-of-options", range, "--",
                           "repo.json", NULL};
    naula_run_result result;
    if (!run_git(repository, first_parent ? first : plain, &result)) {
        return NULL;
    }
    char *commits = result.output;
    result.output = NULL;
    naula_run_result_release(&result);
    return commits;
}

void check_each_commit(const char *commits, int (*each)(void *context, const char *commit), void *context) {
    for (const char *line = commits; line != NULL && *line != '\0';) {
        char commit[65];
        int whole = read_commit_line(line, commit);
        line += strcspn(line, "\r\n");
        line += strspn(line, "\r\n");
        if (whole && !each(context, commit)) {
            return;
        }
    }
}

typedef struct version_search {
    const char *repository;
    char found[65];
} version_search;

static int stop_at_a_version(void *context, const char *commit) {
    version_search *search = context;
    naula_repo_file file;
    if (!check_git_file_at(search->repository, commit, &file)) {
        return 1;
    }
    naula_repo_file_release(&file);
    snprintf(search->found, sizeof search->found, "%s", commit);
    return 0;
}

int check_git_ever_adopted(const char *repository, const char *tip) {
    char *commits = check_git_versions(repository, tip, 0);
    version_search search = {repository, ""};
    check_each_commit(commits, stop_at_a_version, &search);
    naula_memory_release(commits);
    return search.found[0] != '\0';
}

int check_git_merge_base(const char *repository, const char *left, const char *right, char base[65]) {
    const char *arguments[] = {"merge-base", "--end-of-options", left, right, NULL};
    naula_run_result result;
    if (!run_git(repository, arguments, &result)) {
        return 0;
    }
    int read = read_commit_line(result.output, base);
    naula_run_result_release(&result);
    return read;
}

naula_status check_git_fetch_commit(const char *repository, const char *url, const char *commit,
                                    naula_refusal *refusal) {
    const char *fetch[] = {"fetch", "--quiet", "--no-tags", "--end-of-options", url, commit, NULL};
    naula_run_result result;
    naula_status status = cli_git(repository, fetch, &result, refusal);
    if (status == NAULA_OK) {
        naula_run_result_release(&result);
    }
    return status;
}

char *check_git_served_branches(const char *repository, const char *url) {
    const char *arguments[] = {"ls-remote", "--heads", "--", url, NULL};
    naula_run_result result;
    if (!run_git(repository, arguments, &result)) {
        return NULL;
    }
    char *branches = result.output;
    result.output = NULL;
    naula_run_result_release(&result);
    return branches;
}

naula_status check_git_fetch_branch(const char *repository, const char *url, const char *branch, char tip[65],
                                    naula_refusal *refusal) {
    char *refspec = cli_format("refs/heads/%s", branch);
    if (refspec == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    const char *fetch[] = {"fetch", "--quiet", "--no-tags", "--end-of-options", url, refspec, NULL};
    naula_run_result result;
    naula_status status = cli_git(repository, fetch, &result, refusal);
    naula_memory_release(refspec);
    if (status != NAULA_OK) {
        return status;
    }
    naula_run_result_release(&result);
    const char *fetched[] = {"rev-parse", "--verify", "FETCH_HEAD^{commit}", NULL};
    status = cli_git(repository, fetched, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    int read = read_commit_line(result.output, tip);
    naula_run_result_release(&result);
    if (!read) {
        naula_refuse(refusal, "missing_commit_or_ref", "name a branch the place has", "%s has no branch %s", url,
                     branch);
        return NAULA_REFUSED;
    }
    return NAULA_OK;
}

char *check_git_naula_at(const char *repository) {
    const char *arguments[] = {"config", "--get-all", "remote.origin.naula-at", NULL};
    naula_run_result result;
    if (!run_git(repository, arguments, &result)) {
        return NULL;
    }
    char *places = result.output;
    result.output = NULL;
    naula_run_result_release(&result);
    return places;
}
