#include "naula/git.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "naula/memory.h"
#include "naula/run.h"

#define MINIMUM_GIT_MAJOR 2
#define MINIMUM_GIT_MINOR 24
#define SHA1_HEX_LENGTH 40
#define SHA256_HEX_LENGTH 64

static const char *const git_program = "git";

static const char *const git_environment[] = {
    "GIT_TERMINAL_PROMPT=0", "GCM_INTERACTIVE=never", "GIT_ASKPASS=", "SSH_ASKPASS=",
    "GIT_SSH_COMMAND=ssh -o BatchMode=yes", "GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE", "GIT_OBJECT_DIRECTORY",
    "GIT_ALTERNATE_OBJECT_DIRECTORIES", "GIT_COMMON_DIR", "GIT_NAMESPACE", "GIT_CEILING_DIRECTORIES",
    "GIT_DISCOVERY_ACROSS_FILESYSTEM", "GIT_CONFIG", "GIT_CONFIG_GLOBAL", "GIT_CONFIG_SYSTEM", "GIT_CONFIG_COUNT",
    "GIT_CONFIG_KEY_*", "GIT_CONFIG_VALUE_*", "GIT_CONFIG_PARAMETERS", "GIT_EXEC_PATH", "GIT_SSH", "GIT_SSH_VARIANT",
    "GIT_PROXY_COMMAND", "GIT_TEMPLATE_DIR", "GIT_DEFAULT_HASH", "GIT_REPLACE_REF_BASE", "GIT_NO_REPLACE_OBJECTS=1",
    "GIT_GRAFT_FILE", "GIT_SHALLOW_FILE", "GIT_QUARANTINE_PATH", "GIT_ALLOW_PROTOCOL", "GIT_SSL_NO_VERIFY",
    "NAULA_CI_TOKEN", NULL};

void naula_git_environment(naula_git_environment_entries *entries) {
    size_t count = 0;
    while (git_environment[count] != NULL && count + 1 < sizeof entries->list / sizeof entries->list[0]) {
        entries->list[count] = git_environment[count];
        count++;
    }
    entries->list[count] = NULL;
}

static void refuse_git_failed(naula_refusal *refusal, const char *what, const naula_run_result *result) {
    naula_refuse(refusal, "git-failed", "run the same git command by hand to see why", "git %s exited %d: %s", what,
                 result->exit_code, result->error);
}

#define GIT_ARGUMENT_LIMIT 64

naula_status naula_git_run(const char *repository, const char *const *arguments, const char *input,
                           size_t input_length, naula_run_result *result, naula_refusal *refusal) {
    return naula_git_run_limited(repository, arguments, input, input_length, NULL, result, refusal);
}

static naula_status run_git_with(const naula_git_environment_entries *environment, const char *repository,
                                 const char *const *arguments, const char *input, size_t input_length,
                                 const naula_run_limits *limits, naula_run_result *result, naula_refusal *refusal) {
    const char *command[GIT_ARGUMENT_LIMIT + 2];
    size_t count = 0;
    command[count++] = git_program;
    for (size_t index = 0; arguments[index] != NULL; index++) {
        if (count > GIT_ARGUMENT_LIMIT) {
            naula_refuse(refusal, "git-arguments-too-many", "pass at most 64 arguments to git",
                         "the git command has more than 64 arguments");
            return NAULA_MALFORMED;
        }
        command[count++] = arguments[index];
    }
    command[count] = NULL;
    naula_status status =
        naula_run_limited(command, repository, environment->list, input, input_length, limits, result, refusal);
    if (status == NAULA_NOT_FOUND) {
        naula_refuse(refusal, "git-missing", "install git 2.24 or newer and put it on PATH", "no git program was found");
        return NAULA_REFUSED;
    }
    return status;
}

naula_status naula_git_run_limited(const char *repository, const char *const *arguments, const char *input,
                                   size_t input_length, const naula_run_limits *limits, naula_run_result *result,
                                   naula_refusal *refusal) {
    naula_git_environment_entries environment;
    naula_git_environment(&environment);
    return run_git_with(&environment, repository, arguments, input, input_length, limits, result, refusal);
}

