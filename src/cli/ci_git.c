#include "ci_git.h"

#include <string.h>

#include "cli.h"
#include "naula/git.h"

#define WORD_LIMIT 18

/** Whether a line of what git wrote reports an error: it then may have left something out and still exit with 0. */
static int reports_error(const char *text) {
    for (const char *line = text; line != NULL; line = strchr(line, '\n')) {
        line += *line == '\n';
        if (strncmp(line, "error: ", 7) == 0 || strncmp(line, "fatal: ", 7) == 0) {
            return 1;
        }
    }
    return 0;
}

/**
 * @implNote What starts a program here: the file monitor, whose empty name every git takes for none, where `false` is a
 * program to one before 2.36; a hook; and, for an index that leaves folders out, the transport to the repo a missing folder
 * is fetched from, which git before 2.45 stops for its protocol alone. The words git reports an error by are translated.
 */
static naula_status run_with(const char *repository, const char *const *arguments, const char *input, size_t length,
                             naula_run_result *result, naula_refusal *refusal) {
    static const char *const variables[] = {"GIT_ALLOW_PROTOCOL=none", "GIT_NO_LAZY_FETCH=1", "LC_ALL=C", NULL};
    const char *command[WORD_LIMIT] = {"-c", "core.fsmonitor=", "-c", "core.hooksPath=/dev/null",
                                       "-c", "core.longpaths=true"};
    size_t count = 6;
    for (size_t index = 0; arguments[index] != NULL && count + 1 < WORD_LIMIT; index++) {
        command[count++] = arguments[index];
    }
    command[count] = NULL;
    naula_status status =
        naula_git_run_with_variables(repository, command, variables, input, length, NULL, result, refusal);
    if (status == NAULA_OK && result->exit_code == 0 && reports_error(result->error)) {
        cli_git_refusal(arguments, result, refusal);
        naula_run_result_release(result);
        return NAULA_REFUSED;
    }
    return status;
}

naula_status ci_git_run(const char *repository, const char *const *arguments, naula_run_result *result,
                        naula_refusal *refusal) {
    return run_with(repository, arguments, NULL, 0, result, refusal);
}

naula_status ci_git_answer_to(const char *repository, const char *const *arguments, const char *input, size_t length,
                              naula_run_result *result, naula_refusal *refusal) {
    naula_status status = run_with(repository, arguments, input, length, result, refusal);
    if (status == NAULA_OK && result->exit_code != 0) {
        cli_git_refusal(arguments, result, refusal);
        naula_run_result_release(result);
        return NAULA_REFUSED;
    }
    return status;
}

naula_status ci_git_answer(const char *repository, const char *const *arguments, naula_run_result *result,
                           naula_refusal *refusal) {
    return ci_git_answer_to(repository, arguments, NULL, 0, result, refusal);
}
