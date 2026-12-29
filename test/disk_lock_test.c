#include <stdio.h>
#include <string.h>

#include "check.h"
#include "disk.h"
#include "parallel.h"

#ifndef NAULA_TEST_SCRATCH
#error "NAULA_TEST_SCRATCH names the folder a test may write into"
#endif

#define FOLDER NAULA_TEST_SCRATCH "/disk_lock"
#define WORKERS 8
#define FILES 1000

typedef struct tally {
    size_t locked[FILES];
    size_t refused;
    unsigned long error;
} tally;

static void make_empty_folder(void) {
    disk_removal_refusal reason;
    unsigned long error = 0;
    disk_tree_remove(NAULA_TEST_SCRATCH, "disk_lock", &reason, &error);
    CHECK(disk_folder_make(NAULA_TEST_SCRATCH, "disk_lock", DISK_FOR_NAULA_FILE, &error) == NAULA_OK);
}

static void lock_every_file(void *context, size_t index) {
    tally *own = &((tally *)context)[index];
    for (size_t file = 0; file < FILES; file++) {
        char name[32];
        int busy = 0;
        unsigned long error = 0;
        disk_lock *lock = NULL;
        snprintf(name, sizeof name, "%zu.lock", file);
        naula_status status = disk_lock_try(FOLDER, name, &busy, &lock, &error);
        own->locked[file] = status == NAULA_OK;
        if (status != NAULA_OK && !busy) {
            own->refused++;
            own->error = error;
        }
        disk_lock_release(lock);
    }
}

static void many_that_make_one_lock_file_at_once_all_open_it(void) {
    static tally tallies[WORKERS];
    size_t never_locked = 0;
    make_empty_folder();
    cli_for_each(WORKERS, WORKERS, lock_every_file, tallies);
    for (size_t index = 0; index < WORKERS; index++) {
        if (tallies[index].refused > 0) {
            fprintf(stderr, "%zu of %d refused, the last with error %lu\n", tallies[index].refused, FILES,
                    tallies[index].error);
        }
        CHECK(tallies[index].refused == 0);
    }
    for (size_t file = 0; file < FILES; file++) {
        size_t locked = 0;
        for (size_t index = 0; index < WORKERS; index++) {
            locked += tallies[index].locked[file];
        }
        never_locked += locked == 0;
    }
    CHECK(never_locked == 0);
}

static void a_held_lock_is_busy_until_it_is_let_go(void) {
    disk_lock *first = NULL;
    disk_lock *second = NULL;
    int busy = 0;
    unsigned long error = 0;
    make_empty_folder();
    CHECK(disk_lock_try(FOLDER, "held.lock", &busy, &first, &error) == NAULA_OK);
    CHECK(disk_lock_try(FOLDER, "held.lock", &busy, &second, &error) == NAULA_REFUSED && busy);
    disk_lock_release(first);
    CHECK(disk_lock_try(FOLDER, "held.lock", &busy, &second, &error) == NAULA_OK && !busy);
    disk_lock_release(second);
}

static void what_cannot_be_locked_is_refused_and_not_busy(void) {
    disk_lock *lock = NULL;
    int busy = 0;
    unsigned long error = 0;
    make_empty_folder();
    CHECK(disk_folder_make(FOLDER, "folder.lock", DISK_FOR_NAULA_FILE, &error) == NAULA_OK);
    CHECK(disk_lock_try(FOLDER, "folder.lock", &busy, &lock, &error) == NAULA_REFUSED);
    CHECK(!busy && error != 0);
    CHECK(disk_lock_try(FOLDER "/missing", "any.lock", &busy, &lock, &error) == NAULA_REFUSED);
    CHECK(!busy && error != 0);
}

int main(void) {
    many_that_make_one_lock_file_at_once_all_open_it();
    a_held_lock_is_busy_until_it_is_let_go();
    what_cannot_be_locked_is_refused_and_not_busy();
    return check_summary("disk_lock_test");
}
