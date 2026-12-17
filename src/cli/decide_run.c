#include "decide_run.h"

#include <string.h>

#include "cli.h"
#include "naula/json.h"
#include "naula/memory.h"
#include "naula/run.h"
#include "program_folder.h"
#include "scratch_folder.h"

#if defined(_WIN32)
#define DECIDE_PROGRAM "naula-decide.exe"
#else
#define DECIDE_PROGRAM "naula-decide"
#endif

#define SCRIPT_WORDS_LIMIT 500u
#define SCRIPT_FIX "correct the script or take it out of the decisions; nothing was changed"
#define INSTALL_FIX "install naula again, so that naula-decide of the same version lies beside it"

typedef struct failure_words {
    const char *code;
    const char *fix;
} failure_words;

static const failure_words words_of_failure[] = {
    [DECIDE_SCRIPT_FAILED] = {"script-failed", SCRIPT_FIX},
    [DECIDE_FACTS_UNREAD] = {"facts-unread", "run again once the host answers, or take the script out of the decisions"},
    [DECIDE_OUT_OF_MEMORY] = {"script-out-of-memory", SCRIPT_FIX},
    [DECIDE_ANSWER_INVALID] = {"script-answer-invalid", SCRIPT_FIX},
};

/**
 * How many bytes of the character at `at` a terminal would obey instead of showing: a control character, a line or
 * paragraph separator, or one that turns the direction of the text around it. 0 for any other.
 */
static size_t obeyed_length(const unsigned char *at) {
    if (at[0] < 0x20 || at[0] == 0x7F) {
        return 1;
    }
    if ((at[0] == 0xC2 && at[1] >= 0x80 && at[1] < 0xA0) || (at[0] == 0xD8 && at[1] == 0x9C)) {
        return 2;
    }
    int is_mark = at[0] == 0xE2 && at[1] == 0x80 && (at[2] == 0x8E || at[2] == 0x8F);
    int is_separator_or_override = at[0] == 0xE2 && at[1] == 0x80 && at[2] >= 0xA8 && at[2] <= 0xAE;
    int is_isolate = at[0] == 0xE2 && at[1] == 0x81 && at[2] >= 0xA6 && at[2] <= 0xA9;
    return is_mark || is_separator_or_override || is_isolate ? 3 : 0;
}

static int continues_character(char byte) {
    return ((unsigned char)byte & 0xC0u) == 0x80u;
}

/**
 * Makes words a stranger's script chose safe to print: cut short, on one line, and with nothing a terminal would obey.
 */
static void settle_words(char *words) {
    if (strlen(words) > SCRIPT_WORDS_LIMIT) {
        size_t end = SCRIPT_WORDS_LIMIT;
        while (end > 0 && continues_character(words[end])) {
            end--;
        }
        words[end] = '\0';
    }
    int is_text = naula_json_is_valid_utf8((const uint8_t *)words, strlen(words));
    for (char *cursor = words; !is_text && *cursor != '\0'; cursor++) {
        *cursor = ((unsigned char)*cursor & 0x80u) != 0 ? '?' : *cursor;
    }
    for (char *cursor = words; *cursor != '\0'; cursor++) {
        size_t obeyed = obeyed_length((const unsigned char *)cursor);
        if (obeyed > 0) {
            memset(cursor, '?', obeyed);
            cursor += obeyed - 1;
        }
    }
}

static naula_status refuse_failure(const decide_question *question, decide_verdict *verdict, naula_refusal *refusal) {
    const failure_words *words = &words_of_failure[verdict->failure];
    settle_words(verdict->message);
    if (verdict->subject < question->subject_count) {
        naula_refuse(refusal, words->code, words->fix, "the script %s failed at %s: %s", question->script_name,
                     question->subjects[verdict->subject].label, verdict->message);
    } else {
        naula_refuse(refusal, words->code, words->fix, "the script %s failed: %s", question->script_name,
                     verdict->message);
    }
    return NAULA_REFUSED;
}

static naula_status refuse_version(const char *program, naula_refusal *refusal) {
    naula_refuse(refusal, "decide-version", INSTALL_FIX, "%s is of another version than this naula", program);
    return NAULA_REFUSED;
}

static naula_status refuse_broken(const char *program, const decide_question *question, const char *what,
                                  naula_refusal *refusal) {
    naula_refuse(refusal, "decide-failed", INSTALL_FIX, "%s gave no answer for the script %s: %s", program,
                 question->script_name, what);
    return NAULA_REFUSED;
}

static naula_status refuse_exit(const char *program, const decide_question *question, naula_run_result *result,
                                naula_refusal *refusal) {
    if (result->exit_code == DECIDE_EXIT_OTHER_VERSION) {
        return refuse_version(program, refusal);
    }
    settle_words(result->error);
    char *what = cli_format("it ended with %d, saying \"%s\"", result->exit_code, result->error);
    naula_status status = what == NULL ? NAULA_OUT_OF_MEMORY : refuse_broken(program, question, what, refusal);
    naula_memory_release(what);
    return status;
}

static naula_status write_question(const cli_scratch *scratch, const decide_question *question, naula_refusal *refusal) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_status status = decide_question_write(question, &bytes, &length);
    if (status == NAULA_OK) {
        status = cli_scratch_write(scratch, DECIDE_QUESTION_FILE, bytes, length, refusal);
        naula_memory_release(bytes);
    }
    return status;
}

