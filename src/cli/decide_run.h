#ifndef NAULA_DECIDE_RUN_H
#define NAULA_DECIDE_RUN_H

#include <stddef.h>
#include <stdint.h>

#include "decide/decide_exchange.h"
#include "naula/status.h"

/** How long one script may take over every repo it is asked about. */
#define DECIDE_TIME_LIMIT_MILLISECONDS 10000u

/**
 * Runs the script's bytes over every subject in a process of its own. `answers` holds one for each, released by
 * decide_answers_release, and stays NULL without subjects, for which nothing is started. `settings_json` is a JSON
 * object, NULL for none. Whatever goes wrong is refused whole, naming the script, and the repo and line where one was
 * asked about: `script-failed`, `script-answer-invalid`, `script-out-of-time`, `script-out-of-memory`, `facts-unread`,
 * `cache-unsafe` where another user could reach what is asked, and for naula-decide itself
 * `decide-missing`, `decide-version` and `decide-failed`.
 *
 * The answers are raw: a text is whatever the script chose but a NUL, so it may hold `..`, a newline, a drive's letter or
 * bytes that are no UTF-8. Whoever uses one judges it first, before it is a path or a printed line; the layout does so for
 * a category.
 */
naula_status decide_run(const char *script_name, const uint8_t *script, size_t length, const char *settings_json,
                        const decide_subject *subjects, size_t count, decide_answer **answers, naula_refusal *refusal);

/** decide_run with the program at the full path `program` and a time limit of the caller's. */
naula_status decide_run_with(const char *program, uint64_t time_limit_milliseconds, const decide_question *question,
                             decide_answer **answers, naula_refusal *refusal);

#endif
