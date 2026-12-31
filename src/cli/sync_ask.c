#include "sync_ask.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "disk.h"
#include "naula/memory.h"

#define ANSWER_SIZE 16

#if defined(NAULA_TEST_HOOKS)
/** NAULA_TEST_ANSWER is what a person at a terminal would type, since a test has none. */
static char *answer_of_test(void) {
    return cli_environment("NAULA_TEST_ANSWER");
}

/** NAULA_TEST_TERMINAL has the run read what its input holds, as one at a terminal does. */
static int is_at_a_terminal(void) {
    char *stated = cli_environment("NAULA_TEST_TERMINAL");
    int is_stated = stated != NULL;
    naula_memory_release(stated);
    return is_stated || cli_is_at_a_terminal();
}

/**
 * Puts NAULA_TEST_AFTER_ANSWER_FROM in the place of NAULA_TEST_AFTER_ANSWER_TO, or without the first removes the link
 * there, a change nobody was shown.
 */
static void change_something_for_test(void) {
    char *from = cli_environment("NAULA_TEST_AFTER_ANSWER_FROM");
    char *to = cli_environment("NAULA_TEST_AFTER_ANSWER_TO");
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_refusal ignored = cli_fresh_refusal();
    char *name = to == NULL ? NULL : strrchr(to, '/');
    unsigned long error = 0;
    if (from == NULL && name != NULL) {
        *name = '\0';
        disk_link_remove(to, name + 1, DISK_FOR_NAULA_FILE, &error);
    } else if (name != NULL && cli_read_file(from, &bytes, &length, &ignored) == NAULA_OK) {
        *name = '\0';
        disk_file_replace(to, name + 1, bytes, length, DISK_FOR_NAULA_FILE, &error);
        cli_test_forge_read_again();
    }
    naula_memory_release(bytes);
    naula_memory_release(to);
    naula_memory_release(from);
}
#else
static char *answer_of_test(void) {
    return NULL;
}

static int is_at_a_terminal(void) {
    return cli_is_at_a_terminal();
}

static void change_something_for_test(void) {
}
#endif

static int is_someone_there(void) {
    char *answer = answer_of_test();
    int is_answered = answer != NULL;
    naula_memory_release(answer);
    return is_answered || is_at_a_terminal();
}

naula_status sync_can_ask(const cli_arguments *arguments, naula_refusal *refusal) {
    if (arguments->dry_run || arguments->yes || is_someone_there()) {
        return NAULA_OK;
    }
    naula_refuse(refusal, "yes-needed", "run it at a terminal, or with --yes, which answers beforehand",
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

static naula_status refuse_unconfirmed(const sync_request *request, naula_refusal *refusal) {
    static const char *const FIX = "run it again and answer y";
    if (request->finished_changes == 0) {
        naula_refuse(refusal, "not-confirmed", FIX, "nothing was changed");
    } else {
        naula_refuse(refusal, "not-confirmed", FIX,
                     "the run that stopped partway before this one was finished first, %zu change%s, each named above; "
                     "nothing else was changed",
                     request->finished_changes, request->finished_changes == 1 ? "" : "s");
    }
    return NAULA_REFUSED;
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
    return refuse_unconfirmed(request, refusal);
}

naula_status sync_preview(const cli_arguments *arguments, sync_request *request, naula_refusal *refusal) {
    naula_status status = sync_resume_unfinished(request, refusal);
    if (status != NAULA_OK || arguments->yes) {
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
        change_something_for_test();
        status = sync_run(context, request, refusal);
    }
    request->root_held = was_held;
    if (!was_held) {
        naula_root_unhold();
    }
    return status;
}
