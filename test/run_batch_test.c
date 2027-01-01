#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "check.h"
#include "naula/run.h"

#ifndef NAULA_TEST_SCRATCH
#error "NAULA_TEST_SCRATCH names the folder the batch files of this test are written in"
#endif

#define BATCH NAULA_TEST_SCRATCH "/batch file/tool.bat"
#define CANARY NAULA_TEST_SCRATCH "/canary"

static const char *own_program;

static void write_file(const char *path, const char *text) {
    FILE *file = fopen(path, "wb");
    CHECK(file != NULL && fputs(text, file) >= 0 && fclose(file) == 0);
}

/** Hands its words on as npm.cmd and gradlew.bat do, once more through `call`, and once taken out of their quotes. */
static void write_batch(const char *path) {
    char text[4096];
    snprintf(text, sizeof text,
             "@echo off\r\nsetlocal\r\n\"%s\" --print %%*\r\ncall :again %%*\r\nset \"WORD=%%~1\"\r\n"
             "if \"%%WORD%%\"==\"never\" echo never\r\nexit /b 7\r\n:again\r\n\"%s\" --print %%*\r\nexit /b 0\r\n",
             own_program, own_program);
    write_file(path, text);
}

static int print_words(int count, char **values) {
    _setmode(_fileno(stdout), _O_BINARY);
    for (int index = 2; index < count; index++) {
        printf("[%s]\n", values[index]);
    }
    return 0;
}

/** Runs the batch file with `words`; each arrives as written both times, or the run is refused before anything starts. */
static void arrives(const char *first, const char *second, int is_refusal_wanted) {
    const char *arguments[] = {BATCH, first, second, NULL};
    char wanted[4096];
    naula_run_result result;
    naula_refusal refusal;
    snprintf(wanted, sizeof wanted, "[%s]\n[%s]\n[%s]\n[%s]\n", first, second, first, second);
    naula_status status = naula_run(arguments, NULL, NULL, &result, &refusal);
    int is_right = is_refusal_wanted ? status == NAULA_REFUSED && strcmp(refusal.code, "run-batch-word") == 0
                                     : status == NAULA_OK && result.exit_code == 7 && strcmp(result.output, wanted) == 0;
    if (!is_right) {
        fprintf(stderr, "[%s] [%s]: status %d %s, wanted %s, got\n%s\n", first, second, (int)status,
                status == NAULA_OK ? "" : refusal.code, is_refusal_wanted ? "a refusal" : wanted,
                status == NAULA_OK ? result.output : "");
        check_failures++;
    }
    if (_access(CANARY, 0) == 0) {
        fprintf(stderr, "[%s] [%s] ran a command of its own\n", first, second);
        check_failures++;
        remove(CANARY);
    }
    if (status == NAULA_OK) {
        naula_run_result_release(&result);
    }
}

static void harmless_words_arrive_as_written(void) {
    static const char *const words[] = {
        "test",       "-Dmode=fast", "a b",       "",          "a,b;c",  "C:\\a b\\",    "C:\\a\\", "\\\\", "a\\\\ b\\\\",
        "(x86)",      "it's",        "--x=[1,2]", "{a}",       "*.txt",  "?",            "~$#@+:",  "`a`",  "/c",
        " ",          "  a  ",       "=",         "NUL"};
    for (size_t index = 0; index < sizeof words / sizeof words[0]; index++) {
        arrives(words[index], "last", 0);
        arrives("first", words[index], 0);
    }
}

static void hostile_words_are_refused(void) {
    static const char *const words[] = {
        "\"&echo x>\"" CANARY "\"&\"", "&echo x>" CANARY, "|echo x>" CANARY, "a\necho x>" CANARY, "a\r\necho x>" CANARY,
        "%CMDCMDLINE:~-1%&echo x>" CANARY, "%PATH%", "%%cd:~,%", "^&echo x>" CANARY, "a^", "!PATH!", "<" CANARY,
        ">" CANARY, "\\\"&echo x>" CANARY, "\"", "a\tb", "\x1a", "\x7f"};
    for (size_t index = 0; index < sizeof words / sizeof words[0]; index++) {
        arrives(words[index], "last", 1);
        arrives("first", words[index], 1);
    }
}

