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
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define WORKERS 8
#define SECONDS 9
#define ERRNOS 128
#define ATTEMPTS 1000

typedef struct shared {
    atomic_int arrived;
    atomic_int turn;
    atomic_int stop;
    atomic_long rounds;
    atomic_long errors[ERRNOS];
    atomic_long folder_there;
    atomic_long cured;
    atomic_int most_attempts;
} shared;

enum { CREATE, CREATE_IN_NEW_FOLDER, EXCLUSIVE_THEN_OPEN, WAYS };
static const char *const names[] = {"create", "new folder, then create", "exclusive create, else plain open"};

static int open_lock(int way, int folder, const char *name) {
    int flags = O_RDWR | O_NOFOLLOW | O_CLOEXEC;
    if (way != EXCLUSIVE_THEN_OPEN) {
        return openat(folder, name, flags | O_CREAT, 0666);
    }
    int file = openat(folder, name, flags | O_CREAT | O_EXCL, 0666);
    return file >= 0 || errno != EEXIST ? file : openat(folder, name, flags);
}

static void meet(shared *all, int index) {
    int turn = atomic_load(&all->turn);
    if (atomic_fetch_add(&all->arrived, 1) == WORKERS - 1) {
        atomic_store(&all->arrived, 0);
        atomic_fetch_add(&all->rounds, 1);
        atomic_fetch_add(&all->turn, 1);
    } else {
        for (int spins = 0; atomic_load(&all->turn) == turn; spins++) {
            if (spins > 200) {
                sched_yield();
            }
        }
    }
    (void)index;
}

static void work(shared *all, int way, int root, int index, time_t end) {
    for (long round = 0;; round++) {
        meet(all, index);
        if (index == 0) {
            atomic_store(&all->stop, time(NULL) >= end);
        }
        meet(all, index);
        if (atomic_load(&all->stop)) {
            return;
        }
        char name[64];
        snprintf(name, sizeof name, "%d-%ld", way, round);
        int folder = dup(root);
        if (way == CREATE_IN_NEW_FOLDER) {
            mkdirat(root, name, 0777);
            close(folder);
            folder = openat(root, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        }
        int file = open_lock(way, folder, name);
        if (file < 0) {
            struct stat found;
            atomic_fetch_add(&all->errors[errno % ERRNOS], 1);
            atomic_fetch_add(&all->folder_there, fstat(folder, &found) == 0 && found.st_nlink > 0);
            int attempts = 1;
            while (file < 0 && attempts < ATTEMPTS) {
                file = open_lock(way, folder, name);
                attempts++;
            }
            atomic_fetch_add(&all->cured, file >= 0);
            int most = atomic_load(&all->most_attempts);
            while (attempts > most && !atomic_compare_exchange_weak(&all->most_attempts, &most, attempts)) {
            }
        }
        if (file >= 0) {
            flock(file, LOCK_EX | LOCK_NB);
            close(file);
        }
        close(folder);
    }
}

static long run(int way, int root) {
    shared *all = mmap(NULL, sizeof *all, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
    memset(all, 0, sizeof *all);
    time_t end = time(NULL) + SECONDS;
    for (int index = 0; index < WORKERS; index++) {
        if (fork() == 0) {
            work(all, way, root, index, end);
            _exit(0);
        }
    }
    while (wait(NULL) > 0) {
    }
    long failed = 0;
    printf("%s: %ld rounds of %d\n", names[way], atomic_load(&all->rounds) / 2, WORKERS);
    for (int error = 0; error < ERRNOS; error++) {
        long count = atomic_load(&all->errors[error]);
        failed += count;
        if (count > 0) {
            printf("  %ld times %s\n", count, strerror(error));
        }
    }
    printf("  %ld failed, folder there %ld, opened on a later attempt %ld, most attempts %d\n", failed,
           atomic_load(&all->folder_there), atomic_load(&all->cured), atomic_load(&all->most_attempts));
    fflush(stdout);
    return failed;
}

int main(void) {
    char path[] = "lock-race-XXXXXX";
    int root = open(mkdtemp(path), O_RDONLY | O_DIRECTORY);
    printf("%s, %ld processors\n", path, sysconf(_SC_NPROCESSORS_ONLN));
    fflush(stdout);
    for (int way = 0; way < WAYS; way++) {
        run(way, root);
    }
    puts("fails always, so that the numbers are shown and nothing is promoted");
    return 1;
}
