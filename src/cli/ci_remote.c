#include "ci_remote.h"

#include <stdio.h>
#include <string.h>

#include "cli.h"
#include "naula/memory.h"

#define ARGUMENT_LIMIT 16
#define DEFAULT_USER "naula"
#define FETCHED_TIP "refs/naula/default"
#define FETCHED_DEVELOPMENT "refs/naula/development"

/**
 * @implNote git runs this in the shell it brings, whose printf is its own and no program, so the token never stands in a
 * list of arguments a process of another user could read.
 */
#define LOGIN_HELPER                                                                                                    \
    "!f() { test \"$1\" != get || printf 'username=%s\\npassword=%s\\n' \"${NAULA_CI_USER:-" DEFAULT_USER "}\" "              \
    "\"$NAULA_CI_TOKEN\"; }; f"

/** Asks the home with git, which follows no redirect: the home would choose with it where the commit goes. */
static naula_status ask(const ci_remote *remote, const char *const *arguments, naula_run_result *result,
                        naula_refusal *refusal) {
    const char *command[ARGUMENT_LIMIT] = {"-c", "http.followRedirects=false", "-c", "gc.auto=0"};
    size_t count = 4;
    if (remote->login != NULL) {
        command[count++] = "-c";
        command[count++] = remote->login;
    }
    for (size_t index = 0; arguments[index] != NULL && count + 1 < ARGUMENT_LIMIT; index++) {
        command[count++] = arguments[index];
    }
    command[count] = NULL;
    return ci_commit_git_run_with_token(remote->git, command, result, refusal);
}

static naula_status ask_quietly(const ci_remote *remote, const char *const *arguments, naula_refusal *refusal) {
    naula_run_result result;
    naula_status status = ask(remote, arguments, &result, refusal);
    if (status == NAULA_OK) {
        naula_run_result_release(&result);
    }
    return status;
}

/** `credential.<scheme and host of the url>.helper=...`, so a login asked for by any other host gets no token. */
static naula_status bind_login(ci_remote *remote, naula_refusal *refusal) {
    const char *scheme_end = strstr(remote->url, "://");
    const char *host = scheme_end == NULL ? NULL : scheme_end + 3;
    size_t length = host == NULL ? 0 : strcspn(host, "/");
    int is_plain = host != NULL && cli_clone_url_is_allowed(remote->url) && memchr(host, '@', length) == NULL &&
                   strcspn(host, "=*?# \t\r\n") >= length;
    if (!is_plain) {
        naula_refuse_on_one_line(refusal, "ci-token-needs-https", "give the remote an https address that holds no user",
                                 "NAULA_CI_TOKEN is sent only to an https address");
        return NAULA_REFUSED;
    }
    remote->login = cli_format("credential.%.*s.helper=%s", (int)(host + length - remote->url), remote->url, LOGIN_HELPER);
    return remote->login == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status find_branch(ci_remote *remote, naula_refusal *refusal) {
    static const char start[] = "ref: refs/heads/";
    const char *find[] = {"ls-remote", "--symref", "--end-of-options", remote->url, "HEAD", NULL};
    naula_run_result found;
    naula_status status = ask(remote, find, &found, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (strncmp(found.output, start, sizeof start - 1) == 0) {
        const char *name = found.output + sizeof start - 1;
        remote->branch = cli_format("refs/heads/%.*s", (int)strcspn(name, "\t\r\n"), name);
        status = remote->branch == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    } else {
        char *shown = cli_url_shown(remote->url);
        naula_refuse_on_one_line(refusal, "ci-no-default-branch", "push a first commit there",
                                 "the home at %s names no default branch", shown == NULL ? "origin" : shown);
        naula_memory_release(shown);
        status = NAULA_REFUSED;
    }
    naula_run_result_release(&found);
    return status;
}

static naula_status log_in(ci_commit_git *git, ci_remote *remote, naula_refusal *refusal) {
    char *token = cli_environment("NAULA_CI_TOKEN");
    if (token == NULL) {
        return NAULA_OK;
    }
    char *user = cli_environment("NAULA_CI_USER");
    naula_status status = ci_commit_git_set_login(git, user == NULL ? DEFAULT_USER : user, token);
    naula_overwrite(token, strlen(token));
    naula_memory_release(token);
    naula_memory_release(user);
    return status == NAULA_OK ? bind_login(remote, refusal) : status;
}

naula_status ci_remote_open(ci_commit_git *git, const char *repository, ci_remote *remote, naula_refusal *refusal) {
    memset(remote, 0, sizeof *remote);
    remote->git = git;
    naula_status status = ci_commit_git_origin(git, repository, &remote->url, refusal);
    if (status == NAULA_OK) {
        status = log_in(git, remote, refusal);
    }
    return status == NAULA_OK ? find_branch(remote, refusal) : status;
}

static naula_status fetch(const ci_remote *remote, const char *what, naula_refusal *refusal) {
    const char *arguments[] = {"fetch", "--quiet", "--no-tags", "--no-recurse-submodules", "--depth=1",
                               "--end-of-options", remote->url, what, NULL};
    return ask_quietly(remote, arguments, refusal);
}

naula_status ci_remote_fetch_tip(const ci_remote *remote, char tip[65], naula_refusal *refusal) {
    const char *read[] = {"rev-parse", "--verify", "FETCH_HEAD^{commit}", NULL};
    naula_status status = fetch(remote, remote->branch, refusal);
    return status == NAULA_OK ? ci_commit_git_ask(remote->git, read, tip, refusal) : status;
}

naula_status ci_remote_fetch_commit(const ci_remote *remote, const char *commit, naula_refusal *refusal) {
    return fetch(remote, commit, refusal);
}

naula_status ci_remote_fetch_branches(const ci_remote *remote, char tip[65], char development[65], naula_refusal *refusal) {
    const char *read_tip[] = {"rev-parse", "--verify", FETCHED_TIP "^{commit}", NULL};
    const char *read_development[] = {"rev-parse", "--verify", FETCHED_DEVELOPMENT "^{commit}", NULL};
    char *update = cli_format("+%s:" FETCHED_TIP, remote->branch);
    const char *arguments[] = {"fetch", "--quiet", "--no-tags", "--no-recurse-submodules", "--end-of-options", remote->url,
                               update, "+refs/heads/development:" FETCHED_DEVELOPMENT, NULL};
    naula_status status = update == NULL ? NAULA_OUT_OF_MEMORY : ask_quietly(remote, arguments, refusal);
    naula_memory_release(update);
    if (status == NAULA_OK) {
        status = ci_commit_git_ask(remote->git, read_tip, tip, refusal);
    }
    return status == NAULA_OK ? ci_commit_git_ask(remote->git, read_development, development, refusal) : status;
}

naula_status ci_remote_push(const ci_remote *remote, const char *commit, naula_refusal *refusal) {
    return ci_remote_put(remote, commit, remote->branch, refusal);
}

naula_status ci_remote_put(const ci_remote *remote, const char *commit, const char *ref, naula_refusal *refusal) {
    char *update = cli_format("%s:%s", commit == NULL ? "" : commit, ref);
    const char *push[] = {"push", "--quiet", "--end-of-options", remote->url, update, NULL};
    naula_status status = update == NULL ? NAULA_OUT_OF_MEMORY : ask_quietly(remote, push, refusal);
    naula_memory_release(update);
    return status;
}

void ci_remote_close(ci_remote *remote) {
    naula_memory_release(remote->url);
    naula_memory_release(remote->branch);
    naula_memory_release(remote->login);
    memset(remote, 0, sizeof *remote);
}