/** No character is only believed to be harmless: each one stands alone, inside a word, and before the closing quote. */
static void every_character_arrives_or_is_refused(void) {
    for (int character = 1; character < 128; character++) {
        char alone[2] = {(char)character, '\0'};
        char inside[8];
        int is_hostile = character < 32 || character == 127 || strchr("\"%!^&|<>", character) != NULL;
        snprintf(inside, sizeof inside, "a %cb %c", character, character);
        arrives(alone, inside, is_hostile);
    }
}

static void write_telling_batch(const char *path) {
    write_file(path, "@echo off\r\necho %CMDCMDLINE%\r\necho [!OS!]\r\necho [%~1][%~2]\r\n");
}

/** Without /d a command the registry names would run first, and with /v:ON a batch file would read `!` as it never does. */
static void the_shell_starts_with_nothing_of_the_machines_own(void) {
    static const char *const words[] = {"a,b", "a;b", "a=b", ",", ";", "="};
    write_telling_batch(NAULA_TEST_SCRATCH "/tell.bat");
    for (size_t index = 0; index < sizeof words / sizeof words[0]; index++) {
        const char *arguments[] = {NAULA_TEST_SCRATCH "/tell.bat", words[index], "last", NULL};
        char wanted[64];
        naula_run_result result;
        naula_refusal refusal;
        snprintf(wanted, sizeof wanted, "\r\n[!OS!]\r\n[%s][last]\r\n", words[index]);
        CHECK(naula_run(arguments, NULL, NULL, &result, &refusal) == NAULA_OK);
        if (strstr(result.output, wanted) == NULL || strstr(result.output, "cmd.exe\" /d ") == NULL) {
            fprintf(stderr, "wanted /d and %s, got\n%s\n", wanted, result.output);
            check_failures++;
        }
        naula_run_result_release(&result);
    }
}