static naula_status read_verdict(const char *program, const cli_scratch *scratch, const decide_question *question,
                                 decide_verdict *verdict, naula_refusal *refusal) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_status status = cli_scratch_read(scratch, DECIDE_ANSWERS_FILE, &bytes, &length, refusal);
    if (status == NAULA_NOT_FOUND) {
        return refuse_broken(program, question, "it wrote none", refusal);
    }
    if (status != NAULA_OK) {
        return status;
    }
    status = decide_verdict_read(bytes, length, verdict);
    naula_memory_release(bytes);
    if (status == NAULA_REFUSED) {
        return refuse_version(program, refusal);
    }
    int answers_all = status == NAULA_OK && verdict->answer_count == question->subject_count;
    if (status == NAULA_MALFORMED || (status == NAULA_OK && verdict->failure == DECIDE_ANSWERED && !answers_all)) {
        decide_verdict_release(verdict);
        return refuse_broken(program, question, "what it wrote cannot be read", refusal);
    }
    return status;
}

static naula_status refuse_start(const char *program, uint64_t time_limit_milliseconds, const decide_question *question,
                                 naula_status status, naula_refusal *refusal) {
    if (status == NAULA_NOT_FOUND) {
        naula_refuse(refusal, "decide-missing", INSTALL_FIX, "naula-decide, which runs scripts, was looked for at %s",
                     program);
        return NAULA_REFUSED;
    }
    if (strcmp(refusal->code, "run-directory-too-long") == 0) {
        char detail[sizeof refusal->detail];
        memcpy(detail, refusal->detail, sizeof detail);
        naula_refuse(refusal, "cache-path-too-long", "name a folder with a shorter path with NAULA_CACHE", "%s", detail);
        return NAULA_REFUSED;
    }
    if (status == NAULA_TIMED_OUT) {
        naula_refuse(refusal, "script-out-of-time", SCRIPT_FIX,
                     "the script %s, asked about %zu %s, did not end within %llu ms and was stopped",
                     question->script_name, question->subject_count, question->subject_count == 1 ? "repo" : "repos",
                     (unsigned long long)time_limit_milliseconds);
        return NAULA_REFUSED;
    }
    return status;
}

/**
 * Starts naula-decide in the scratch folder, which holds the question, and waits for it.
 *
 * @implNote The lone `*` takes every variable out of its environment, a credential included; what Windows keeps is the
 * folder of each drive.
 */
static naula_status run_program(const char *program, uint64_t time_limit_milliseconds, const cli_scratch *scratch,
                                const decide_question *question, decide_verdict *verdict, naula_refusal *refusal) {
    const char *arguments[] = {program, NULL};
    const char *environment[] = {"*", NULL};
    naula_run_limits limits = {sizeof limits, time_limit_milliseconds, NULL, NULL};
    naula_run_result result;
    naula_status status = naula_run_limited(arguments, cli_scratch_path(scratch), environment, NULL, 0, &limits,
                                            &result, refusal);
    if (status != NAULA_OK) {
        return refuse_start(program, time_limit_milliseconds, question, status, refusal);
    }
    status = result.exit_code == DECIDE_EXIT_ANSWERED ? read_verdict(program, scratch, question, verdict, refusal)
                                                      : refuse_exit(program, question, &result, refusal);
    naula_run_result_release(&result);
    return status;
}

static naula_status ask_in_folder(const char *program, uint64_t time_limit_milliseconds, const cli_scratch *scratch,
                                  const decide_question *question, decide_answer **answers, naula_refusal *refusal) {
    decide_verdict verdict;
    memset(&verdict, 0, sizeof verdict);
    naula_status status = write_question(scratch, question, refusal);
    if (status == NAULA_OK) {
        status = run_program(program, time_limit_milliseconds, scratch, question, &verdict, refusal);
    }
    if (status != NAULA_OK) {
        return status;
    }
    if (verdict.failure != DECIDE_ANSWERED) {
        status = refuse_failure(question, &verdict, refusal);
    } else {
        *answers = verdict.answers;
        verdict.answers = NULL;
    }
    decide_verdict_release(&verdict);
    return status;
}

naula_status decide_run_with(const char *program, uint64_t time_limit_milliseconds, const decide_question *question,
                             decide_answer **answers, naula_refusal *refusal) {
    *answers = NULL;
    if (question->subject_count == 0) {
        return NAULA_OK;
    }
    char *cache = NULL;
    cli_scratch *scratch = NULL;
    naula_status status = cli_open_cache_place(&cache, refusal);
    if (status == NAULA_OK) {
        status = cli_scratch_open(cache, "decisions", &scratch, refusal);
    }
    if (status == NAULA_OK) {
        status = ask_in_folder(program, time_limit_milliseconds, scratch, question, answers, refusal);
    }
    cli_scratch_close(scratch);
    naula_memory_release(cache);
    return status;
}

naula_status decide_run(const char *script_name, const uint8_t *script, size_t length, const char *settings_json,
                        const decide_subject *subjects, size_t count, decide_answer **answers,
                        naula_refusal *refusal) {
    decide_question question = {script_name, script, length, settings_json == NULL ? "{}" : settings_json, subjects, count};
    char *folder = NULL;
    *answers = NULL;
    naula_status status = cli_program_folder(&folder, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    char *program = cli_join(folder, DECIDE_PROGRAM);
    naula_memory_release(folder);
    status = program == NULL ? NAULA_OUT_OF_MEMORY
                             : decide_run_with(program, DECIDE_TIME_LIMIT_MILLISECONDS, &question, answers, refusal);
    naula_memory_release(program);
    return status;
}
