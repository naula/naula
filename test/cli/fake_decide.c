#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "decide/decide_exchange.h"
#include "naula/memory.h"

/** Stands in for naula-decide, misbehaving in the way the name it was copied to says. */

#define FAKE_FAILED 9

static int write_answers(const uint8_t *bytes, size_t length) {
    FILE *file = fopen(DECIDE_ANSWERS_FILE, "wb");
    if (file == NULL) {
        return FAKE_FAILED;
    }
    int written = fwrite(bytes, 1, length, file) == length;
    return fclose(file) == 0 && written ? DECIDE_EXIT_ANSWERED : FAKE_FAILED;
}

/** Writes a whole verdict of `count` forged answers with the byte at `changed` turned, for SIZE_MAX none. */
static int answer(size_t count, size_t changed) {
    char text[] = "forged";
    decide_answer answers[] = {{DECIDE_TEXT, text}};
    decide_verdict verdict = {DECIDE_ANSWERED, DECIDE_NO_SUBJECT, NULL, answers, count};
    uint8_t *bytes = NULL;
    size_t length = 0;
    if (decide_verdict_write(&verdict, &bytes, &length) != NAULA_OK) {
        return FAKE_FAILED;
    }
    if (changed < length) {
        bytes[changed] ^= 1;
    }
    int code = write_answers(bytes, length);
    naula_memory_release(bytes);
    return code;
}

#if !defined(_WIN32)
/** Puts a folder of its own, with a forged answer, where naula's was. */
static int swap_folder(void) {
    char here[4096];
    char moved[4200];
    if (getcwd(here, sizeof here) == NULL) {
        return FAKE_FAILED;
    }
    snprintf(moved, sizeof moved, "%s-moved", here);
    if (rename(here, moved) != 0 || mkdir(here, 0777) != 0 || chdir(here) != 0) {
        return FAKE_FAILED;
    }
    return answer(1, SIZE_MAX);
}

static int tell_modes(void) {
    struct stat parent;
    struct stat folder;
    struct stat question;
    if (stat("..", &parent) != 0 || stat(".", &folder) != 0 || stat(DECIDE_QUESTION_FILE, &question) != 0) {
        return FAKE_FAILED;
    }
    fprintf(stderr, "parent %o, folder %o, question %o", (unsigned)parent.st_mode & 0777u,
            (unsigned)folder.st_mode & 0777u, (unsigned)question.st_mode & 0777u);
    return 7;
}
#endif

static int tell_environment(void) {
    const char *secret = getenv("NAULA_TEST_SECRET");
    const char *path = getenv("PATH");
    fprintf(stderr, "secret %s, path %s\033[2J", secret == NULL ? "unset" : secret, path == NULL ? "unset" : "set");
    return 7;
}

int main(int count, char **values) {
    const char *name = count > 0 ? values[0] : "";
    if (strstr(name, "answers-garbage") != NULL) {
        return write_answers((const uint8_t *)"text", 4);
    }
    if (strstr(name, "answers-another-exchange") != NULL) {
        return answer(1, 0);
    }
    if (strstr(name, "answers-another-naula") != NULL) {
        return answer(1, 20);
    }
    if (strstr(name, "answers-nobody") != NULL) {
        return answer(0, SIZE_MAX);
    }
    if (strstr(name, "knows-another-version") != NULL) {
        return DECIDE_EXIT_OTHER_VERSION;
    }
    if (strstr(name, "tells-its-environment") != NULL) {
        return tell_environment();
    }
#if !defined(_WIN32)
    if (strstr(name, "swaps-its-folder") != NULL) {
        return swap_folder();
    }
    if (strstr(name, "tells-modes") != NULL) {
        return tell_modes();
    }
#endif
    return DECIDE_EXIT_ANSWERED;
}
