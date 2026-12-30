#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#include <signal.h>
#include <unistd.h>
#include <utime.h>
#else
#include <sys/utime.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>

static int write_file(const char *path, const char *text) {
    FILE *file = fopen(path, "wb");
    return file == NULL || fputs(text, file) < 0 || fclose(file) != 0;
}

/** Writes the file and gives it back the time it had, so with a text of the same length nothing but its bytes tells. */
static int rewrite_file(const char *path, const char *text) {
#if defined(_WIN32)
    struct _stat before;
    struct _utimbuf times;
    int failed = _stat(path, &before) != 0 || write_file(path, text);
    times.actime = before.st_atime;
    times.modtime = before.st_mtime;
    return failed || _utime(path, &times) != 0;
#else
    struct stat before;
    struct utimbuf times;
    int failed = stat(path, &before) != 0 || write_file(path, text);
    times.actime = before.st_atime;
    times.modtime = before.st_mtime;
    return failed || utime(path, &times) != 0;
#endif
}

#if !defined(_WIN32)
extern char **environ;
#endif

static int print_environment(void) {
    for (char **entry = environ; *entry != NULL; entry++) {
        printf("%s\n", *entry);
    }
    return 0;
}

static int show_file(const char *path) {
    FILE *file = fopen(path, "rb");
    int character = EOF;
    while (file != NULL && (character = fgetc(file)) != EOF) {
        putchar(character);
    }
    return file == NULL || fclose(file) != 0;
}

#if !defined(_WIN32)
static volatile sig_atomic_t was_told;

static void note(int number) {
    (void)number;
    was_told = 1;
}

/** Becomes the program `values` names, in a process group of its own, so what is sent to the group stays with it. */
static int run_in_own_group(char **values) {
    if (setpgid(0, 0) != 0) {
        return 98;
    }
    execv(values[0], values);
    return 97;
}

/** Interrupts everything in the process group it runs in and lives on. */
static int interrupt_group(void) {
    signal(SIGINT, SIG_IGN);
    return kill(0, SIGINT) != 0;
}

/** Ends naula, waits to be told of it, and only then writes `path`. */
static int end_parent(const char *path) {
    signal(SIGTERM, note);
    if (kill(getppid(), SIGTERM) != 0) {
        return 1;
    }
    for (int tenths = 0; !was_told && tenths < 100; tenths++) {
        struct timespec tenth = {0, 100000000};
        nanosleep(&tenth, NULL);
    }
    return was_told ? write_file(path, "told") : 1;
}
#endif

/**
 * What a job of a test runs: `say <text>`, `write <path> <text>`, `rewrite <path> <text>`, `show <path>`,
 * `remove <path>`, `environment` or `fail <exit code>`, and elsewhere than on Windows `executable <path>`, `interrupt-group`,
 * `end-parent <path>` or `own-group <program> <word>...`.
 */
int main(int count, char **values) {
    const char *word = count > 1 ? values[1] : "";
    if (count == 3 && strcmp(word, "say") == 0) {
        return printf("%s\n", values[2]) < 0;
    }
    if (count == 4 && strcmp(word, "write") == 0) {
        return write_file(values[2], values[3]);
    }
    if (count == 4 && strcmp(word, "rewrite") == 0) {
        return rewrite_file(values[2], values[3]);
    }
    if (count == 3 && strcmp(word, "show") == 0) {
        return show_file(values[2]);
    }
    if (count == 3 && strcmp(word, "remove") == 0) {
        return remove(values[2]) != 0;
    }
    if (count == 2 && strcmp(word, "environment") == 0) {
        return print_environment();
    }
#if !defined(_WIN32)
    if (count == 3 && strcmp(word, "executable") == 0) {
        return chmod(values[2], 0755) != 0;
    }
    if (count > 2 && strcmp(word, "own-group") == 0) {
        return run_in_own_group(values + 2);
    }
    if (count == 2 && strcmp(word, "interrupt-group") == 0) {
        return interrupt_group();
    }
    if (count == 3 && strcmp(word, "end-parent") == 0) {
        return end_parent(values[2]);
    }
#endif
    return count == 3 && strcmp(word, "fail") == 0 ? (int)strtoul(values[2], NULL, 0) : 99;
}
