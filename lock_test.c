#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "links.h"
#include "lock_holder.h"
#include "lock_removal.h"
#include "prepared_undo.h"
#include "spisor/lock.h"

#if defined(_WIN32)
#include <process.h>
#include <windows.h>
#define current_process_id() _getpid()
#else
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#define current_process_id() getpid()
#endif

#define WORKER_ARGUMENT "worker"
#define HOLDER_ARGUMENT "holder"
#define WORKERS 2
#define INCREMENTS 300
#define LOCK_PATH SPISOR_SCRATCH_PATH "/lock_test.lock"
#define COUNTER_PATH SPISOR_SCRATCH_PATH "/lock_test.counter"
#define DELETED_LOCK_PATH SPISOR_SCRATCH_PATH "/lock_test.deleted.lock"
#define LEFT_LOCK_PATH SPISOR_SCRATCH_PATH "/lock_test.left.lock"
#define MOVED_LOCK_PATH SPISOR_SCRATCH_PATH "/lock_test.moved.lock"
#define LINK_TARGET_PATH SPISOR_SCRATCH_PATH "/lock_test.target.lock"
#define HOLDS_PATH SPISOR_SCRATCH_PATH "/lock_test.holds"
#define ENOUGH_PATH SPISOR_SCRATCH_PATH "/lock_test.enough"
#define POLLS 3000
#define POLL_MILLISECONDS 10
#define MILLISECONDS_TO_START_WAITING 1000
#define NEWCOMERS 8
#define NEW_LOCKS 500

static long read_counter(void) {
    long value = 0;
    FILE *file = fopen(COUNTER_PATH, "rb");
    if (file != NULL) {
        if (fscanf(file, "%ld", &value) != 1) {
            value = 0;
        }
        fclose(file);
    }
    return value;
}

static void write_counter(long value) {
    FILE *file = fopen(COUNTER_PATH, "wb");
    if (file != NULL) {
        fprintf(file, "%ld", value);
        fclose(file);
    }
}

static int run_worker(void) {
    for (int step = 0; step < INCREMENTS; step++) {
        spisor_lock *lock;
        if (spisor_lock_file(LOCK_PATH, &lock) != SPISOR_OK) {
            return 1;
        }
        write_counter(read_counter() + 1);
        spisor_unlock(lock);
    }
    return 0;
}

static void pause_for(long milliseconds) {
#if defined(_WIN32)
    Sleep((DWORD)milliseconds);
#else
    struct timespec span = {milliseconds / 1000, milliseconds % 1000 * 1000000};
    nanosleep(&span, NULL);
#endif
}

static int is_there(const char *path) {
    FILE *file = fopen(path, "rb");
    if (file != NULL) {
        fclose(file);
    }
    return file != NULL;
}

static void leave_mark(const char *path) {
    FILE *file = fopen(path, "wb");
    CHECK(file != NULL);
    if (file != NULL) {
        fclose(file);
    }
}

static int appears(const char *path) {
    for (int poll = 0; poll < POLLS && !is_there(path); poll++) {
        pause_for(POLL_MILLISECONDS);
    }
    return is_there(path);
}

/** Takes the lock whose file is deleted meanwhile, says so, and holds it until that is enough. */
static int run_holder(void) {
    spisor_lock *lock;
    if (spisor_lock_file(DELETED_LOCK_PATH, &lock) != SPISOR_OK) {
        return 1;
    }
    leave_mark(HOLDS_PATH);
    int is_enough = appears(ENOUGH_PATH);
    spisor_unlock(lock);
    return !is_enough;
}

static int start_worker(const char *self, const char *role, void **started) {
#if defined(_WIN32)
    char quoted[1100];
    snprintf(quoted, sizeof(quoted), "\"%s\"", self);
    intptr_t handle = _spawnl(_P_NOWAIT, self, quoted, role, (char *)NULL);
    *started = (void *)handle;
    return handle != -1;
#else
    pid_t child = fork();
    if (child == 0) {
        execl(self, self, role, (char *)NULL);
        _exit(127);
    }
    *started = (void *)(intptr_t)child;
    return child > 0;
#endif
}

