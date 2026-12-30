#include "run_batch_windows.h"

#include <stdio.h>
#include <string.h>

#include <windows.h>

#include "naula/memory.h"
#include "run_internal.h"
#include "wide_path.h"

/** What cmd.exe takes on one line, its end included. */
#define LONGEST_LINE 8191
#define SHELL_OPTIONS " /d /e:ON /v:OFF /s /c \""

static const char *const WORD_FIX =
    "leave the character out, start the program behind the batch file itself, or put the command into a script of the repo";

int run_is_batch(const wchar_t *program) {
    size_t length = wcslen(program);
    while (length > 0 && (program[length - 1] == L'.' || program[length - 1] == L' ')) {
        length--;
    }
    return length >= 4 && (_wcsnicmp(program + length - 4, L".bat", 4) == 0 ||
                           _wcsnicmp(program + length - 4, L".cmd", 4) == 0);
}

static int is_special(char character) {
    return (unsigned char)character < 32 || character == 127 || strchr("\"%!^&|<>", character) != NULL;
}

/** Characters no quotes are needed around; `=`, `,` and `;` part the words of a batch file as a space does. */
static int is_plain(char character) {
    return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
           (character >= '0' && character <= '9') || strchr("-_./\\:+@#", character) != NULL;
}

static naula_status refuse_word(const char *program, const char *word, char character, naula_refusal *refusal) {
    char name[32];
    if ((unsigned char)character < 32 || character == 127) {
        snprintf(name, sizeof name, "the character %d", (int)character);
    } else {
        snprintf(name, sizeof name, "%c", character);
    }
    naula_refuse_on_one_line(refusal, "run-batch-word", WORD_FIX,
                             "%s is a batch file, and the Windows shell that reads it could run %s in \"%.200s\" as a command", program,
                             name, word);
    return NAULA_REFUSED;
}

/** Appends the word in quotes where it needs them, the backslashes before the last one doubled as every program reads them. */
static int append_word(run_buffer *line, const char *word) {
    size_t length = strlen(word);
    size_t plain = 0;
    size_t backslashes = 0;
    while (plain < length && is_plain(word[plain])) {
        plain++;
    }
    if (length > 0 && plain == length) {
        return run_buffer_append(line, " ", 1) && run_buffer_append(line, word, length);
    }
    while (backslashes < length && word[length - 1 - backslashes] == '\\') {
        backslashes++;
    }
    return run_buffer_append(line, " \"", 2) && run_buffer_append(line, word, length) &&
           run_buffer_append(line, word + length - backslashes, backslashes) && run_buffer_append(line, "\"", 1);
}

static naula_status append_words(run_buffer *line, const char *const *arguments, naula_refusal *refusal) {
    for (size_t index = 1; arguments[index] != NULL; index++) {
        for (const char *character = arguments[index]; *character != '\0'; character++) {
            if (is_special(*character)) {
                return refuse_word(arguments[0], arguments[index], *character, refusal);
            }
        }
        if (!append_word(line, arguments[index])) {
            return NAULA_OUT_OF_MEMORY;
        }
    }
    return NAULA_OK;
}

/** @implNote The system's own folder is asked for it, since COMSPEC and PATH are anybody's to set. */
static wchar_t *find_shell(void) {
    static const wchar_t name[] = L"\\cmd.exe";
    UINT needed = GetSystemDirectoryW(NULL, 0);
    wchar_t *shell = needed == 0 ? NULL : naula_memory_allocate((needed + sizeof name / sizeof name[0]) * sizeof *shell);
    if (shell != NULL) {
        shell[GetSystemDirectoryW(shell, needed)] = L'\0';
        wcscat(shell, name);
    }
    return shell;
}

/** The file as a whole path with backslashes, no dot or space behind its name, for the caller to release. */
static naula_status find_whole_path(const wchar_t *program, const char *named, char **path, naula_refusal *refusal) {
    wchar_t whole[MAX_PATH];
    DWORD length = GetFullPathNameW(program, MAX_PATH, whole, NULL);
    int is_plain_path = length > 0 && length < MAX_PATH && wcschr(whole, L'%') == NULL && wcsncmp(whole, L"\\\\", 2) != 0;
    naula_status status = is_plain_path ? narrow_text(whole, path) : NAULA_REFUSED;
    if (status == NAULA_REFUSED) {
        naula_refuse_on_one_line(refusal, "run-batch-path", "move the repo or the program to another folder",
                                 "%s is a batch file at a path the Windows shell cannot be given: a long one, one on another machine or "
                                 "one with a percent sign",
                                 named);
    }
    return status;
}

static naula_status check_directory(const char *directory, const char *named, naula_refusal *refusal) {
    if (directory != NULL && (strncmp(directory, "\\\\", 2) == 0 || strncmp(directory, "//", 2) == 0)) {
        naula_refuse_on_one_line(refusal, "run-batch-directory", "give the folder a drive letter, or run it from one that has one",
                                 "%s is a batch file, which the Windows shell does not run in %s", named, directory);
        return NAULA_REFUSED;
    }
    return NAULA_OK;
}

static naula_status build_line(const char *shell, const char *path, const char *const *arguments, run_buffer *line,
                               naula_refusal *refusal) {
    if (!run_buffer_append(line, "\"", 1) || !run_buffer_append(line, shell, strlen(shell)) ||
        !run_buffer_append(line, "\"" SHELL_OPTIONS "\"", strlen("\"" SHELL_OPTIONS "\"")) ||
        !run_buffer_append(line, path, strlen(path)) ||
        !run_buffer_append(line, "\"", 1)) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = append_words(line, arguments, refusal);
    return status == NAULA_OK && !run_buffer_append(line, "\"", 1) ? NAULA_OUT_OF_MEMORY : status;
}

naula_status run_batch_command(const wchar_t *program, const char *const *arguments, const char *directory,
                               wchar_t **shell, wchar_t **line, naula_refusal *refusal) {
    char *path = NULL;
    char *narrow_shell = NULL;
    run_buffer text = {NULL, 0, 0};
    *line = NULL;
    *shell = find_shell();
    naula_status status = *shell == NULL ? NAULA_OUT_OF_MEMORY : check_directory(directory, arguments[0], refusal);
    if (status == NAULA_OK) {
        status = find_whole_path(program, arguments[0], &path, refusal);
    }
    if (status == NAULA_OK) {
        status = narrow_text(*shell, &narrow_shell);
    }
    if (status == NAULA_OK) {
        status = build_line(narrow_shell, path, arguments, &text, refusal);
    }
    if (status == NAULA_OK) {
        status = wide_text(text.bytes, line);
    }
    if (status == NAULA_OK && wcslen(*line) >= LONGEST_LINE) {
        naula_refuse_on_one_line(refusal, "run-batch-too-long", "give it fewer or shorter words",
                                 "%s is a batch file, and the Windows shell reads no line of more than %d characters", arguments[0],
                                 LONGEST_LINE);
        status = NAULA_REFUSED;
    }
    run_buffer_discard(&text);
    naula_memory_release(narrow_shell);
    naula_memory_release(path);
    if (status != NAULA_OK) {
        naula_memory_release(*line);
        naula_memory_release(*shell);
        *line = NULL;
        *shell = NULL;
    }
    return status;
}