naula_status naula_git_run_with_variables(const char *repository, const char *const *arguments,
                                          const char *const *variables, const char *input, size_t input_length,
                                          const naula_run_limits *limits, naula_run_result *result,
                                          naula_refusal *refusal) {
    naula_git_environment_entries environment;
    naula_git_environment(&environment);
    size_t count = 0;
    while (environment.list[count] != NULL) {
        count++;
    }
    for (size_t index = 0; variables[index] != NULL; index++) {
        if (count + 1 >= sizeof environment.list / sizeof environment.list[0]) {
            naula_refuse(refusal, "git-environment-full", "report this naula build", "no room for %.32s",
                         variables[index]);
            return NAULA_REFUSED;
        }
        environment.list[count++] = variables[index];
    }
    environment.list[count] = NULL;
    return run_git_with(&environment, repository, arguments, input, input_length, limits, result, refusal);
}

naula_status naula_git_run_without_lazy_fetch(const char *repository, const char *const *arguments, const char *input,
                                              size_t input_length, const naula_run_limits *limits,
                                              naula_run_result *result, naula_refusal *refusal) {
    const char *variables[] = {"GIT_NO_LAZY_FETCH=1", NULL};
    return naula_git_run_with_variables(repository, arguments, variables, input, input_length, limits, result, refusal);
}

void naula_git_hide_credentials(char *text) {
    for (char *at = strstr(text, "://"); at != NULL; at = strstr(at + 3, "://")) {
        char *start = at + 3;
        char *end = start + strcspn(start, " \t\r\n/'\"<>");
        char *host = NULL;
        for (char *each = start; each < end; each++) {
            host = *each == '@' ? each + 1 : host;
        }
        if (host != NULL) {
            memmove(start, host, strlen(host) + 1);
        }
    }
}

/** The text of `first`, `second` and `third` in one, NULL when memory ran out. */
static char *join(const char *first, const char *second, const char *third) {
    size_t length = strlen(first) + strlen(second) + strlen(third) + 1;
    char *text = naula_memory_allocate(length);
    if (text != NULL) {
        snprintf(text, length, "%s%s%s", first, second, third);
    }
    return text;
}

#define REDIRECT_SETTING_LIMIT 16

/** What the user's configuration does to a push: the addresses it rewrites, and what it says of redirects at some. */
typedef struct push_configuration {
    naula_run_result listed;
    char *settings[REDIRECT_SETTING_LIMIT];
    size_t setting_count;
} push_configuration;

static void release_push_configuration(push_configuration *configuration) {
    for (size_t index = 0; index < configuration->setting_count; index++) {
        naula_memory_release(configuration->settings[index]);
    }
    naula_run_result_release(&configuration->listed);
}

static int ends_with(const char *text, size_t length, const char *ending) {
    size_t ending_length = strlen(ending);
    return length >= ending_length && memcmp(text + length - ending_length, ending, ending_length) == 0;
}

/** Whether `value` turns a setting off, as git reads one: a name for no in any case, a zero, or nothing at all. */
static int is_off(const char *value) {
    static const char *const words[] = {"", "0", "no", "off", "false"};
    for (size_t index = 0; index < sizeof words / sizeof words[0]; index++) {
        const char *word = words[index];
        const char *letter = value;
        while (*word != '\0' && (*letter == *word || *letter == *word - 'a' + 'A')) {
            word++;
            letter++;
        }
        if (*word == '\0' && *letter == '\0') {
            return 1;
        }
    }
    return 0;
}

static int is_overruled(const push_configuration *configuration, const char *key, size_t length) {
    for (size_t index = 0; index < configuration->setting_count; index++) {
        const char *setting = configuration->settings[index];
        if (strncmp(setting, key, length) == 0 && setting[length] == '=') {
            return 1;
        }
    }
    return 0;
}

