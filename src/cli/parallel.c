#if !defined(_WIN32)
#define _XOPEN_SOURCE 700
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif
#endif

#include "parallel.h"

#if defined(_WIN32)
#include <process.h>
#include <windows.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif

#define WORKER_LIMIT 64

typedef struct shared_work {
    size_t count;
    void (*work)(void *context, size_t index);
    void *context;
    size_t next;
#if defined(_WIN32)
    CRITICAL_SECTION guard;
#else
    pthread_mutex_t guard;
#endif
} shared_work;

#if defined(_WIN32)
typedef HANDLE worker;

static void lock(shared_work *shared) {
    EnterCriticalSection(&shared->guard);
}

static void unlock(shared_work *shared) {
    LeaveCriticalSection(&shared->guard);
}
#else
typedef pthread_t worker;

static void lock(shared_work *shared) {
    pthread_mutex_lock(&shared->guard);
}

static void unlock(shared_work *shared) {
    pthread_mutex_unlock(&shared->guard);
}
#endif

static void work_until_done(shared_work *shared) {
    for (;;) {
        lock(shared);
        size_t index = shared->next;
        shared->next += index < shared->count;
        unlock(shared);
        if (index >= shared->count) {
            return;
        }
        shared->work(shared->context, index);
    }
}

#if defined(_WIN32)
static unsigned __stdcall run_worker(void *shared) {
    work_until_done(shared);
    return 0;
}

static int start(worker *started, shared_work *shared) {
    *started = (HANDLE)_beginthreadex(NULL, 0, run_worker, shared, 0, NULL);
    return *started != NULL;
}

static void join(worker started) {
    WaitForSingleObject(started, INFINITE);
    CloseHandle(started);
}

static int open_guard(shared_work *shared) {
    InitializeCriticalSection(&shared->guard);
    return 1;
}

static void close_guard(shared_work *shared) {
    DeleteCriticalSection(&shared->guard);
}

static long processor_count(void) {
    SYSTEM_INFO information;
    GetSystemInfo(&information);
    return (long)information.dwNumberOfProcessors;
}
#else
static void *run_worker(void *shared) {
    work_until_done(shared);
    return NULL;
}

static int start(worker *started, shared_work *shared) {
    return pthread_create(started, NULL, run_worker, shared) == 0;
}

static void join(worker started) {
    pthread_join(started, NULL);
}

static int open_guard(shared_work *shared) {
    return pthread_mutex_init(&shared->guard, NULL) == 0;
}

static void close_guard(shared_work *shared) {
    pthread_mutex_destroy(&shared->guard);
}

static long processor_count(void) {
    return sysconf(_SC_NPROCESSORS_ONLN);
}
#endif

size_t cli_processor_count(void) {
    long processors = processor_count();
    return processors < 1 ? 1 : (size_t)processors;
}

size_t cli_worker_count(void) {
    size_t processors = cli_processor_count();
    return processors > WORKER_LIMIT ? WORKER_LIMIT : processors;
}

void cli_for_each(size_t count, size_t workers, void (*work)(void *context, size_t index), void *context) {
    shared_work shared = {0};
    shared.count = count;
    shared.work = work;
    shared.context = context;
    if (!open_guard(&shared)) {
        for (size_t index = 0; index < count; index++) {
            work(context, index);
        }
        return;
    }
    size_t wanted = workers > WORKER_LIMIT ? WORKER_LIMIT : workers;
    wanted = wanted > count ? count : wanted;
    worker others[WORKER_LIMIT];
    size_t started = 0;
    while (started + 1 < wanted && start(&others[started], &shared)) {
        started++;
    }
    work_until_done(&shared);
    for (size_t index = 0; index < started; index++) {
        join(others[index]);
    }
    close_guard(&shared);
}
