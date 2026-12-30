#include "ci_git.h"

#include <stdio.h>
#include <string.h>

#include "ci_disk.h"
#include "cli.h"
#include "disk.h"
#include "naula/git.h"
#include "naula/memory.h"

#define GIT_FOLDER "git"
#define SHA256_LENGTH 64
#define ANSWER_LIMIT_MILLISECONDS (10u * 60 * 1000)

static const naula_run_limits limits = {sizeof limits, ANSWER_LIMIT_MILLISECONDS, NULL, NULL};

naula_status ci_git_set(ci_git *git, char *variable) {
    if (variable == NULL || git->variable_count == CI_GIT_VARIABLE_LIMIT) {
        naula_memory_release(variable);
        return NAULA_OUT_OF_MEMORY;
    }
    git->variables[git->variable_count++] = variable;
    return NAULA_OK;
}

/**
 * @implNote HOME is moved as well, since a git before 2.32 does not know GIT_CONFIG_GLOBAL and every git's http reads the
 * logins of ~/.netrc.
 */
static naula_status shut_out_configuration(ci_git *git) {
    static const char *const fixed[] = {"GIT_CONFIG_NOSYSTEM=1", "GIT_ATTR_NOSYSTEM=1", "GIT_TRACE_REDACT=1"};
    static const char *const homes[] = {"HOME", "XDG_CONFIG_HOME", "USERPROFILE"};
    naula_status status = ci_git_set(git, cli_format("GIT_CONFIG_GLOBAL=%s/no-configuration", git->folder));
    for (size_t index = 0; status == NAULA_OK && index < sizeof fixed / sizeof fixed[0]; index++) {
        status = ci_git_set(git, naula_memory_duplicate_text(fixed[index]));
    }
    for (size_t index = 0; status == NAULA_OK && index < sizeof homes / sizeof homes[0]; index++) {
        status = ci_git_set(git, cli_format("%s=%s", homes[index], git->folder));
    }
    return status;
}

static void hide(char *text, const char *secret) {
    size_t length = secret == NULL ? 0 : strlen(secret);
    for (char *at = length == 0 ? NULL : strstr(text, secret); at != NULL; at = strstr(at, secret)) {
        memset(at, '*', length);
    }
}

naula_status ci_git_run(const ci_git *git, const char *const *arguments, const char *secret, naula_run_result *result,
                        naula_refusal *refusal) {
    naula_status status = naula_git_run_with_variables(git->folder, arguments, (const char *const *)git->variables, NULL, 0,
                                                       &limits, result, refusal);
    if (status == NAULA_OK && result->exit_code != 0) {
        naula_git_hide_credentials(result->error);
        hide(result->error, secret);
        cli_git_refusal(arguments, result, refusal);
        naula_run_result_release(result);
        return NAULA_REFUSED;
    }
    return status;
}

naula_status ci_git_ask(const ci_git *git, const char *const *arguments, char answer[65], naula_refusal *refusal) {
    naula_run_result result;
    naula_status status = ci_git_run(git, arguments, NULL, &result, refusal);
    if (status == NAULA_OK) {
        if (answer != NULL) {
            snprintf(answer, 65, "%.*s", (int)strcspn(result.output, "\r\n"), result.output);
        }
        naula_run_result_release(&result);
    }
    return status;
}

static naula_status make_folder(ci_git *git, naula_refusal *refusal) {
    disk_kind kind = DISK_MISSING;
    unsigned long error = 0;
    char *folder = cli_join(git->parent, GIT_FOLDER);
    naula_status status = folder == NULL ? NAULA_OUT_OF_MEMORY : disk_kind_of(folder, &kind, &error);
    if (status == NAULA_OK && kind != DISK_MISSING) {
        naula_refuse(refusal, "ci-files-folder-taken", "remove it, naula keeps none there",
                     "%s is there already, and naula makes its own", folder);
        status = NAULA_REFUSED;
    } else if (status == NAULA_REFUSED) {
        status = ci_disk_refuse(folder, error, refusal);
    } else if (status == NAULA_OK) {
        status = cli_make_folders_below(git->parent, GIT_FOLDER, refusal);
    }
    if (status == NAULA_OK) {
        git->folder = folder;
    } else {
        naula_memory_release(folder);
    }
    return status;
}

naula_status ci_git_open(const char *parent, const char *commit, ci_git *git, naula_refusal *refusal) {
    const char *make[] = {"init", "--quiet", "--bare", "--template=", NULL, NULL};
    memset(git, 0, sizeof *git);
    git->parent = parent;
    if (strlen(commit) == SHA256_LENGTH) {
        make[4] = "--object-format=sha256";
    }
    naula_status status = make_folder(git, refusal);
    if (status == NAULA_OK) {
        status = shut_out_configuration(git);
    }
    return status == NAULA_OK ? ci_git_ask(git, make, NULL, refusal) : status;
}

/** @implNote `git config` runs no program, and `--no-includes` leaves out the files the checkout's own one points to. */
naula_status ci_git_origin(const ci_git *git, const char *repository, char **url, naula_refusal *refusal) {
    const char *read[] = {"config", "--local", "--no-includes", "--get", "remote.origin.url", NULL};
    naula_run_result found;
    naula_status status = naula_git_run_with_variables(repository, read, (const char *const *)git->variables, NULL, 0,
                                                       &limits, &found, refusal);
    *url = NULL;
    if (status != NAULA_OK) {
        return status;
    }
    if (found.exit_code == 0) {
        *url = cli_format("%.*s", (int)strcspn(found.output, "\r\n"), found.output);
        status = *url == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    } else {
        naula_refuse(refusal, "ci-no-remote", "add the repo's address as the remote origin",
                     "%s has no remote origin to commit to", repository);
        status = NAULA_REFUSED;
    }
    naula_run_result_release(&found);
    return status;
}

naula_status ci_git_close(ci_git *git, naula_refusal *refusal) {
    disk_removal_refusal reason;
    unsigned long error = 0;
    naula_status status = NAULA_OK;
    if (git->folder != NULL) {
        status = disk_tree_remove(git->parent, GIT_FOLDER, &reason, &error);
        status = status == NAULA_REFUSED ? ci_disk_refuse(git->folder, error, refusal) : status;
    }
    for (size_t index = 0; index < git->variable_count; index++) {
        naula_memory_release(git->variables[index]);
    }
    naula_memory_release(git->folder);
    memset(git, 0, sizeof *git);
    return status;
}
