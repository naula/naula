#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "check.h"
#include "cJSON.h"
#include "naula/json.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <pthread.h>
#endif

#define THREADS 2
#define ROUNDS 2000

static const char WHOLE[] = "{\"name\": \"example\", \"list\": [1, 2, 3]}";
static const char BROKEN[] = "{\"name\": ";

typedef struct reader {
    int wrong;
} reader;

static int reads_whole(void) {
    const char *reason = NULL;
    cJSON *root = NULL;
    naula_status status = naula_json_parse((const uint8_t *)WHOLE, sizeof WHOLE - 1, &root, &reason);
    int is_read = status == NAULA_OK && cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(root, "list")) == 3;
    cJSON_Delete(root);
    return is_read;
}

static void read_again_and_again(reader *own) {
    for (int round = 0; round < ROUNDS; round++) {
        own->wrong += !reads_whole() || cJSON_ParseWithLength(BROKEN, sizeof BROKEN - 1) != NULL;
    }
}

#if defined(_WIN32)
typedef HANDLE test_thread;

static DWORD WINAPI reader_entry(void *own) {
    read_again_and_again(own);
    return 0;
}

static int start(test_thread *thread, reader *own) {
    *thread = CreateThread(NULL, 0, reader_entry, own, 0, NULL);
    return *thread != NULL;
}

static void join(test_thread thread) {
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
}
#else
typedef pthread_t test_thread;

static void *reader_entry(void *own) {
    read_again_and_again(own);
    return NULL;
}

static int start(test_thread *thread, reader *own) {
    return pthread_create(thread, NULL, reader_entry, own) == 0;
}

static void join(test_thread thread) {
    pthread_join(thread, NULL);
}
#endif

/** Parses share nothing. Only a build with the thread sanitizer sees it when they do. */
static void two_threads_parse_at_once(void) {
    test_thread threads[THREADS];
    reader readers[THREADS] = {{0}};
    int started = 0;
    while (started < THREADS && start(&threads[started], &readers[started])) {
        started++;
    }
    CHECK(started == THREADS);
    for (int index = 0; index < started; index++) {
        join(threads[index]);
        CHECK(readers[index].wrong == 0);
    }
}

int main(void) {
    naula_json_use_allocator();
    two_threads_parse_at_once();
    return check_summary("json_threads_test");
}
