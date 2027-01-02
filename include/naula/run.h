#ifndef NAULA_RUN_H
#define NAULA_RUN_H

#include <stddef.h>
#include <stdint.h>

#include "naula/status.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * What a finished program wrote: `output` is its standard output and `error` its standard error, both NUL-terminated
 * and owned by the result. First shape ends at `error`.
 */
typedef struct naula_run_result {
    uint32_t size;
    int exit_code;
    char *output;
    size_t output_length;
    char *error;
} naula_run_result;

/**
 * Runs `arguments[0]` with the NULL-terminated `arguments`, found on PATH, in `directory` (NULL keeps the caller's),
 * and waits for it, standard input empty. `environment` is NULL or a NULL-terminated list of `NAME=value` entries
 * the child sees on top of this process's environment, replacing a variable of the same name; a value may be empty.
 * An entry without `=` removes that variable instead, and one ending in `*` every variable whose name starts with
 * the text before the `*`.
 * On Windows the folder of each drive, an entry whose name starts with `=`, stays whatever is removed. The program gets the
 * three standard handles and no other this process holds.
 * The program is looked for on PATH only, and there in no folder read from the current directory: an empty or relative
 * entry is passed over. No shell is involved, so an argument reaches the program as written, and no
 * console window opens, nor a dialog of Windows about a file that is no program. NAULA_NOT_FOUND with code `program-not-found` says the program does not exist; a program
 * that ran and failed is NAULA_OK with its `exit_code`. Release the result with naula_run_result_release.
 *
 * On Windows the git.exe a Git for Windows installation has on PATH only starts another one of it, so that one is started
 * in its place, with the same two folders in front of PATH unless `environment` names a PATH, and without any console.
 *
 * A batch file is the one exception, since Windows runs it by its shell alone: a word that holds a character the shell
 * could take for more than itself, one of " % ! ^ & | < > and the control characters, is refused with `run-batch-word`.
 */
naula_status naula_run(const char *const *arguments, const char *directory, const char *const *environment,
                       naula_run_result *result, naula_refusal *refusal);

/**
 * naula_run with `input_length` bytes of `input` on the program's standard input, then end of file; NULL `input` is
 * naula_run. Input over NAULA_RUN_INPUT_LIMIT is refused as `run-input-too-large`, since it is written before the
 * program starts and must fit the pipe whatever the system.
 */
naula_status naula_run_with_input(const char *const *arguments, const char *directory,
                                  const char *const *environment, const char *input, size_t input_length,
                                  naula_run_result *result, naula_refusal *refusal);

#define NAULA_RUN_INPUT_LIMIT 4096

/**
 * What stops a run early. A program still running `time_limit_milliseconds` after it started (0 for no limit), or
 * one whose `keep_going` answers 0 when asked, every few milliseconds while it runs, is stopped together with every
 * program it started: NAULA_TIMED_OUT `run-timed-out` or NAULA_REFUSED `run-stopped`, its output discarded. A program
 * seen ending at or past its time limit ran past it too and is refused the same way, however soon after the last
 * check it ended.
 * First shape ends at `context`.
 */
typedef struct naula_run_limits {
    uint32_t size;
    uint64_t time_limit_milliseconds;
    int (*keep_going)(void *context);
    void *context;
} naula_run_limits;

/** naula_run_with_input under `limits`; NULL `limits` is naula_run_with_input. */
naula_status naula_run_limited(const char *const *arguments, const char *directory, const char *const *environment,
                               const char *input, size_t input_length, const naula_run_limits *limits,
                               naula_run_result *result, naula_refusal *refusal);

/**
 * naula_run for a program whose output a person follows: what it writes goes to this process's own standard output and
 * error as it writes it, so nothing is collected and a terminal is still one to the program. Its standard input is
 * empty, and it ends with this process on an interrupt from the terminal. On POSIX a signal that would end this process is
 * passed on and the program waited for, and `exit_code` is then never 0; one call at a time. NAULA_OK is any program that ran, with how it
 * ended in `exit_code`: on POSIX 128 and the signal for one a signal ended. Flush this process's own output first.
 *
 * On Windows the program is found as the shell a person types it in finds it, by its name alone: `npm` as npm.cmd and
 * `./gradlew` as gradlew.bat, where naula_run finds only a program. It is looked for on the PATH `environment` names, where it
 * names one, as on POSIX.
 */
naula_status naula_run_shown(const char *const *arguments, const char *directory, const char *const *environment,
                             int *exit_code, naula_refusal *refusal);

void naula_run_result_release(naula_run_result *result);

#ifdef __cplusplus
}
#endif

#endif
