#include "ci_commit_git.h"

#include <stdio.h>
#include <string.h>

#include "ci_disk.h"
#include "cli.h"
#include "disk.h"
#include "naula/git.h"
#include "naula/memory.h"

#define GIT_FOLDER "git"
#define TOKEN_VARIABLE "NAULA_CI_TOKEN"
#define SHA256_LENGTH 64
/** One more word than naula_git_run takes, so that it refuses a command that is too long. */
#define WORD_LIMIT 65
#define ANSWER_LIMIT_MILLISECONDS (10u * 60 * 1000)

static const naula_run_limits limits = {sizeof limits, ANSWER_LIMIT_MILLISECONDS, NULL, NULL};

naula_status ci_commit_git_set(ci_commit_git *git, char *variable) {
    if (variable == NULL || git->variable_count == CI_COMMIT_GIT_VARIABLE_LIMIT) {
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
static naula_status shut_out_configuration(ci_commit_git *git) {
    static const char *const fixed[] = {"GIT_CONFIG_NOSYSTEM=1", "GIT_ATTR_NOSYSTEM=1", "GIT_TRACE_REDACT=1"};
    static const char *const homes[] = {"HOME", "XDG_CONFIG_HOME", "USERPROFILE"};
    naula_status status = ci_commit_git_set(git, cli_format("GIT_CONFIG_GLOBAL=%s/no-configuration", git->folder));
    for (size_t index = 0; status == NAULA_OK && index < sizeof fixed / sizeof fixed[0]; index++) {
        status = ci_commit_git_set(git, naula_memory_duplicate_text(fixed[index]));
    }
    for (size_t index = 0; status == NAULA_OK && index < sizeof homes / sizeof homes[0]; index++) {
        status = ci_commit_git_set(git, cli_format("%s=%s", homes[index], git->folder));
    }
    return status;
}

static char *encode_base64(const char *text) {
    static const char letters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t length = strlen(text);
    char *encoded = naula_memory_allocate((length + 2) / 3 * 4 + 1);
    char *out = encoded;
    for (size_t at = 0; encoded != NULL && at < length; at += 3) {
        unsigned second = at + 1 < length ? (unsigned char)text[at + 1] : 0;
        unsigned third = at + 2 < length ? (unsigned char)text[at + 2] : 0;
        unsigned bits = (unsigned)(unsigned char)text[at] << 16 | second << 8 | third;
        *out++ = letters[bits >> 18];
        *out++ = letters[bits >> 12 & 63];
        *out++ = at + 1 < length ? letters[bits >> 6 & 63] : '=';
        *out++ = at + 2 < length ? letters[bits & 63] : '=';
    }
    if (encoded != NULL) {
        *out = '\0';
    }
    return encoded;
}

static void release_secret(char *secret) {
    if (secret != NULL) {
        naula_overwrite(secret, strlen(secret));
    }
    naula_memory_release(secret);
}

naula_status ci_commit_git_set_login(ci_commit_git *git, const char *user, const char *token) {
    char *login = cli_format("%s:%s", user, token);
    git->token_variable = cli_format(TOKEN_VARIABLE "=%s", token);
    git->encoded_login = login == NULL ? NULL : encode_base64(login);
    release_secret(login);
    return git->token_variable == NULL || git->encoded_login == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static void hide(char *text, const char *secret) {
    size_t length = strlen(secret);
    for (char *at = length == 0 ? NULL : strstr(text, secret); at != NULL; at = strstr(at, secret)) {
        memset(at, '*', length);
    }
}

static naula_status run_with(const ci_commit_git *git, const char *const *variables, const char *const *arguments,
                             naula_run_result *result, naula_refusal *refusal) {
    const char *command[WORD_LIMIT + 1] = {"-c", "core.longpaths=true"};
    for (size_t index = 0; arguments[index] != NULL && index + 2 < WORD_LIMIT; index++) {
        command[index + 2] = arguments[index];
    }
    naula_status status =
        naula_git_run_with_variables(git->folder, command, variables, NULL, 0, &limits, result, refusal);
    if (status != NAULA_OK || result->exit_code == 0) {
        return status;
    }
    naula_git_hide_credentials(result->error);
    if (git->token_variable != NULL) {
        hide(result->error, git->token_variable + strlen(TOKEN_VARIABLE "="));
        hide(result->error, git->encoded_login);
    }
    cli_git_refusal(arguments, result, refusal);
    naula_run_result_release(result);
    return NAULA_REFUSED;
}

naula_status ci_commit_git_run(const ci_commit_git *git, const char *const *arguments, naula_run_result *result,
                               naula_refusal *refusal) {
    return run_with(git, (const char *const *)git->variables, arguments, result, refusal);
}

naula_status ci_commit_git_run_with_token(const ci_commit_git *git, const char *const *arguments, naula_run_result *result,
                                          naula_refusal *refusal) {
    const char *variables[CI_COMMIT_GIT_VARIABLE_LIMIT + 2] = {NULL};
    for (size_t index = 0; index < git->variable_count; index++) {
        variables[index] = git->variables[index];
    }
    variables[git->variable_count] = git->token_variable;
    return run_with(git, variables, arguments, result, refusal);
}

naula_status ci_commit_git_ask(const ci_commit_git *git, const char *const *arguments, char answer[65],
                               naula_refusal *refusal) {
    naula_run_result result;
    naula_status status = ci_commit_git_run(git, arguments, &result, refusal);
    if (status == NAULA_OK) {
        if (answer != NULL) {
            snprintf(answer, 65, "%.*s", (int)strcspn(result.output, "\r\n"), result.output);
        }
        naula_run_result_release(&result);
    }
    return status;
}

/** Hands git the `name <mail>` of the variable `source` as the two it reads for `role`. */
static naula_status set_person(ci_commit_git *git, const char *source, const char *role, naula_refusal *refusal) {
    char *person = cli_environment(source);
    size_t name_length = person == NULL ? 0 : strcspn(person, "<>\r\n");
    const char *mail = person == NULL ? "" : person + name_length;
    size_t mail_length = *mail == '<' ? strcspn(mail + 1, "<>\r\n") : 0;
    naula_status status = NAULA_OK;
    if (name_length < 2 || person[name_length - 1] != ' ' || mail_length == 0 || strcmp(mail + 1 + mail_length, ">") != 0) {
        naula_refuse_on_one_line(refusal, "ci-person-invalid", "set it to name <mail>",
                                 "%s is not a name and a mail address", source);
        status = NAULA_REFUSED;
    }
    if (status == NAULA_OK) {
        status = ci_commit_git_set(git, cli_format("GIT_%s_NAME=%.*s", role, (int)name_length - 1, person));
    }
    if (status == NAULA_OK) {
        status = ci_commit_git_set(git, cli_format("GIT_%s_EMAIL=%.*s", role, (int)mail_length, mail + 1));
    }
    naula_memory_release(person);
    return status;
}

naula_status ci_commit_git_set_people(ci_commit_git *git, naula_refusal *refusal) {
    naula_status status = set_person(git, "NAULA_CI_AUTHOR", "AUTHOR", refusal);
    return status == NAULA_OK ? set_person(git, "NAULA_CI_COMMITTER", "COMMITTER", refusal) : status;
}

static naula_status make_folder(ci_commit_git *git, naula_refusal *refusal) {
    disk_kind kind = DISK_MISSING;
    unsigned long error = 0;
    char *folder = cli_join(git->parent, GIT_FOLDER);
    naula_status status = folder == NULL ? NAULA_OUT_OF_MEMORY : disk_kind_of(folder, &kind, &error);
    if (status == NAULA_OK && kind != DISK_MISSING) {
        naula_refuse_on_one_line(refusal, "ci-files-folder-taken", "remove it, naula keeps none there",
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

naula_status ci_commit_git_open(const char *parent, const char *commit, ci_commit_git *git, naula_refusal *refusal) {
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
    return status == NAULA_OK ? ci_commit_git_ask(git, make, NULL, refusal) : status;
}

/** @implNote `git config` runs no program, and `--no-includes` leaves out the files the checkout's own one points to. */
naula_status ci_commit_git_origin(const ci_commit_git *git, const char *repository, char **url, naula_refusal *refusal) {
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
        naula_refuse_on_one_line(refusal, "ci-no-remote", "add the repo's address as the remote origin",
                                 "%s has no remote origin to commit to", repository);
        status = NAULA_REFUSED;
    }
    naula_run_result_release(&found);
    return status;
}

naula_status ci_commit_git_close(ci_commit_git *git, naula_refusal *refusal) {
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
    release_secret(git->token_variable);
    release_secret(git->encoded_login);
    naula_memory_release(git->folder);
    memset(git, 0, sizeof *git);
    return status;
}