/** Turns redirects off under the key `key`, which beats the general setting at the address it names. */
static naula_status overrule(push_configuration *configuration, const char *key, size_t length, naula_refusal *refusal) {
    int is_following = key[length] != '\n' || !is_off(key + length + 1);
    if (!is_following || is_overruled(configuration, key, length)) {
        return NAULA_OK;
    }
    if (configuration->setting_count == REDIRECT_SETTING_LIMIT || memchr(key, '=', length) != NULL) {
        naula_refuse(refusal, "redirects-configured", "remove http.<address>.followRedirects from git's configuration",
                     "git's configuration lets redirects be followed at addresses where naula cannot overrule it");
        return NAULA_REFUSED;
    }
    char *setting = naula_memory_allocate(length + sizeof "=false");
    if (setting == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memcpy(setting, key, length);
    memcpy(setting + length, "=false", sizeof "=false");
    configuration->settings[configuration->setting_count++] = setting;
    return NAULA_OK;
}

static naula_status read_push_configuration(const char *repository, push_configuration *configuration,
                                            naula_refusal *refusal) {
    const char *arguments[] = {"config", "--null", "--get-regexp",
                               "^(url[.].*[.](push)?insteadof|http[.].*[.]followredirects)$", NULL};
    naula_run_result *listed = &configuration->listed;
    memset(configuration, 0, sizeof *configuration);
    naula_status status = naula_git_run(repository, arguments, NULL, 0, listed, refusal);
    for (size_t at = 0; status == NAULA_OK && at < listed->output_length; at += strlen(listed->output + at) + 1) {
        const char *key = listed->output + at;
        size_t length = strcspn(key, "\n");
        if (ends_with(key, length, ".followredirects")) {
            status = overrule(configuration, key, length, refusal);
        }
    }
    return status;
}

/** The longest rewrite of `url` by the keys that end in `ending`, NULL in `*base` for none, as git chooses it. */
static size_t find_rewrite(const push_configuration *configuration, const char *url, const char *ending, const char **base,
                           size_t *base_length) {
    const naula_run_result *listed = &configuration->listed;
    size_t longest = 0;
    *base = NULL;
    for (size_t at = 0; at < listed->output_length; at += strlen(listed->output + at) + 1) {
        const char *key = listed->output + at;
        size_t length = strcspn(key, "\n");
        const char *prefix = key[length] == '\n' ? key + length + 1 : "";
        size_t prefix_length = strlen(prefix);
        if (ends_with(key, length, ending) && prefix_length > longest && strncmp(url, prefix, prefix_length) == 0) {
            longest = prefix_length;
            *base = key + strlen("url.");
            *base_length = length - strlen("url.") - strlen(ending);
        }
    }
    return longest;
}

/** Where git sends a push to `url` with that configuration, without a credential; NULL when memory ran out. */
static char *push_address(const push_configuration *configuration, const char *url) {
    const char *base = NULL;
    size_t length = 0;
    size_t replaced = find_rewrite(configuration, url, ".pushinsteadof", &base, &length);
    if (base == NULL) {
        replaced = find_rewrite(configuration, url, ".insteadof", &base, &length);
    }
    size_t capacity = length + strlen(url) + 1;
    char *address = naula_memory_allocate(capacity);
    if (address != NULL) {
        snprintf(address, capacity, "%.*s%s", (int)length, base == NULL ? "" : base, url + replaced);
        naula_git_hide_credentials(address);
    }
    return address;
}

static naula_status name_address(const char *address, naula_run_result *result) {
    char *sent = address == NULL ? NULL : join("pushing to ", address, ": ");
    char *error = sent == NULL ? NULL : join(sent, result->error, "");
    naula_memory_release(sent);
    if (error == NULL) {
        naula_run_result_release(result);
        return NAULA_OUT_OF_MEMORY;
    }
    naula_git_hide_credentials(error);
    naula_memory_release(result->error);
    result->error = error;
    return NAULA_OK;
}

naula_status naula_git_push(const char *repository, const char *url, const char *const *arguments,
                            const naula_run_limits *limits, naula_run_result *result, naula_refusal *refusal) {
    const char *command[GIT_ARGUMENT_LIMIT + 2] = {"-c", "http.followRedirects=false"};
    size_t count = 2;
    push_configuration configuration;
    naula_status status = read_push_configuration(repository, &configuration, refusal);
    for (size_t index = 0; index < configuration.setting_count; index++) {
        command[count++] = "-c";
        command[count++] = configuration.settings[index];
    }
    for (size_t index = 0; arguments[index] != NULL && count <= GIT_ARGUMENT_LIMIT; index++) {
        command[count++] = arguments[index];
    }
    command[count] = NULL;
    if (status == NAULA_OK) {
        status = naula_git_run_limited(repository, command, NULL, 0, limits, result, refusal);
    }
    if (status == NAULA_OK && result->exit_code != 0) {
        char *address = push_address(&configuration, url);
        status = name_address(address, result);
        naula_memory_release(address);
    }
    release_push_configuration(&configuration);
    return status;
}

static naula_status run_git(const char *repository, const char *const *arguments, naula_run_result *result,
                            naula_refusal *refusal) {
    return naula_git_run(repository, arguments, NULL, 0, result, refusal);
}

static naula_status run_git_succeeding(const char *repository, const char *const *arguments, const char *what,
                                       naula_run_result *result, naula_refusal *refusal) {
    naula_status status = run_git(repository, arguments, result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (result->exit_code != 0) {
        refuse_git_failed(refusal, what, result);
        naula_run_result_release(result);
        return NAULA_REFUSED;
    }
    return NAULA_OK;
}

static int is_revision_name(const char *text) {
    return text != NULL && text[0] != '\0' && text[0] != '-';
}

static naula_status refuse_revision(const char *text, naula_refusal *refusal) {
    naula_refuse(refusal, "git-revision-invalid", "name a branch, tag or commit", "\"%s\" is not a revision name",
                 text == NULL ? "" : text);
    return NAULA_MALFORMED;
}

static int is_lowercase_hex(const char *text, size_t length) {
    for (size_t index = 0; index < length; index++) {
        char letter = text[index];
        if (!((letter >= '0' && letter <= '9') || (letter >= 'a' && letter <= 'f'))) {
            return 0;
        }
    }
    return 1;
}

static size_t object_id_length(const char *text) {
    size_t length = 0;
    while (text[length] != '\0' && text[length] != '\n' && text[length] != '\r' && text[length] != ' ') {
        length++;
    }
    return (length == SHA1_HEX_LENGTH || length == SHA256_HEX_LENGTH) && is_lowercase_hex(text, length) ? length : 0;
}

naula_status naula_git_check_version(naula_refusal *refusal) {
    const char *arguments[] = {"--version", NULL};
    naula_run_result result;
    naula_status status = run_git(NULL, arguments, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    int major = 0;
    int minor = 0;
    int read = result.exit_code == 0 ? sscanf(result.output, "git version %d.%d", &major, &minor) : 0;
    int recent = major > MINIMUM_GIT_MAJOR || (major == MINIMUM_GIT_MAJOR && minor >= MINIMUM_GIT_MINOR);
    if (read != 2 || !recent) {
        naula_refuse(refusal, "git-too-old", "install git 2.24 or newer", "this git is too old or unreadable: %.200s",
                     result.output);
        status = NAULA_REFUSED;
    }
    naula_run_result_release(&result);
    return status;
}

naula_status naula_git_first_parent_root(const char *repository, const char *ref, char root[65], naula_refusal *refusal) {
    if (!is_revision_name(ref)) {
        return refuse_revision(ref, refusal);
    }
    const char *arguments[] = {"rev-list", "--first-parent", "--max-parents=0", "--end-of-options", ref, NULL};
    naula_run_result result;
    naula_status status = run_git_succeeding(repository, arguments, "rev-list", &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    size_t length = object_id_length(result.output);
    if (length == 0) {
        naula_refuse(refusal, "git-failed", "run the same git command by hand to see why",
                     "git rev-list answered no root commit for %s", ref);
        status = NAULA_REFUSED;
    } else {
        memcpy(root, result.output, length);
        root[length] = '\0';
    }
    naula_run_result_release(&result);
    return status;
}

naula_status naula_git_is_ancestor(const char *repository, const char *commit, const char *ref, int *ancestor,
                                   naula_refusal *refusal) {
    if (!is_revision_name(commit)) {
        return refuse_revision(commit, refusal);
    }
    if (!is_revision_name(ref)) {
        return refuse_revision(ref, refusal);
    }
    const char *arguments[] = {"merge-base", "--is-ancestor", "--end-of-options", commit, ref, NULL};
    naula_run_result result;
    naula_status status = run_git(repository, arguments, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (result.exit_code == 0 || result.exit_code == 1) {
        *ancestor = result.exit_code == 0;
    } else {
        refuse_git_failed(refusal, "merge-base", &result);
        status = NAULA_REFUSED;
    }
    naula_run_result_release(&result);
    return status;
}

naula_status naula_git_parent_count(const char *repository, const char *commit, size_t *count, naula_refusal *refusal) {
    if (!is_revision_name(commit)) {
        return refuse_revision(commit, refusal);
    }
    const char *arguments[] = {"rev-list", "--parents", "-n", "1", "--end-of-options", commit, NULL};
    naula_run_result result;
    naula_status status = run_git_succeeding(repository, arguments, "rev-list", &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    size_t spaces = 0;
    for (const char *cursor = result.output; *cursor != '\0' && *cursor != '\n'; cursor++) {
        spaces += *cursor == ' ';
    }
    *count = spaces;
    naula_run_result_release(&result);
    return NAULA_OK;
}

naula_status naula_git_commit(const char *repository, const char *revision, naula_commit *commit,
                              naula_refusal *refusal) {
    if (!is_revision_name(revision)) {
        return refuse_revision(revision, refusal);
    }
    const char *arguments[] = {"rev-list", "--parents", "-n", "1", "--end-of-options", revision, NULL};
    naula_run_result result;
    naula_status status = run_git_succeeding(repository, arguments, "rev-list", &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    const char *cursor = result.output;
    size_t length = strcspn(cursor, " \r\n");
    snprintf(commit->id, sizeof commit->id, "%.*s", (int)(length < 64 ? length : 64), cursor);
    commit->first_parent[0] = '\0';
    commit->parent_count = 0;
    for (cursor += length; *cursor == ' ';) {
        cursor++;
        length = strcspn(cursor, " \r\n");
        if (commit->parent_count == 0) {
            snprintf(commit->first_parent, sizeof commit->first_parent, "%.*s", (int)(length < 64 ? length : 64),
                     cursor);
        }
        commit->parent_count++;
        cursor += length;
    }
    naula_run_result_release(&result);
    return NAULA_OK;
}

static int line_equals(const char *lines, const char *wanted, size_t length) {
    for (const char *line = lines; *line != '\0';) {
        const char *end = strchr(line, '\n');
        size_t line_length = end == NULL ? strlen(line) : (size_t)(end - line);
        if (line_length > 0 && line[line_length - 1] == '\r') {
            line_length--;
        }
        if (line_length == length && memcmp(line, wanted, length) == 0) {
            return 1;
        }
        line = end == NULL ? line + strlen(line) : end + 1;
    }
    return 0;
}

static naula_status is_on_first_parent_line(const char *repository, const char *ref, const char *commit, int *on_line,
                                            naula_refusal *refusal) {
    const char *arguments[] = {"rev-list", "--first-parent", "--end-of-options", ref, NULL};
    naula_run_result result;
    naula_status status = run_git_succeeding(repository, arguments, "rev-list", &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    *on_line = line_equals(result.output, commit, strlen(commit));
    naula_run_result_release(&result);
    return NAULA_OK;
}

static naula_status check_fork_exception(const char *repository, const char *ref, const naula_id *stated,
                                         naula_refusal *refusal) {
    if (stated->kind != NAULA_ID_GIT) {
        naula_refuse(refusal, "fork-id-not-on-line", "state the id of one of this repository's own commits",
                     "a local id names no commit");
        return NAULA_REFUSED;
    }
    char root[65];
    naula_status status = naula_git_first_parent_root(repository, ref, root, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (strcmp(root, stated->commit) == 0) {
        naula_refuse(refusal, "fork-id-is-root", "state the first commit of your own that the original does not contain",
                     "the stated id %s is the root commit, which the original shares", stated->commit);
        return NAULA_REFUSED;
    }
    int on_line = 0;
    status = is_on_first_parent_line(repository, ref, stated->commit, &on_line, refusal);
    if (status == NAULA_OK && !on_line) {
        naula_refuse(refusal, "fork-id-not-on-line", "state a commit on the first-parent line of the working branch",
                     "the stated id %s is not on the first-parent line of %s", stated->commit, ref);
        return NAULA_REFUSED;
    }
    return status;
}

static naula_status derived_id(const char *repository, const char *ref, naula_id *id, naula_refusal *refusal) {
    char root[65];
    naula_status status = naula_git_first_parent_root(repository, ref, root, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    char text[70];
    int written = snprintf(text, sizeof text, "git:%s", root);
    return naula_id_parse(text, (size_t)written, id, refusal);
}

naula_status naula_git_repository_id(const char *repository, const char *ref, const char *stated_id, naula_id *id,
                                     naula_refusal *refusal) {
    if (!is_revision_name(ref)) {
        return refuse_revision(ref, refusal);
    }
    if (stated_id == NULL) {
        return derived_id(repository, ref, id, refusal);
    }
    naula_status status = naula_id_parse(stated_id, strlen(stated_id), id, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    status = check_fork_exception(repository, ref, id, refusal);
    if (status != NAULA_OK) {
        naula_id_release(id);
    }
    return status;
}

naula_status naula_git_check_id_kept(const char *repository, const char *previous_tip, const char *previous_stated_id,
                                     const char *new_tip, const char *new_stated_id, naula_refusal *refusal) {
    naula_id previous;
    memset(&previous, 0, sizeof previous);
    previous.size = sizeof previous;
    naula_status status = naula_git_repository_id(repository, previous_tip, previous_stated_id, &previous, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    naula_id next;
    memset(&next, 0, sizeof next);
    next.size = sizeof next;
    status = naula_git_repository_id(repository, new_tip, new_stated_id, &next, refusal);
    if (status != NAULA_OK) {
        naula_id_release(&previous);
        return status;
    }
    int takes_fork_exception = previous_stated_id == NULL && new_stated_id != NULL;
    int kept = takes_fork_exception || naula_id_compare(&previous, &next) == 0;
    if (!kept) {
        naula_refuse(refusal, "id-changed", "keep the id, or state the fork exception in repo.json",
                     "the id was git:%s and would become git:%s", previous.commit, next.commit);
    }
    naula_id_release(&previous);
    naula_id_release(&next);
    return kept ? NAULA_OK : NAULA_REFUSED;
}

naula_status naula_git_fetch_commits(const char *repository, const char *url, const char *ref, naula_refusal *refusal) {
    if (!is_revision_name(ref)) {
        return refuse_revision(ref, refusal);
    }
    if (url == NULL || url[0] == '\0' || url[0] == '-') {
        naula_refuse(refusal, "git-url-invalid", "pass the repository's URL", "\"%s\" is not a repository URL",
                     url == NULL ? "" : url);
        return NAULA_MALFORMED;
    }
    const char *arguments[] = {"-c", "http.lowSpeedLimit=1", "-c", "http.lowSpeedTime=60", "fetch", "--quiet", "--no-tags",
                               "--filter=tree:0", "--end-of-options", url, ref, NULL};
    naula_run_result result;
    naula_status status = run_git_succeeding(repository, arguments, "fetch", &result, refusal);
    if (status == NAULA_OK) {
        naula_run_result_release(&result);
    }
    return status;
}
