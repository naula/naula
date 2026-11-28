#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <process.h>
#else
#include <unistd.h>
#endif

#include "naula/json.h"
#include "naula/run.h"

#define ARGUMENT_LIMIT 64

/**
 * Stands in for git: appends every call to `NAULA_FAKE_GIT_LOG` and hands it to the git `NAULA_REAL_GIT` names,
 * except that `ls-remote` also lists `NAULA_FAKE_GIT_REF` at the first object the real list holds, as a primary that
 * advertises a name of its choosing would.
 */
static void log_call(int count, char **values) {
    const char *path = getenv("NAULA_FAKE_GIT_LOG");
    FILE *log = path == NULL ? NULL : fopen(path, "ab");
    if (log == NULL) {
        return;
    }
    for (int index = 1; index < count; index++) {
        fprintf(log, "%s%s", index == 1 ? "" : " ", values[index]);
    }
    fputs("\n", log);
    fclose(log);
}

static int is_ls_remote(int count, char **values) {
    for (int index = 1; index < count; index++) {
        if (strcmp(values[index], "ls-remote") == 0) {
            return 1;
        }
    }
    return 0;
}

static void add_advertised_name(const char *listed) {
    const char *name = getenv("NAULA_FAKE_GIT_REF");
    const char *line = listed;
    while (name != NULL && line != NULL && *line != '\0') {
        size_t length = strcspn(line, "\t\n");
        if (line[length] == '\t' && strncmp(line, "ref: ", 5) != 0) {
            printf("%.*s\t%s\n", (int)length, line, name);
            return;
        }
        line = strchr(line, '\n');
        line = line == NULL ? NULL : line + 1;
    }
}

/** ls-remote through naula_run, so its list can be added to. */
static int list_with_the_added_name(const char *real, int count, char **values) {
    const char *arguments[ARGUMENT_LIMIT + 1];
    arguments[0] = real;
    for (int index = 1; index < count; index++) {
        arguments[index] = values[index];
    }
    arguments[count] = NULL;
    naula_run_result result;
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    if (naula_run(arguments, NULL, NULL, &result, &refusal) != NAULA_OK) {
        fprintf(stderr, "fake git: %s: %s\n", refusal.code, refusal.detail);
        return 2;
    }
    fwrite(result.output, 1, result.output_length, stdout);
    if (result.exit_code == 0) {
        add_advertised_name(result.output);
    }
    fputs(result.error, stderr);
    int code = result.exit_code;
    naula_run_result_release(&result);
    return code;
}

/** Every other call runs the real git on this process's own standard streams, which a remote helper talks over. */
static int hand_over(const char *real, int count, char **values) {
    const char *arguments[ARGUMENT_LIMIT + 1];
    arguments[0] = real;
    for (int index = 1; index < count; index++) {
        arguments[index] = values[index];
    }
    arguments[count] = NULL;
#if defined(_WIN32)
    static char quoted[ARGUMENT_LIMIT][4096];
    for (int index = 0; index < count; index++) {
        if (strpbrk(arguments[index], " \t") != NULL || arguments[index][0] == '\0') {
            snprintf(quoted[index], sizeof quoted[index], "\"%s\"", arguments[index]);
            arguments[index] = quoted[index];
        }
    }
    fflush(stdout);
    return (int)_spawnv(_P_WAIT, real, arguments);
#else
    execv(real, (char *const *)arguments);
    perror("fake git");
    return 2;
#endif
}

int main(int count, char **values) {
    naula_json_use_allocator();
#if defined(_WIN32)
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    log_call(count, values);
    const char *real = getenv("NAULA_REAL_GIT");
    if (real == NULL || count > ARGUMENT_LIMIT) {
        fputs("fake git: set NAULA_REAL_GIT, and pass fewer arguments\n", stderr);
        return 2;
    }
    return is_ls_remote(count, values) ? list_with_the_added_name(real, count, values) : hand_over(real, count, values);
}
