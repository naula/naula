#if !defined(__APPLE__)
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define WORKERS 12
#define SECONDS 10
#define LINKED 4
#define DELETED 5
#define WAYS 6
#define MOST 64

typedef struct shared {
    atomic_int arrived, turn, stop;
    atomic_long opens, took[MOST + 1], other;
} shared;

static const char *const names[] = {"open", "open, no link followed", "openat", "openat, no link followed",
                                    "open through a link to none", "open, deleted again by each"};

static void meet(shared *all) {
    int turn = atomic_load(&all->turn);
    if (atomic_fetch_add(&all->arrived, 1) == WORKERS - 1) {
        atomic_store(&all->arrived, 0);
        atomic_fetch_add(&all->turn, 1);
        return;
    }
    for (int spins = 0; atomic_load(&all->turn) == turn; spins++) {
        if (spins > 200) {
            sched_yield();
        }
    }
}

static int open_one_way(int way, int folder, const char *path) {
    int flags = O_RDWR | O_CLOEXEC | O_CREAT | (way == 1 || way == 3 ? O_NOFOLLOW : 0);
    return way == 2 || way == 3 ? openat(folder, strchr(path, '/') + 1, flags, 0600) : open(path, flags, 0600);
}

static void work(shared *all, int way, int index, time_t end) {
    int folder = open("race", O_RDONLY | O_DIRECTORY);
    for (long round = 0;; round++) {
        char path[64], target[64];
        snprintf(path, sizeof path, "race/%d-%ld", way, round);
        snprintf(target, sizeof target, "%d-%ld.target", way, round);
        meet(all);
        if (index == 0) {
            atomic_store(&all->stop, time(NULL) >= end);
            if (way == LINKED && symlink(target, path) != 0) {
                abort();
            }
        }
        meet(all);
        if (atomic_load(&all->stop)) {
            return;
        }
        int file = -1, attempts = 0;
        do {
            file = open_one_way(way, folder, path);
            attempts++;
        } while (file < 0 && errno == ENOENT && attempts < MOST);
        atomic_fetch_add(&all->opens, 1);
        atomic_fetch_add(file >= 0 ? &all->took[attempts] : &all->other, 1);
        if (file >= 0) {
            close(file);
            if (way == DELETED) {
                unlink(path);
            }
        }
    }
}

int main(void) {
    if (system("rm -rf race && mkdir race") != 0) {
        return 2;
    }
    for (int way = 0; way < WAYS; way++) {
        shared *all = mmap(NULL, sizeof *all, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
        time_t end = time(NULL) + SECONDS;
        for (int index = 0; index < WORKERS; index++) {
            if (fork() == 0) {
                work(all, way, index, end);
                _exit(0);
            }
        }
        while (wait(NULL) > 0) {
        }
        printf("%s: %ld opens, %ld never;", names[way], atomic_load(&all->opens), atomic_load(&all->other));
        for (int attempts = 1; attempts <= MOST; attempts++) {
            long count = atomic_load(&all->took[attempts]);
            if (count > 0) {
                printf(" %ld at attempt %d,", count, attempts);
            }
        }
        puts("");
        fflush(stdout);
    }
    puts("fails always, so that the numbers are shown and nothing is promoted");
    return 1;
}
