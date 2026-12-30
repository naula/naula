#ifndef NAULA_RUN_BATCH_WINDOWS_H
#define NAULA_RUN_BATCH_WINDOWS_H

#include <wchar.h>

#include "naula/status.h"

/** Whether Windows runs the file by its command shell: a name that ends in .bat or .cmd, dots and spaces behind aside. */
int run_is_batch(const wchar_t *program);

/**
 * The shell and its command line that run the batch file `program` with the words after `arguments[0]`, each released
 * with naula_memory_release. A word the shell or the batch file could read as more than a word is refused with
 * `run-batch-word`, since no quoting holds for every batch file (CVE-2024-24576); `run-batch-path`, `run-batch-directory`
 * and `run-batch-too-long` say what else the shell cannot be given.
 */
naula_status run_batch_command(const wchar_t *program, const char *const *arguments, const char *directory,
                               wchar_t **shell, wchar_t **line, naula_refusal *refusal);

#endif
