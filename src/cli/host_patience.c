#include "host_patience.h"

#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <pthread.h>
#endif

#include "cli.h"

#define PAUSE_MILLISECONDS 2000u
#define HOST_LIMIT 16
#define HOST_NAME_SIZE 300

typedef struct known_host {
    char name[HOST_NAME_SIZE];
    host_record record;
} known_host;

static known_host known_hosts[HOST_LIMIT];
static size_t known_count;

#if defined(_WIN32)
static SRWLOCK guard = SRWLOCK_INIT;

static void lock(void) {
    AcquireSRWLockExclusive(&guard);
}

static void unlock(void) {
    ReleaseSRWLockExclusive(&guard);
}
#else
static pthread_mutex_t guard = PTHREAD_MUTEX_INITIALIZER;

static void lock(void) {
    pthread_mutex_lock(&guard);
}

static void unlock(void) {
    pthread_mutex_unlock(&guard);
}
#endif

host_advice host_patience_judge(host_record *record, int reached, int64_t now) {
    if (reached) {
        record->has_answered = 1;
        record->is_given_up = 0;
        record->is_silent = 0;
        return HOST_ANSWERED;
    }
    if (!record->has_answered || record->is_given_up) {
        return HOST_GIVE_UP;
    }
    if (!record->is_silent) {
        record->is_silent = 1;
        record->silent_since = now;
    }
    record->is_given_up = now - record->silent_since >= HOST_PATIENCE_MILLISECONDS;
    return record->is_given_up ? HOST_GIVE_UP : HOST_WAIT;
}

/** The host of an url without what may stand before an `@`, which can be a secret. 0 for a url that names none. */
static int read_host(const char *url, char name[HOST_NAME_SIZE]) {
    const char *start = strstr(url, "://");
    if (start == NULL) {
        return 0;
    }
    start += 3;
    size_t length = strcspn(start, "/");
    const char *user_end = memchr(start, '@', length);
    if (user_end != NULL) {
        length -= (size_t)(user_end + 1 - start);
        start = user_end + 1;
    }
    if (length == 0 || length >= HOST_NAME_SIZE) {
        return 0;
    }
    memcpy(name, start, length);
    name[length] = '\0';
    return 1;
}

/** NULL once the run knows as many hosts as fit: a further one is not waited for. */
static host_record *record_of(const char *name) {
    for (size_t index = 0; index < known_count; index++) {
        if (strcmp(known_hosts[index].name, name) == 0) {
            return &known_hosts[index].record;
        }
    }
    if (known_count == HOST_LIMIT) {
        return NULL;
    }
    known_host *added = &known_hosts[known_count++];
    memcpy(added->name, name, strlen(name) + 1);
    return &added->record;
}

int host_patience_ask(const char *url, int reached) {
    char name[HOST_NAME_SIZE];
    if (!read_host(url, name)) {
        return 0;
    }
    lock();
    host_record *record = record_of(name);
    int was_silent = record != NULL && record->is_silent;
    host_advice advice =
        record == NULL ? HOST_GIVE_UP : host_patience_judge(record, reached, cli_steady_milliseconds());
    unlock();
    if (advice != HOST_WAIT) {
        return 0;
    }
    if (!was_silent) {
        cli_print_plain_format(stderr, "note: %s stopped answering; waiting up to %d seconds for it", name,
                               HOST_PATIENCE_MILLISECONDS / 1000);
        fputc('\n', stderr);
    }
    cli_pause_milliseconds(PAUSE_MILLISECONDS);
    return 1;
}

/** @implNote Git repeats curl's own words, which no language setting translates. */
int host_patience_is_lost(const char *git_words) {
    static const char *const words[] = {"Could not resolve host", "Failed to connect", "Couldn't connect to server",
                                        "Could not connect to server", "Recv failure", "Send failure"};
    for (size_t index = 0; index < sizeof words / sizeof words[0]; index++) {
        if (strstr(git_words, words[index]) != NULL) {
            return 1;
        }
    }
    return 0;
}
