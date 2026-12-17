#ifndef NAULA_DECIDE_EXCHANGE_H
#define NAULA_DECIDE_EXCHANGE_H

#include <stddef.h>
#include <stdint.h>

#include "naula/status.h"

/**
 * What naula and naula-decide say to each other: one file each way in a folder of their own, naula-decide's working
 * folder. Each starts with DECIDE_EXCHANGE_VERSION and NAULA_DECIDE_VERSION, and every text is written behind its length,
 * so no text is ever read as anything else.
 *
 * @implNote naula states no version of its own, so NAULA_DECIDE_VERSION is the sha256 of all that decides what a script may
 * do and how: naula-decide's sources and its Lua. CMakeLists.txt gives the one of a build to both programs.
 */
#define DECIDE_EXCHANGE_VERSION 2u
#define DECIDE_QUESTION_FILE "question"
#define DECIDE_ANSWERS_FILE "answers"

/** naula-decide's exit codes: 0 says its answers file is whole, whether the script answered or failed. */
#define DECIDE_EXIT_ANSWERED 0
#define DECIDE_EXIT_FAILED 1
#define DECIDE_EXIT_OTHER_VERSION 3

/** The bytes of one text answer. */
#define DECIDE_ANSWER_LIMIT 4096u

/** The bytes of the whole answers file, which is also the most naula reads from any file. */
#define DECIDE_ANSWERS_LIMIT (16u * 1024u * 1024u)

#ifndef NAULA_DECIDE_VERSION
#error "NAULA_DECIDE_VERSION names the sources naula-decide was built from"
#endif

/** What the answers file holds beside its answers, and at most beside the text of each. */
#define DECIDE_ANSWERS_FRAME (49u + sizeof(NAULA_DECIDE_VERSION))
#define DECIDE_ANSWER_FRAME 17u

/** UNREAD is a fact that could not be had now: a script that touches it fails, since its silence is no answer. */
typedef enum decide_kind {
    DECIDE_FACT_TEXT = 1,
    DECIDE_FACT_LIST = 2,
    DECIDE_FACT_NUMBER = 3,
    DECIDE_FACT_FLAG = 4,
    DECIDE_FACT_UNREAD = 5
} decide_kind;

/** One member of `repo`. Only the member its `kind` names is read; a fact the host does not state is left out. */
typedef struct decide_fact {
    const char *name;
    const char *text;
    char *const *list;
    size_t list_count;
    int64_t number;
    int flag;
    decide_kind kind;
} decide_fact;

/** One repo a script is asked about; `label` names it to a person and never reaches the script. */
typedef struct decide_subject {
    const char *label;
    const decide_fact *facts;
    size_t fact_count;
} decide_subject;

typedef enum decide_answer_kind { DECIDE_NOTHING = 0, DECIDE_TEXT = 1, DECIDE_YES = 2, DECIDE_NO = 3 } decide_answer_kind;

/** `text` is set for DECIDE_TEXT alone, and may hold anything but a NUL: whoever uses it judges it. */
typedef struct decide_answer {
    decide_answer_kind kind;
    char *text;
} decide_answer;

/** `script` need not end in a NUL; `settings` is a JSON object's text. */
typedef struct decide_question {
    const char *script_name;
    const uint8_t *script;
    size_t script_length;
    const char *settings;
    const decide_subject *subjects;
    size_t subject_count;
} decide_question;

typedef enum decide_failure {
    DECIDE_ANSWERED = 0,
    DECIDE_SCRIPT_FAILED = 1,
    DECIDE_FACTS_UNREAD = 2,
    DECIDE_OUT_OF_MEMORY = 3,
    DECIDE_ANSWER_INVALID = 4
} decide_failure;

/** The subject of a verdict that failed before any was asked about. */
#define DECIDE_NO_SUBJECT SIZE_MAX

/**
 * What became of a question: one answer for each subject, or with a `failure` none at all, the `subject` it came at and a
 * `message`, which holds the script's own words. Release with decide_verdict_release.
 */
typedef struct decide_verdict {
    decide_failure failure;
    size_t subject;
    char *message;
    decide_answer *answers;
    size_t answer_count;
} decide_verdict;

void decide_answers_release(decide_answer *answers, size_t count);
void decide_verdict_release(decide_verdict *verdict);

/** The question as the file's bytes, released with naula_memory_release. */
naula_status decide_question_write(const decide_question *question, uint8_t **bytes, size_t *length);

/**
 * Reads a question whose texts stay in `bytes`, which must outlive it. NAULA_REFUSED is a question of another version
 * and NAULA_MALFORMED one that cannot be read. Release with decide_question_release.
 */
naula_status decide_question_read(const uint8_t *bytes, size_t length, decide_question *question);
void decide_question_release(decide_question *question);

naula_status decide_verdict_write(const decide_verdict *verdict, uint8_t **bytes, size_t *length);

/** As decide_question_read, the verdict owning its texts. An answer over a limit is malformed. */
naula_status decide_verdict_read(const uint8_t *bytes, size_t length, decide_verdict *verdict);

#endif
