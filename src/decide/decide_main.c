#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <signal.h>
#include <stdio.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "decide/decide_exchange.h"
#include "decide/decide_sandbox.h"
#include "naula/json.h"
#include "naula/memory.h"

/**
 * naula-decide: reads the question in its working folder, runs the script over it and writes the answers beside it.
 * naula ends it long before SECONDS_TO_LIVE; the limit here is for a naula that was itself stopped.
 */
#define SECONDS_TO_LIVE 20u

#if defined(_WIN32)
static DWORD WINAPI end_this_process(LPVOID unused) {
    (void)unused;
    Sleep(SECONDS_TO_LIVE * 1000u);
    TerminateProcess(GetCurrentProcess(), DECIDE_EXIT_FAILED);
    return 0;
}

static int limit_own_life(void) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    HANDLE thread = CreateThread(NULL, 0, end_this_process, NULL, 0, NULL);
    if (thread == NULL) {
        return 0;
    }
    CloseHandle(thread);
    return 1;
}
#else
/** @implNote A signal the parent blocked or ignored stays so across exec, and the alarm would then end nothing. */
static int limit_own_life(void) {
    sigset_t alarm_alone;
    sigemptyset(&alarm_alone);
    sigaddset(&alarm_alone, SIGALRM);
    if (signal(SIGALRM, SIG_DFL) == SIG_ERR || sigprocmask(SIG_UNBLOCK, &alarm_alone, NULL) != 0) {
        return 0;
    }
    alarm(SECONDS_TO_LIVE);
    return 1;
}
#endif

static int fail(const char *message) {
    fprintf(stderr, "naula-decide: %s\n", message);
    return DECIDE_EXIT_FAILED;
}

static naula_status read_open_file(FILE *file, uint8_t **bytes, size_t *length) {
    long size = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    if (size < 0 || fseek(file, 0, SEEK_SET) != 0) {
        return NAULA_MALFORMED;
    }
    *bytes = naula_memory_allocate((size_t)size + 1);
    if (*bytes == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    *length = fread(*bytes, 1, (size_t)size, file);
    return *length == (size_t)size ? NAULA_OK : NAULA_MALFORMED;
}

static int write_answers(const uint8_t *bytes, size_t length) {
    FILE *file = fopen(DECIDE_ANSWERS_FILE, "wb");
    if (file == NULL) {
        return 0;
    }
    int written = fwrite(bytes, 1, length, file) == length;
    return fclose(file) == 0 && written;
}

static int answer(const decide_question *question) {
    decide_verdict verdict;
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_status status = decide_sandbox_run(question, &verdict);
    if (status == NAULA_OK) {
        status = decide_verdict_write(&verdict, &bytes, &length);
        decide_verdict_release(&verdict);
    }
    if (status != NAULA_OK) {
        return fail("out of memory");
    }
    int written = write_answers(bytes, length);
    naula_memory_release(bytes);
    return written ? DECIDE_EXIT_ANSWERED : fail("cannot write its answers");
}

static int decide(const uint8_t *bytes, size_t length) {
    decide_question question;
    naula_status status = decide_question_read(bytes, length, &question);
    if (status == NAULA_REFUSED) {
        fail("the question is of another version");
        return DECIDE_EXIT_OTHER_VERSION;
    }
    if (status != NAULA_OK) {
        return fail(status == NAULA_OUT_OF_MEMORY ? "out of memory" : "the question cannot be read");
    }
    int code = answer(&question);
    decide_question_release(&question);
    return code;
}

int main(void) {
    if (!limit_own_life()) {
        return fail("cannot limit its own time");
    }
    naula_json_use_allocator();
    FILE *file = fopen(DECIDE_QUESTION_FILE, "rb");
    if (file == NULL) {
        return fail("there is no question here; naula starts this program by itself");
    }
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_status status = read_open_file(file, &bytes, &length);
    fclose(file);
    int code = status == NAULA_OK ? decide(bytes, length) : fail("the question cannot be read");
    naula_memory_release(bytes);
    return code;
}
