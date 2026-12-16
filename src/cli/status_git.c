#include "status_git.h"

#include <string.h>

#include "cli.h"
#include "naula/git.h"
#include "naula/memory.h"

#define ANSWER_LIMIT_MILLISECONDS (60u * 1000u)
#define ARGUMENT_LIMIT 30

#if defined(_WIN32)
#define LIST_SEPARATOR ';'
#else
#define LIST_SEPARATOR ':'
#endif

int status_git_can_stay(const char *folder) {
    return strchr(folder, LIST_SEPARATOR) == NULL && strrchr(folder, '/') != NULL;
}

/** The folder above `folder` as the one git looks no higher than; a removal of the variable where there is none. */
static char *ceiling_above(const char *folder) {
    const char *slash = strrchr(folder, '/');
    if (!status_git_can_stay(folder)) {
        return naula_memory_duplicate_text("GIT_CEILING_DIRECTORIES");
    }
    size_t length = (size_t)(slash - folder);
    int is_top = length == 0 || folder[length - 1] == ':';
    return cli_format("GIT_CEILING_DIRECTORIES=%.*s", (int)(is_top ? length + 1 : length), folder);
}

/** git's environment as every naula command gives it, with `ceiling` in the place of the variable it removes. */
static void fill_environment(naula_git_environment_entries *environment, const char *ceiling) {
    naula_git_environment(environment);
    size_t count = 0;
    for (; environment->list[count] != NULL; count++) {
        if (strcmp(environment->list[count], "GIT_CEILING_DIRECTORIES") == 0) {
            environment->list[count] = ceiling;
        }
    }
    if (count + 1 < sizeof environment->list / sizeof environment->list[0]) {
        environment->list[count] = "GIT_NO_LAZY_FETCH=1";
        environment->list[count + 1] = NULL;
    }
}

static const char *after(const char *text, const char *prefix) {
    size_t length = strlen(prefix);
    return strncmp(text, prefix, length) == 0 ? text + length : text;
}

static char *first_line(const char *error) {
    const char *line = after(after(error, "fatal: "), "error: ");
    size_t length = strcspn(line, "\r\n");
    return length == 0 ? naula_memory_duplicate_text("git failed and did not say why")
                       : cli_format("%.*s", (int)length, line);
}

static char *why_not_run(naula_status status, const naula_refusal *refusal) {
    return status == NAULA_TIMED_OUT ? cli_format("git took longer than %u seconds", ANSWER_LIMIT_MILLISECONDS / 1000u)
                                     : naula_memory_duplicate_text(refusal->detail);
}

naula_status status_git_with_input(const char *folder, const char *const *arguments, const char *input, size_t length,
                                   int tolerated, naula_run_result *result, char **reason) {
    const char *all[ARGUMENT_LIMIT + 9] = {"git", "--no-optional-locks", "-c", "core.fsmonitor=false",
                                           "-c",  "log.showSignature=false", "-c", "protocol.allow=never"};
    size_t count = 8;
    for (size_t index = 0; arguments[index] != NULL && index < ARGUMENT_LIMIT; index++) {
        all[count++] = arguments[index];
    }
    all[count] = NULL;
    naula_run_limits limits = {sizeof limits, ANSWER_LIMIT_MILLISECONDS, NULL, NULL};
    naula_refusal refusal = cli_fresh_refusal();
    memset(result, 0, sizeof *result);
    *reason = NULL;
    char *ceiling = ceiling_above(folder);
    naula_git_environment_entries environment;
    fill_environment(&environment, ceiling);
    naula_status status = ceiling == NULL ? NAULA_OUT_OF_MEMORY
                                          : naula_run_limited(all, folder, environment.list, input, length, &limits,
                                                              result, &refusal);
    naula_memory_release(ceiling);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (status != NAULA_OK) {
        *reason = why_not_run(status, &refusal);
        return *reason == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    if (result->exit_code == 0 || result->exit_code == tolerated) {
        return NAULA_OK;
    }
    *reason = first_line(result->error);
    naula_run_result_release(result);
    memset(result, 0, sizeof *result);
    return *reason == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

naula_status status_git(const char *folder, const char *const *arguments, naula_run_result *result, char **reason) {
    return status_git_with_input(folder, arguments, NULL, 0, 0, result, reason);
}