static void expect_refused(const char *program, const char *word, const char *directory, const char *code) {
    const char *arguments[] = {program, word, NULL};
    naula_run_result result;
    naula_refusal refusal;
    CHECK(naula_run(arguments, directory, NULL, &result, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, code, program);
}

static void a_name_windows_takes_for_a_batch_file_is_one(void) {
    write_batch(NAULA_TEST_SCRATCH "/upper.CMD");
    expect_refused(NAULA_TEST_SCRATCH "/upper.CMD", "&", NULL, "run-batch-word");
    expect_refused(BATCH ".", "&", NULL, "run-batch-word");
    expect_refused(BATCH " ", "&", NULL, "run-batch-word");
    expect_refused(BATCH ". .", "&", NULL, "run-batch-word");
}

static void what_the_shell_cannot_be_given_is_refused(void) {
    static char long_word[9000];
    memset(long_word, 'a', sizeof long_word - 1);
    write_batch(NAULA_TEST_SCRATCH "/50%PATH%.bat");
    expect_refused(NAULA_TEST_SCRATCH "/50%PATH%.bat", "a", NULL, "run-batch-path");
    expect_refused(BATCH, long_word, NULL, "run-batch-too-long");
    expect_refused(BATCH, "a", "\\\\localhost\\nowhere", "run-batch-directory");
}

/** In a folder whose name the shell would read, an ampersand among it, the file still runs. */
static void a_folder_with_special_characters_is_only_a_name(void) {
    const char *arguments[] = {NAULA_TEST_SCRATCH "/a & b (c)^/tool.bat", "x", NULL};
    naula_run_result result;
    naula_refusal refusal;
    _mkdir(NAULA_TEST_SCRATCH "/a & b (c)^");
    write_batch(arguments[0]);
    CHECK(naula_run(arguments, NULL, NULL, &result, &refusal) == NAULA_OK);
    CHECK(result.exit_code == 7);
    check_text(result.output, "[x]\n[x]\n", "a batch file in such a folder");
    naula_run_result_release(&result);
}

static int show(char **arguments) {
    int exit_code = 0;
    naula_refusal refusal = {sizeof refusal, "", "", NULL};
    if (naula_run_shown((const char *const *)arguments, NULL, NULL, &exit_code, &refusal) != NAULA_OK) {
        puts(refusal.code);
        return 99;
    }
    return exit_code;
}

static void expect_shown(const char *program, const char *path, int exit_code, const char *output) {
    const char *arguments[] = {own_program, "--show", program, "a b", NULL};
    char variable[8192];
    snprintf(variable, sizeof variable, "PATH=%s", path);
    const char *environment[] = {variable, NULL};
    naula_run_result result;
    naula_refusal refusal;
    CHECK(naula_run(arguments, NULL, environment, &result, &refusal) == NAULA_OK);
    if (result.exit_code != exit_code || strstr(result.output, output) == NULL) {
        fprintf(stderr, "%s: ended with %d, %s\n", program, result.exit_code, result.output);
        check_failures++;
    }
    naula_run_result_release(&result);
}

/** The first folder of PATH that has the program in any form wins, as in the shell a person types it in. */
static void a_shown_program_is_found_by_its_name_alone(void) {
    static const char *const first = NAULA_TEST_SCRATCH "/first";
    static const char *const second = NAULA_TEST_SCRATCH "/second";
    char both[2048];
    _mkdir(first);
    _mkdir(second);
    write_file(NAULA_TEST_SCRATCH "/first/invented", "#!/bin/sh\nexit 1\n");
    write_file(NAULA_TEST_SCRATCH "/first/invented.cmd", "@exit /b 11\r\n");
    write_file(NAULA_TEST_SCRATCH "/second/invented.bat", "@exit /b 12\r\n");
    write_file(NAULA_TEST_SCRATCH "/second/invented1.2.bat", "@exit /b 13\r\n");
    snprintf(both, sizeof both, "%s;;%s", first, second);
    expect_shown("invented", both, 11, "");
    expect_shown("invented", second, 12, "");
    expect_shown("invented.bat", both, 12, "");
    expect_shown("invented1.2", both, 13, "");
    expect_shown(NAULA_TEST_SCRATCH "/first/invented", second, 11, "");
    expect_shown("invented2", both, 99, "program-not-found");
}

static void a_shown_program_is_never_found_from_the_current_folder(void) {
    static const char *const paths[] = {";C:\\Windows", "C:\\Windows;;C:\\Windows", ".", "../first;C:\\Windows"};
    char before[1024];
    CHECK(_getcwd(before, sizeof before) != NULL && _chdir(NAULA_TEST_SCRATCH "/first") == 0);
    for (size_t index = 0; index < sizeof paths / sizeof paths[0]; index++) {
        expect_shown("invented", paths[index], 99, "program-not-found");
    }
    CHECK(_chdir(before) == 0);
}

static void a_collected_program_is_never_a_batch_file_nobody_named(void) {
    const char *arguments[] = {"invented", NULL};
    const char *path = NAULA_TEST_SCRATCH "/first";
    static char before[32767];
    naula_run_result result;
    naula_refusal refusal;
    snprintf(before, sizeof before, "%s", getenv("PATH"));
    _putenv_s("PATH", path);
    CHECK(naula_run(arguments, NULL, NULL, &result, &refusal) == NAULA_NOT_FOUND);
    _putenv_s("PATH", before);
}

#define INSTALLATION NAULA_TEST_SCRATCH "/installed git"

static void copy_own_program(const char *path) {
    CHECK(CopyFileA(own_program, path, FALSE) != 0);
}

static int tell_start(const char *program) {
    const char *path = getenv("PATH");
    _setmode(_fileno(stdout), _O_BINARY);
    printf("%s\n%s\n%s\n", program, GetConsoleWindow() == NULL && GetConsoleCP() == 0 ? "no console" : "a console", path);
    return 0;
}

/** Starts `git` with `folder` alone on PATH; what it tells holds each of `wanted`. */
static void expect_start(const char *folder, const char *const *environment, const char *const *wanted) {
    const char *arguments[] = {"git", "--tell-start", NULL};
    static char before[32767];
    naula_run_result result;
    naula_refusal refusal;
    snprintf(before, sizeof before, "%s", getenv("PATH"));
    _putenv_s("PATH", folder);
    naula_status status = naula_run(arguments, NULL, environment, &result, &refusal);
    _putenv_s("PATH", before);
    CHECK(status == NAULA_OK);
    for (; status == NAULA_OK && *wanted != NULL; wanted++) {
        if (strstr(result.output, *wanted) == NULL) {
            fprintf(stderr, "from %s: \"%s\" is missing in\n%s\n", folder, *wanted, result.output);
            check_failures++;
        }
    }
    if (status == NAULA_OK) {
        naula_run_result_release(&result);
    }
}

static void git_itself_is_started_in_place_of_its_launcher(void) {
    static const char *const folders[] = {INSTALLATION "/cmd", INSTALLATION "/bin", INSTALLATION "/mingw64/bin"};
    static const char *const own_path[] = {"PATH=C:\\own", NULL};
    static const char *const keeps_own_path[] = {"no console\n", "\nC:\\own", NULL};
    _mkdir(INSTALLATION);
    _mkdir(INSTALLATION "/mingw64");
    _mkdir(INSTALLATION "/usr");
    _mkdir(INSTALLATION "/usr/bin");
    for (size_t index = 0; index < sizeof folders / sizeof folders[0]; index++) {
        char program[1024];
        _mkdir(folders[index]);
        snprintf(program, sizeof program, "%s/git.exe", folders[index]);
        copy_own_program(program);
    }
    for (size_t index = 0; index < sizeof folders / sizeof folders[0]; index++) {
        char path[2048];
        snprintf(path, sizeof path, "\n%s\\mingw64\\bin;%s\\usr\\bin;%s", INSTALLATION, INSTALLATION, folders[index]);
        const char *wanted[] = {"\\mingw64\\bin\\git.exe\n", "no console\n", path, NULL};
        expect_start(folders[index], NULL, wanted);
        expect_start(folders[index], own_path, keeps_own_path);
    }
}

static void another_git_is_started_as_it_is_found(void) {
    static const char *const wanted[] = {"other git/cmd", "a console\n", "\n" NAULA_TEST_SCRATCH "/other git/cmd", NULL};
    _mkdir(NAULA_TEST_SCRATCH "/other git");
    _mkdir(NAULA_TEST_SCRATCH "/other git/cmd");
    copy_own_program(NAULA_TEST_SCRATCH "/other git/cmd/git.exe");
    expect_start(NAULA_TEST_SCRATCH "/other git/cmd", NULL, wanted);
}

int main(int count, char **values) {
    own_program = values[0];
    if (count > 1 && strcmp(values[1], "--tell-start") == 0) {
        char program[1024];
        GetModuleFileNameA(NULL, program, sizeof program);
        return tell_start(program);
    }
    if (count > 1 && strcmp(values[1], "--print") == 0) {
        return print_words(count, values);
    }
    if (count > 2 && strcmp(values[1], "--show") == 0) {
        return show(values + 2);
    }
    _mkdir(NAULA_TEST_SCRATCH);
    _mkdir(NAULA_TEST_SCRATCH "/batch file");
    write_batch(BATCH);
    harmless_words_arrive_as_written();
    hostile_words_are_refused();
    every_character_arrives_or_is_refused();
    the_shell_starts_with_nothing_of_the_machines_own();
    a_name_windows_takes_for_a_batch_file_is_one();
    what_the_shell_cannot_be_given_is_refused();
    a_folder_with_special_characters_is_only_a_name();
    a_shown_program_is_found_by_its_name_alone();
    a_shown_program_is_never_found_from_the_current_folder();
    a_collected_program_is_never_a_batch_file_nobody_named();
    git_itself_is_started_in_place_of_its_launcher();
    another_git_is_started_as_it_is_found();
    return check_summary("run_batch_test");
}
