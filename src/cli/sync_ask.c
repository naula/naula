#include "sync_ask.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "naula/memory.h"
#include "sync_decide.h"

#define ANSWER_SIZE 16

#if defined(NAULA_TEST_HOOKS)
/** NAULA_TEST_ANSWER is what a person at a terminal would type, since a test has none. */
static char *answer_of_test(void) {
    return cli_environment("NAULA_TEST_ANSWER");
}
#else
static char *answer_of_test(void) {
    return NULL;
}
#endif

static int is_someone_there(void) {
    char *answer = answer_of_test();
    int is_answered = answer != NULL;
    naula_memory_release(answer);
    return is_answered || cli_is_at_a_terminal();
}

naula_status sync_can_ask(const cli_arguments *arguments, naula_refusal *refusal) {
    if (arguments->dry_run || arguments->yes || is_someone_there()) {
        return NAULA_OK;
    }
    naula_refuse(refusal, "yes-needed", "run it at a terminal, or with --yes once naula sync --dry-run shows what you want",
                 "naula asks before it changes a host or the disk, and there is no terminal to ask at");
    return NAULA_REFUSED;
}

static void read_answer(char answer[ANSWER_SIZE]) {
    char *stated = answer_of_test();
    answer[0] = '\0';
    if (stated != NULL) {
        snprintf(answer, ANSWER_SIZE, "%s", stated);
    } else if (fgets(answer, ANSWER_SIZE, stdin) == NULL) {
        answer[0] = '\0';
    }
    naula_memory_release(stated);
    for (char *character = answer; *character != '\0'; character++) {
        *character = (char)tolower((unsigned char)*character);
    }
    answer[strcspn(answer, "\r\n")] = '\0';
}

naula_status sync_confirm(const cli_arguments *arguments, const sync_request *request, naula_refusal *refusal) {
    if (arguments->yes || request->changes == 0) {
        return NAULA_OK;
    }
    char answer[ANSWER_SIZE];
    fputs("Do all of this? [y/N] ", stdout);
    fflush(stdout);
    read_answer(answer);
    if (strcmp(answer, "y") == 0 || strcmp(answer, "yes") == 0) {
        return NAULA_OK;
    }
    naula_refuse(refusal, "not-confirmed", "run it again and answer y", "nothing was changed");
    return NAULA_REFUSED;
}

naula_status sync_preview(const cli_arguments *arguments, sync_request *request, naula_refusal *refusal) {
    naula_status status = sync_resume_unfinished(request, refusal);
    if (status != NAULA_OK || (arguments->yes && !sync_has_scripts(request))) {
        return status;
    }
    cli_arguments rehearsed = *arguments;
    cli_context context;
    rehearsed.dry_run = 1;
    status = cli_context_open(&rehearsed, &context, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    request->dry_run = 1;
    request->is_preview = 1;
    status = sync_run(&context, request, refusal);
    request->dry_run = 0;
    request->is_preview = 0;
    cli_context_close(&context);
    if (status == NAULA_REFUSED && request->is_previewed) {
        *refusal = cli_fresh_refusal();
        return NAULA_OK;
    }
    return status;
}

naula_status sync_run_asked(const cli_arguments *arguments, cli_context *context, sync_request *request,
                            naula_refusal *refusal) {
    if (arguments->dry_run) {
        return sync_run(context, request, refusal);
    }
    int was_held = request->root_held;
    naula_status status = was_held ? NAULA_OK : naula_root_hold(request->root, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    request->root_held = 1;
    status = sync_preview(arguments, request, refusal);
    if (status == NAULA_OK) {
        status = sync_confirm(arguments, request, refusal);
    }
    if (status == NAULA_OK) {
        status = sync_run(context, request, refusal);
    }
    request->root_held = was_held;
    if (!was_held) {
        naula_root_unhold();
    }
    return status;
}