static int finish_worker(void *started) {
    int status = -1;
#if defined(_WIN32)
    return _cwait(&status, (intptr_t)started, 0) == -1 ? -1 : status;
#else
    if (waitpid((pid_t)(intptr_t)started, &status, 0) < 0) {
        return -1;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
}

static void processes_exclude_each_other(const char *self) {
    write_counter(0);
    void *workers[WORKERS];
    for (int index = 0; index < WORKERS; index++) {
        CHECK(start_worker(self, WORKER_ARGUMENT, &workers[index]));
    }
    for (int index = 0; index < WORKERS; index++) {
        CHECK(finish_worker(workers[index]) == 0);
    }
    CHECK(read_counter() == (long)WORKERS * INCREMENTS);
}

static void a_lock_can_be_taken_again_once_released(void) {
    spisor_lock *first;
    CHECK(spisor_lock_file(LOCK_PATH, &first) == SPISOR_OK && first != NULL);
    spisor_unlock(first);
    spisor_lock *second;
    CHECK(spisor_lock_file(LOCK_PATH, &second) == SPISOR_OK && second != NULL);
    spisor_unlock(second);
}

static void a_lock_in_a_missing_folder_is_refused(void) {
    spisor_lock *lock;
    CHECK(spisor_lock_file(SPISOR_SCRATCH_PATH "/no-such-folder/x.lock", &lock) == SPISOR_REFUSED && lock == NULL);
    CHECK(spisor_lock_file(NULL, &lock) == SPISOR_REFUSED && lock == NULL);
    spisor_unlock(NULL);
}

static void a_try_answers_none_while_another_holds_the_lock(void) {
    spisor_lock *held;
    spisor_lock *tried;
    CHECK(spisor_lock_file(LOCK_PATH, &held) == SPISOR_OK);
    CHECK(spisor_try_lock_file(LOCK_PATH, &tried) == SPISOR_NONE && tried == NULL);
    spisor_unlock(held);
    CHECK(spisor_try_lock_file(LOCK_PATH, &tried) == SPISOR_OK && tried != NULL);
    spisor_unlock(tried);
    CHECK(spisor_try_lock_file(SPISOR_SCRATCH_PATH "/no-such-folder/x.lock", &tried) == SPISOR_REFUSED && tried == NULL);
}

static void tells_who_holds_it_until_it_is_released(void) {
    spisor_lock *held;
    CHECK(spisor_lock_file(LOCK_PATH, &held) == SPISOR_OK);
    double started = 1;
    CHECK(spisor_lock_holder(LOCK_PATH, &started) == 0 && started == 0);
    spisor_note_lock_holder(held, 1734567890123.0625);
    CHECK(spisor_lock_holder(LOCK_PATH, &started) == (uint32_t)current_process_id());
    CHECK(started == 1734567890123.0625);
    spisor_unlock(held);
    CHECK(spisor_lock_holder(LOCK_PATH, &started) == 0 && started == 0);
    FILE *file = fopen(LOCK_PATH, "rb");
    CHECK(file != NULL && fgetc(file) == EOF);
    if (file != NULL) {
        fclose(file);
    }
    CHECK(spisor_lock_holder(SPISOR_SCRATCH_PATH "/no-such-folder/x.lock", &started) == 0);
    CHECK(spisor_lock_holder(NULL, &started) == 0);
}

static spisor_lock_removal remove_lock_at(const char *path) {
    spisor_prepared_path prepared;
    CHECK(spisor_prepare_path(path, &prepared) == SPISOR_OK);
    spisor_lock_removal removal = spisor_try_remove_lock_file(&prepared);
    spisor_release_prepared_path(&prepared);
    return removal;
}

static spisor_lock_removal removal_of_file_holding(const char *bytes, size_t length) {
    FILE *file = fopen(LEFT_LOCK_PATH, "wb");
    CHECK(file != NULL && fwrite(bytes, 1, length, file) == length && fclose(file) == 0);
    spisor_lock_removal removal = remove_lock_at(LEFT_LOCK_PATH);
    remove(LEFT_LOCK_PATH);
    return removal;
}

static void a_note_left_by_a_holder_that_crashed_keeps_no_lock_file(void) {
    static const char NOTE[] = "\0" "4242 1734567890123.0625\n";
    static const char TEXT[] = "4242 1734567890123.0625\n";
    static const char LONG[100] = "";
    static const char LETTERS[] = "\0" "my own bytes, not a lock";
    static const char NUMBERED[] = "\0" "42 is what I noted";
    static const char SMALL[] = "\0" "4242 1.5e-05\n\0\0";
    CHECK(removal_of_file_holding(NOTE, sizeof NOTE - 1) == SPISOR_LOCK_REMOVED);
    CHECK(removal_of_file_holding(TEXT, sizeof TEXT - 1) == SPISOR_LOCK_NOT_EMPTY);
    CHECK(removal_of_file_holding(LONG, sizeof LONG) == SPISOR_LOCK_NOT_EMPTY);
    CHECK(removal_of_file_holding(LETTERS, sizeof LETTERS - 1) == SPISOR_LOCK_NOT_EMPTY);
    CHECK(removal_of_file_holding(NUMBERED, sizeof NUMBERED - 1) == SPISOR_LOCK_NOT_EMPTY);
    CHECK(removal_of_file_holding(SMALL, sizeof SMALL - 1) == SPISOR_LOCK_REMOVED);
}

static int delete_the_lock_file(void) {
    return remove(DELETED_LOCK_PATH) == 0;
}

static int move_the_lock_file_away(void) {
    remove(MOVED_LOCK_PATH);
    return rename(DELETED_LOCK_PATH, MOVED_LOCK_PATH) == 0;
}

static void one_that_waited_excludes_whoever_comes_after(const char *self, int (*take_from_path)(void)) {
    spisor_lock *held;
    spisor_lock *later;
    void *holder;
    remove(HOLDS_PATH);
    remove(ENOUGH_PATH);
    CHECK(spisor_lock_file(DELETED_LOCK_PATH, &held) == SPISOR_OK);
    CHECK(start_worker(self, HOLDER_ARGUMENT, &holder));
    pause_for(MILLISECONDS_TO_START_WAITING);
    CHECK(take_from_path());
    spisor_unlock(held);
    CHECK(appears(HOLDS_PATH));
    CHECK(spisor_try_lock_file(DELETED_LOCK_PATH, &later) == SPISOR_NONE);
    spisor_unlock(later);
    leave_mark(ENOUGH_PATH);
    CHECK(finish_worker(holder) == 0);
}

/** One that holds what the link leads to would go on while the next to come made and locked another. */
static void a_link_in_the_place_of_a_lock_file_is_not_removed(void) {
    leave_mark(LINK_TARGET_PATH);
    remove(DELETED_LOCK_PATH);
    if (create_link_or_skip(DELETED_LOCK_PATH, LINK_TARGET_PATH)) {
        CHECK(remove_lock_at(DELETED_LOCK_PATH) == SPISOR_LOCK_IS_LINK);
        CHECK(is_link(DELETED_LOCK_PATH) && is_there(LINK_TARGET_PATH));
        CHECK(remove(DELETED_LOCK_PATH) == 0);
    }
    CHECK(remove_lock_at(LINK_TARGET_PATH) == SPISOR_LOCK_REMOVED);
    CHECK(remove_lock_at(LINK_TARGET_PATH) == SPISOR_LOCK_REMOVED);
}

#if defined(_WIN32)
static DWORD WINAPI close_after_a_moment(LPVOID file) {
    Sleep(300);
    return (DWORD)CloseHandle(file);
}

/** Windows denies a file whose deletion is asked for until the last who has it open closes it. */
static void a_file_on_its_way_out_is_waited_for(void) {
    FILE_DISPOSITION_INFO deleted = {TRUE};
    spisor_lock *lock;
    HANDLE file = CreateFileA(DELETED_LOCK_PATH, DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                              OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(file != INVALID_HANDLE_VALUE &&
          SetFileInformationByHandle(file, FileDispositionInfo, &deleted, sizeof deleted));
    HANDLE thread = CreateThread(NULL, 0, close_after_a_moment, file, 0, NULL);
    CHECK(thread != NULL);
    CHECK(spisor_try_lock_file(DELETED_LOCK_PATH, &lock) == SPISOR_OK && lock != NULL);
    spisor_unlock(lock);
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
}

static void a_file_that_stays_denied_is_refused_in_time(void) {
    spisor_lock *lock;
    leave_mark(LINK_TARGET_PATH);
    CHECK(SetFileAttributesA(LINK_TARGET_PATH, FILE_ATTRIBUTE_READONLY));
    ULONGLONG since = GetTickCount64();
    CHECK(spisor_lock_file(LINK_TARGET_PATH, &lock) == SPISOR_REFUSED && lock == NULL);
    ULONGLONG took = GetTickCount64() - since;
    CHECK(took >= 900 && took < 5000);
    CHECK(SetFileAttributesA(LINK_TARGET_PATH, FILE_ATTRIBUTE_NORMAL) && remove(LINK_TARGET_PATH) == 0);
}
#endif

#if !defined(_WIN32)
typedef struct meeting {
    const char *name;
    int is_linked;
    int is_deleted_by_its_holder;
} meeting;

static void name_new_lock(char *path, size_t size, const meeting *at, int index, const char *ending) {
    snprintf(path, size, SPISOR_SCRATCH_PATH "/lock_test.%s.%d.%s", at->name, index, ending);
}

static void prepare_new_locks(const meeting *at) {
    for (int index = 0; index < NEW_LOCKS; index++) {
        char path[1024];
        char target[1024];
        name_new_lock(path, sizeof path, at, index, "lock");
        name_new_lock(target, sizeof target, at, index, "target");
        remove(path);
        remove(target);
        CHECK(!at->is_linked || create_link(path, target) == 1);
    }
}

static int refusals_of_a_newcomer(const meeting *at) {
    int refusals = 0;
    for (int index = 0; index < NEW_LOCKS; index++) {
        char path[1024];
        spisor_lock *lock;
        name_new_lock(path, sizeof path, at, index, "lock");
        refusals += spisor_lock_file(path, &lock) != SPISOR_OK;
        if (lock != NULL && at->is_deleted_by_its_holder) {
            remove(path);
        }
        spisor_unlock(lock);
    }
    return refusals;
}

static void newcomers_all_take_a_lock_none_took_before(const meeting *at) {
    pid_t newcomers[NEWCOMERS];
    prepare_new_locks(at);
    for (int index = 0; index < NEWCOMERS; index++) {
        newcomers[index] = fork();
        if (newcomers[index] == 0) {
            int refusals = refusals_of_a_newcomer(at);
            if (refusals > 0) {
                fprintf(stderr, "%s: %d of %d refused\n", at->name, refusals, NEW_LOCKS);
            }
            _exit(refusals > 0);
        }
    }
    for (int index = 0; index < NEWCOMERS; index++) {
        CHECK(finish_worker((void *)(intptr_t)newcomers[index]) == 0);
    }
}

static void a_link_into_a_missing_folder_is_refused(void) {
    spisor_lock *lock;
    CHECK(create_link(LINK_TARGET_PATH, SPISOR_SCRATCH_PATH "/no-such-folder/x.lock") == 1);
    CHECK(spisor_lock_file(LINK_TARGET_PATH, &lock) == SPISOR_REFUSED && lock == NULL);
    CHECK(is_link(LINK_TARGET_PATH));
    remove(LINK_TARGET_PATH);
}
#endif

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], HOLDER_ARGUMENT) == 0) {
        return run_holder();
    }
    if (argc == 2 && strcmp(argv[1], WORKER_ARGUMENT) == 0) {
        return run_worker();
    }
    a_lock_can_be_taken_again_once_released();
    a_lock_in_a_missing_folder_is_refused();
    a_try_answers_none_while_another_holds_the_lock();
    tells_who_holds_it_until_it_is_released();
    a_note_left_by_a_holder_that_crashed_keeps_no_lock_file();
    processes_exclude_each_other(argv[0]);
    one_that_waited_excludes_whoever_comes_after(argv[0], delete_the_lock_file);
    one_that_waited_excludes_whoever_comes_after(argv[0], move_the_lock_file_away);
    a_link_in_the_place_of_a_lock_file_is_not_removed();
#if !defined(_WIN32)
    newcomers_all_take_a_lock_none_took_before(&(meeting){.name = "new"});
    newcomers_all_take_a_lock_none_took_before(&(meeting){.name = "linked", .is_linked = 1});
    newcomers_all_take_a_lock_none_took_before(&(meeting){.name = "deleted", .is_deleted_by_its_holder = 1});
    a_link_into_a_missing_folder_is_refused();
#else
    a_file_on_its_way_out_is_waited_for();
    a_file_that_stays_denied_is_refused_in_time();
#endif
    return summary_with_links("lock_test");
}
