#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cli.h"
#include "host_patience.h"
#include "commit_index.h"
#include "disk.h"
#include "download/sha256.h"
#include "naula/git.h"
#include "naula/memory.h"
#include "parallel.h"
#include "repo_file_internal.h"
#include "version_files.h"

#define FETCHED_LIMIT 1024
#define SPACE_SIZE 17
#define FETCH_TIME_LIMIT_MILLISECONDS (10u * 60u * 1000u)
#define COMMITS_TIME_LIMIT_MILLISECONDS (60u * 1000u)
#define FILES_TIME_LIMIT_MILLISECONDS (3u * 60u * 1000u)
#define BLOBS_ASKED 40
#define WORKERS_AT_A_HOST 8
#define FETCH_BYTE_LIMIT (1024ull * 1024ull * 1024ull)

typedef enum object_format { FORMAT_SHA1 = 0, FORMAT_SHA256 = 1 } object_format;

/** How much of a home's history is fetched: each holds what the ones before it do. */
typedef enum history_depth {
    DEPTH_COMMITS,
    /** Every commit, the tree of each and every version of `repo.json`, but no other file. */
    DEPTH_FILES,
    DEPTH_WHOLE
} history_depth;

/**
 * One home's branches as fetched into a scratch repo, under `refs/naula/<space>/`. `own` is the scratch repo of this home
 * alone where less than its whole history is fetched, NULL for a whole one in the scratch repo homes share. `index`
 * is made once a commit is asked for, and holds only what this home's own branches reach, as of this run's fetch: what
 * another run fetches into the scratch repo since takes nothing out of it.
 */
typedef struct fetched_home {
    char *url;
    char *own;
    history_depth depth;
    uint64_t spent_milliseconds;
    uint64_t spent_bytes;
    char space[SPACE_SIZE];
    object_format format;
    naula_status status;
    naula_refusal refusal;
    commit_index *index;
} fetched_home;

struct cli_history {
    naula_history reader;
    naula_providers *providers;
    cli_credentials *credentials;
    char *folder;
    char *scratch[2];
    int ready[2];
    fetched_home homes[FETCHED_LIMIT];
    size_t count;
    uint64_t time_limit;
    uint64_t byte_limit;
    int is_offline;
    int is_whole;
};

/** What one fetch may add to the scratch repo's packs, measured while git runs and again once it is done. */
typedef struct fetch_budget {
    char *packs;
    uint64_t before;
    uint64_t limit;
    int over;
} fetch_budget;

static const char *scratch_of(const cli_history *history, const fetched_home *home) {
    return home->own != NULL ? home->own : history->scratch[home->format];
}

/** A limit from the environment, as a whole number above 0, or `fallback`. */
static uint64_t limit_from(const char *name, uint64_t fallback) {
    char *text = cli_environment(name);
    char *end = NULL;
    unsigned long long value = text == NULL ? 0 : strtoull(text, &end, 10);
    int read = text != NULL && end != NULL && *end == '\0' && value > 0;
    naula_memory_release(text);
    return read ? (uint64_t)value : fallback;
}

#ifdef NAULA_TEST_HOOKS
/** NAULA_TEST_COMMITS_TIME_LIMIT_MS shortens the attempt at the commits alone and leaves the whole fetch its time. */
static uint64_t commits_time_limit(void) {
    return limit_from("NAULA_TEST_COMMITS_TIME_LIMIT_MS", COMMITS_TIME_LIMIT_MILLISECONDS);
}
#else
static uint64_t commits_time_limit(void) {
    return COMMITS_TIME_LIMIT_MILLISECONDS;
}
#endif

/** What is less than the whole arrives soon or not at all, and the whole history is still to be tried after it. */
static uint64_t time_limit_of(const cli_history *history, const fetched_home *home) {
    uint64_t shorter = home->depth == DEPTH_COMMITS ? commits_time_limit() : FILES_TIME_LIMIT_MILLISECONDS;
    uint64_t limit = home->own != NULL && shorter < history->time_limit ? shorter : history->time_limit;
    return limit > home->spent_milliseconds ? limit - home->spent_milliseconds : 1;
}

static uint64_t clock_milliseconds(void) {
    struct timespec now = {0, 0};
    timespec_get(&now, TIME_UTC);
    return (uint64_t)now.tv_sec * 1000u + (uint64_t)now.tv_nsec / 1000000u;
}

static int within_budget(void *context) {
    fetch_budget *budget = context;
    uint64_t now = 0;
    if (cli_folder_bytes(budget->packs, &now) == NAULA_OK && now > budget->before && now - budget->before > budget->limit) {
        budget->over = 1;
    }
    return !budget->over;
}

static const char *const scratch_names[2] = {"sha1.git", "sha256.git"};

static naula_status refuse_unreadable(const naula_place *home, naula_refusal *refusal) {
    naula_refuse(refusal, "unverifiable", "list a provider home or a url home beside it",
                 "the command line reads history through git, and a %s home names no repository to fetch",
                 home->kind == NAULA_HOME_WEB ? "web" : "numberless");
    return NAULA_REFUSED;
}

naula_status cli_history_lookup(cli_history *history, const naula_place *place, naula_repository *repository,
                                naula_refusal *refusal) {
    memset(repository, 0, sizeof *repository);
    repository->size = sizeof *repository;
    if (place->kind != NAULA_HOME_PROVIDER || place->number == 0) {
        return refuse_unreadable(place, refusal);
    }
    const naula_provider *provider = naula_providers_find(history->providers, place->provider, refusal);
    if (provider == NULL) {
        return NAULA_REFUSED;
    }
    const char *token = cli_credentials_token(history->credentials, place->provider, place->host);
    naula_status status = provider->lookup(provider->context, place->host, place->number, token, repository, refusal);
    if (status == NAULA_OK && !cli_clone_url_is_allowed(repository->clone_url)) {
        naula_refuse(refusal, "clone-url-refused", "ask the host for an https clone url",
                     "the host answered %s", repository->clone_url == NULL ? "no clone url"
                                                                           : "a clone url naula does not hand to git");
        naula_repository_release(repository);
        status = NAULA_REFUSED;
    }
    return status;
}

static void space_of(const char *url, char space[SPACE_SIZE]) {
    download_sha256 hash;
    char hex[DOWNLOAD_SHA256_HEX_SIZE];
    download_sha256_start(&hash);
    download_sha256_add(&hash, (const uint8_t *)url, strlen(url));
    download_sha256_hex(&hash, hex);
    memcpy(space, hex, SPACE_SIZE - 1);
    space[SPACE_SIZE - 1] = '\0';
}

static naula_status prepare_scratch(cli_history *history, object_format format, naula_refusal *refusal) {
    if (history->ready[format]) {
        return NAULA_OK;
    }
    naula_run_result result;
    naula_status status = NAULA_OK;
    if (!cli_exists(history->scratch[format])) {
        const char *sha1[] = {"init", "--quiet", "--bare", history->scratch[format], NULL};
        const char *sha256[] = {"init", "--quiet", "--bare", "--object-format=sha256", history->scratch[format], NULL};
        const char *const *arguments = format == FORMAT_SHA256 ? sha256 : sha1;
        status = cli_git(NULL, arguments, &result, refusal);
        if (status == NAULA_OK) {
            naula_run_result_release(&result);
        }
    }
    history->ready[format] = status == NAULA_OK;
    return status;
}

static int is_format_mismatch(const naula_refusal *refusal) {
    return strstr(refusal->detail, "object format") != NULL || strstr(refusal->detail, "mismatched algorithms") != NULL;
}

static naula_status refuse_over_budget(const cli_history *history, naula_refusal *refusal) {
    naula_refuse(refusal, "fetch-too-large", "check the home serves the repository it names",
                 "fetching its history brought more than %llu bytes, past what naula reads",
                 (unsigned long long)history->byte_limit);
    return NAULA_REFUSED;
}

/** A file git writes while a pack arrives and renames once it is whole, so one is left only by a fetch cut short. */
static int is_temporary_pack(const char *name) {
    return strncmp(name, "tmp_pack_", 9) == 0 || strncmp(name, "tmp_idx_", 8) == 0;
}

#define REMOVAL_ATTEMPTS 50
#define REMOVAL_PAUSE_MILLISECONDS 20

#ifdef NAULA_TEST_HOOKS
/** NAULA_TEST_TEMPORARY_PACK_HELD fails that many removals of a temporary pack as if a process still held it open. */
static int is_held_by_test(void) {
    static unsigned long failed;
    char *text = cli_environment("NAULA_TEST_TEMPORARY_PACK_HELD");
    unsigned long wanted = text == NULL ? 0 : strtoul(text, NULL, 10);
    naula_memory_release(text);
    if (failed >= wanted) {
        return 0;
    }
    failed++;
    return 1;
}

/**
 * NAULA_TEST_PLANT_TEMPORARY_PACK names a temporary pack written once the fetch's snapshot is taken, as git would, and
 * NAULA_TEST_PLANT_CONFIG_LOCK locks the scratch repo's config there, as a git killed while it writes it leaves it.
 */
static void plant_for_test(const char *scratch, const char *packs) {
    char *locks = cli_environment("NAULA_TEST_PLANT_CONFIG_LOCK");
    char *name = cli_environment("NAULA_TEST_PLANT_TEMPORARY_PACK");
    unsigned long error = 0;
    if (name != NULL) {
        disk_file_replace(packs, name, (const uint8_t *)"planted", 7, DISK_FOR_PLAN_STEP, &error);
    }
    if (locks != NULL) {
        disk_file_replace(scratch, "config.lock", (const uint8_t *)"", 0, DISK_FOR_PLAN_STEP, &error);
    }
    naula_memory_release(locks);
    naula_memory_release(name);
}

/**
 * NAULA_TEST_CACHE_HOLD_MS keeps the scratch repo locked that long before git runs, as a slow fetch would, and
 * NAULA_TEST_DIE_HOLDING_CACHE ends the process there, as one killed mid-fetch would, releasing nothing itself.
 */
static void linger_for_test(void) {
    char *text = cli_environment("NAULA_TEST_CACHE_HOLD_MS");
    unsigned long hold = text == NULL ? 0 : strtoul(text, NULL, 10);
    naula_memory_release(text);
    cli_pause_milliseconds((unsigned)hold);
    char *die = cli_environment("NAULA_TEST_DIE_HOLDING_CACHE");
    if (die != NULL) {
        _Exit(70);
    }
}

/**
 * NAULA_TEST_SWAPS_AFTER_FETCH=<folder>|<other> puts the repository at `<other>` in the place of the one at `<folder>`
 * once the run fetched one, as a server does that answers a second connection with another repository.
 */
static void swap_for_test(void) {
    char *swap = cli_environment("NAULA_TEST_SWAPS_AFTER_FETCH");
    char *other = swap == NULL ? NULL : strchr(swap, '|');
    char *before = NULL;
    if (other != NULL) {
        *other++ = '\0';
        before = cli_format("%s.before", swap);
        if (before != NULL && !cli_exists(before) && rename(swap, before) == 0) {
            rename(other, swap);
        }
    }
    naula_memory_release(before);
    naula_memory_release(swap);
}
#else
static int is_held_by_test(void) {
    return 0;
}

static void plant_for_test(const char *scratch, const char *packs) {
    (void)scratch;
    (void)packs;
}

static void linger_for_test(void) {
}

static void swap_for_test(void) {
}
#endif

/** Removes one file a stopped git left, trying again a bounded number of times while something still holds it open. */
static naula_status remove_left_file(const char *folder, const char *name, unsigned long *error) {
    char *path = cli_join(folder, name);
    if (path == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = NAULA_REFUSED;
    for (int attempt = 0; attempt < REMOVAL_ATTEMPTS && status == NAULA_REFUSED; attempt++) {
        if (attempt > 0) {
            cli_pause_milliseconds(REMOVAL_PAUSE_MILLISECONDS);
        }
        status = is_held_by_test() ? NAULA_REFUSED : disk_file_remove(folder, name, DISK_FOR_PLAN_STEP, error);
        if (status == NAULA_NOT_FOUND || (status == NAULA_REFUSED && !cli_exists(path))) {
            status = NAULA_OK;
        }
    }
    naula_memory_release(path);
    return status;
}

static int is_named_in(char *const *names, size_t count, const char *name) {
    for (size_t index = 0; index < count; index++) {
        if (strcmp(names[index], name) == 0) {
            return 1;
        }
    }
    return 0;
}

/**
 * Removes the temporary pack files in `packs` that were not there before this fetch began, so a refused fetch leaves
 * none of its own behind and never touches one another run's fetch into the shared cache is writing. One of its own
 * still held open past the retries refuses, naming it.
 */
static naula_status remove_stopped_packs(const char *packs, char *const *before, size_t before_count,
                                         naula_refusal *refusal) {
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    if (disk_names(packs, &names, &count, &error) != NAULA_OK) {
        return NAULA_OK;
    }
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        if (is_temporary_pack(names[index]) && !is_named_in(before, before_count, names[index])) {
            status = remove_left_file(packs, names[index], &error);
            if (status == NAULA_REFUSED) {
                naula_refuse(refusal, "temporary-pack-held", "close what holds it open, then run again",
                             "the stopped fetch left %s/%s, which cannot be removed: error %lu", packs, names[index],
                             error);
            }
        }
    }
    disk_names_release(names, count);
    return status;
}

/** Whether git keeps `name` as the lock of a file it writes. No branch may end so. */
static int is_git_lock(const char *name) {
    size_t length = strlen(name);
    return length > 5 && strcmp(name + length - 5, ".lock") == 0;
}

/** Removes git's locks in `folder`, and `below` it where that is set. One that stays is left for git to refuse. */
static naula_status remove_locks_in(const char *folder, int below) {
    char **names = NULL;
    size_t count = 0;
    unsigned long error = 0;
    if (disk_names(folder, &names, &count, &error) != NAULA_OK) {
        return NAULA_OK;
    }
    naula_status status = NAULA_OK;
    for (size_t index = 0; status != NAULA_OUT_OF_MEMORY && index < count; index++) {
        if (is_git_lock(names[index])) {
            status = remove_left_file(folder, names[index], &error);
        } else if (below) {
            char *path = cli_join(folder, names[index]);
            status = path == NULL ? NAULA_OUT_OF_MEMORY : remove_locks_in(path, 1);
            naula_memory_release(path);
        }
    }
    disk_names_release(names, count);
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

/**
 * Removes the locks a killed git left on the scratch repo and on the home's branches, which fail every later fetch.
 *
 * @implNote Only for a holder of the lock of `scratch`: no other git writes there then.
 */
static naula_status remove_left_locks(const char *scratch, const fetched_home *home) {
    char *branches = cli_format("%s/refs/naula/%s", scratch, home->space);
    naula_status status = branches == NULL ? NAULA_OUT_OF_MEMORY : remove_locks_in(scratch, 0);
    if (status == NAULA_OK) {
        status = remove_locks_in(branches, 1);
    }
    naula_memory_release(branches);
    return status;
}

#define CACHE_WAIT_MILLISECONDS (3u * 60u * 1000u)
#define CACHE_POLL_MILLISECONDS 100u

static const char *const scratch_lock_names[2] = {"sha1.git.lock", "sha256.git.lock"};

#ifdef NAULA_TEST_HOOKS
/** NAULA_TEST_CACHE_WAIT_MS shortens how long a fetch waits for another run's lock on the scratch repo. */
static unsigned cache_wait_milliseconds(void) {
    char *text = cli_environment("NAULA_TEST_CACHE_WAIT_MS");
    unsigned long value = text == NULL ? 0 : strtoul(text, NULL, 10);
    naula_memory_release(text);
    return value == 0 ? CACHE_WAIT_MILLISECONDS : (unsigned)value;
}
#else
static unsigned cache_wait_milliseconds(void) {
    return CACHE_WAIT_MILLISECONDS;
}
#endif

static naula_status refuse_cache_busy(const char *path, const char *name, unsigned waited, naula_refusal *refusal) {
    const char *fix = strcmp(name, scratch_lock_names[FORMAT_SHA1]) == 0
                          ? "run again once the other naula holding history/sha1.git.lock in the history cache has finished"
                      : strcmp(name, scratch_lock_names[FORMAT_SHA256]) == 0
                          ? "run again once the other naula holding history/sha256.git.lock in the history cache has "
                            "finished"
                          : "run again once the other naula holding that lock in the history cache has finished";
    naula_refuse(refusal, "cache-busy", fix,
                 "another naula has held %s, fetching into this history cache, for over %u ms", path, waited);
    return NAULA_REFUSED;
}

/**
 * Locks the scratch repo whose lock file `name` is for one fetch and its cleanup, waiting a bounded time for another run's lock, so
 * no run removes or is refused for a pack another run writes.
 *
 * @implNote An operating system lock on a file that stays in place, never a file whose presence is the lock: the system
 * drops it when its holder ends however it ends, so no run ever judges another's lock abandoned and removes it.
 */
static naula_status lock_named(const cli_history *history, const char *name, disk_lock **lock, naula_refusal *refusal) {
    char *path = cli_join(history->folder, name);
    if (path == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    unsigned wait = cache_wait_milliseconds();
    unsigned waited = 0;
    naula_status status = NAULA_REFUSED;
    for (;;) {
        int busy = 0;
        unsigned long error = 0;
        status = disk_lock_try(history->folder, name, &busy, lock, &error);
        if (status == NAULA_REFUSED && !busy) {
            naula_refuse(refusal, "cache-unwritable", "check the history cache folder is writable",
                         "cannot lock %s: error %lu", path, error);
        }
        if (status != NAULA_REFUSED || !busy) {
            break;
        }
        if (waited >= wait) {
            status = refuse_cache_busy(path, name, waited, refusal);
            break;
        }
        cli_pause_milliseconds(CACHE_POLL_MILLISECONDS);
        waited += CACHE_POLL_MILLISECONDS;
    }
    naula_memory_release(path);
    return status;
}

static const char *own_folder_of(history_depth depth) {
    return depth == DEPTH_COMMITS ? "commits" : "files";
}

/** Locks the store of less than the whole this home alone has, so fetches of other homes go on beside it. */
static naula_status lock_own(const cli_history *history, const fetched_home *home, history_depth depth, disk_lock **lock,
                             naula_refusal *refusal) {
    char name[64];
    naula_status status = cli_make_folders_below(history->folder, own_folder_of(depth), refusal);
    snprintf(name, sizeof name, "%s/%s.git.lock", own_folder_of(depth), home->space);
    return status == NAULA_OK ? lock_named(history, name, lock, refusal) : status;
}

/**
 * Runs the fetch `arguments` name, every object kept in a pack (`fetch.unpackLimit=1`) so the bytes it brings can be
 * counted while it runs: a home that sends past the byte limit, or is still sending at the time limit however slowly it
 * trickles, is stopped and refused. All fetches of a home at one depth share these limits; a home whose fetch beside
 * others failed is tried once more alone, within new ones, since the others took their share of the line.
 */
static naula_status run_fetch(cli_history *history, fetched_home *home, const char *const *arguments,
                              naula_refusal *refusal) {
    naula_status status = remove_left_locks(scratch_of(history, home), home);
    if (status != NAULA_OK) {
        return status;
    }
    fetch_budget budget = {cli_join(scratch_of(history, home), "objects/pack"), 0, 0, 0};
    budget.limit = history->byte_limit > home->spent_bytes ? history->byte_limit - home->spent_bytes : 0;
    if (budget.packs == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    cli_folder_bytes(budget.packs, &budget.before);
    char **before = NULL;
    size_t before_count = 0;
    unsigned long error = 0;
    if (disk_names(budget.packs, &before, &before_count, &error) != NAULA_OK) {
        before = NULL;
        before_count = 0;
    }
    plant_for_test(scratch_of(history, home), budget.packs);
    linger_for_test();
    naula_run_limits limits = {sizeof limits, time_limit_of(history, home), within_budget, &budget};
    naula_run_result result;
    uint64_t started = clock_milliseconds();
    status = home->own != NULL
                 ? naula_git_run_without_lazy_fetch(home->own, arguments, NULL, 0, &limits, &result, refusal)
                 : naula_git_run_limited(scratch_of(history, home), arguments, NULL, 0, &limits, &result, refusal);
    uint64_t ended = clock_milliseconds();
    uint64_t after = budget.before;
    cli_folder_bytes(budget.packs, &after);
    home->spent_milliseconds += ended > started ? ended - started : 0;
    home->spent_bytes += after > budget.before ? after - budget.before : 0;
    if (status == NAULA_OK) {
        int failed = result.exit_code != 0;
        if (failed) {
            cli_git_refusal(arguments, &result, refusal);
        }
        naula_run_result_release(&result);
        status = failed ? NAULA_REFUSED : within_budget(&budget) ? NAULA_OK : refuse_over_budget(history, refusal);
    } else if (status == NAULA_REFUSED && budget.over) {
        status = refuse_over_budget(history, refusal);
    } else if (status == NAULA_TIMED_OUT) {
        naula_refuse(refusal, "fetch-too-slow", "run again once the home answers faster",
                     "fetching its history took longer than %llu ms",
                     (unsigned long long)limits.time_limit_milliseconds);
    }
    if (status != NAULA_OK && status != NAULA_OUT_OF_MEMORY) {
        naula_status removed = remove_stopped_packs(budget.packs, before, before_count, refusal);
        removed = removed == NAULA_OK ? remove_left_locks(scratch_of(history, home), home) : removed;
        status = removed == NAULA_OK ? status : removed;
    }
    disk_names_release(before, before_count);
    naula_memory_release(budget.packs);
    return status;
}

#define FETCH_SETTINGS                                                                                                 \
    "-c", "gc.auto=0", "-c", "maintenance.auto=false", "-c", "fetch.unpackLimit=1", "-c", "http.lowSpeedLimit=1",    \
        "-c", "http.lowSpeedTime=60"

/** A tree whose names are out of order is read differently by git's own commands, so a store that is judged takes none. */
#define JUDGED_SETTINGS FETCH_SETTINGS, "-c", "fetch.fsckObjects=true"

/**
 * Fetches the home's branches to its depth.
 *
 * @implNote Git accepts a filtered pack that lacks objects, so what a fetch of less than the whole brought is proven
 * complete after it (`holds_every_commit`, `complete_files`): else a home could leave out the version of repo.json that
 * drops it, which custody reads at every version it walks (spec 5.3), and stay admitted.
 */
static naula_status fetch_held(cli_history *history, fetched_home *home, naula_refusal *refusal) {
    char refspec[96];
    snprintf(refspec, sizeof refspec, "+refs/heads/*:refs/naula/%s/*", home->space);
    const char *filter = home->depth == DEPTH_COMMITS ? "--filter=tree:0" : "--filter=blob:none";
    const char *whole[] = {FETCH_SETTINGS, "fetch", "--quiet", "--no-tags", "--prune", "--end-of-options", home->url,
                           refspec, NULL};
    const char *less[] = {JUDGED_SETTINGS, "fetch", "--quiet", "--no-tags", "--prune", filter, "--end-of-options",
                          home->url, refspec, NULL};
    return run_fetch(history, home, home->own != NULL ? less : whole, refusal);
}

/** Git over the home's scratch repo, which asks no host for an object it lacks where it holds less than the whole. */
static naula_status run_in_scratch(const cli_history *history, const fetched_home *home, const char *const *arguments,
                                   naula_run_result *result, naula_refusal *refusal) {
    return home->own != NULL
               ? naula_git_run_without_lazy_fetch(home->own, arguments, NULL, 0, NULL, result, refusal)
               : naula_git_run(scratch_of(history, home), arguments, NULL, 0, result, refusal);
}

static naula_status succeed_in_scratch(const cli_history *history, const fetched_home *home,
                                       const char *const *arguments, naula_run_result *result,
                                       naula_refusal *refusal) {
    naula_status status = run_in_scratch(history, home, arguments, result, refusal);
    if (status == NAULA_OK && result->exit_code != 0) {
        cli_git_refusal(arguments, result, refusal);
        naula_run_result_release(result);
        return NAULA_REFUSED;
    }
    return status;
}

static naula_status refuse_incomplete(naula_refusal *refusal) {
    naula_refuse(refusal, "history-incomplete", "have the host serve the whole repository, not a shallow copy of it",
                 "the home names branches whose history it did not hand over, as a shallow repository does");
    return NAULA_REFUSED;
}

/** Whether the home names no branch at all, asked only where a fetch brought none: a shallow one reads the same. */
static naula_status confirm_empty(const cli_history *history, const fetched_home *home, naula_refusal *refusal) {
    const char *arguments[] = {"ls-remote", "--heads", "--end-of-options", home->url, NULL};
    naula_run_limits limits = {sizeof limits, time_limit_of(history, home), NULL, NULL};
    naula_run_result result;
    naula_status status =
        naula_git_run_limited(scratch_of(history, home), arguments, NULL, 0, &limits, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (result.exit_code != 0) {
        cli_git_refusal(arguments, &result, refusal);
        status = NAULA_REFUSED;
    } else if (result.output_length > 0) {
        status = refuse_incomplete(refusal);
    }
    naula_run_result_release(&result);
    return status;
}

/**
 * Refuses a fetch that left a branch of the home at what an earlier fetch brought, or brought none of those it names.
 *
 * @implNote Git rejects the branches of a shallow home with a warning and exits 0, its earlier refs untouched, and
 * leaves them out of FETCH_HEAD, which names every other branch, moved or not.
 */
static naula_status refuse_rejected_branches(const cli_history *history, const fetched_home *home,
                                             naula_refusal *refusal) {
    char *branches = cli_format("refs/naula/%s/", home->space);
    char *path = cli_join(scratch_of(history, home), "FETCH_HEAD");
    uint8_t *fetched = NULL;
    size_t length = 0;
    naula_run_result result;
    memset(&result, 0, sizeof result);
    naula_status status = branches == NULL || path == NULL ? NAULA_OUT_OF_MEMORY
                                                           : cli_read_file(path, &fetched, &length, refusal);
    if (status == NAULA_OK || status == NAULA_NOT_FOUND) {
        const char *arguments[] = {"for-each-ref", "--format=%(objectname)", branches, NULL};
        status = succeed_in_scratch(history, home, arguments, &result, refusal);
    }
    if (status == NAULA_OK) {
        int any = result.output_length > 0;
        size_t line_length = 0;
        for (char *line = result.output; any && status == NAULA_OK && *line != '\0'; line += line_length) {
            line_length = strcspn(line, "\r\n");
            size_t gap = strspn(line + line_length, "\r\n");
            line[line_length] = '\0';
            line_length += gap;
            status = fetched == NULL || strstr((const char *)fetched, line) == NULL ? refuse_incomplete(refusal) : NAULA_OK;
        }
        naula_run_result_release(&result);
        status = any ? status : confirm_empty(history, home, refusal);
    }
    naula_memory_release(fetched);
    naula_memory_release(path);
    naula_memory_release(branches);
    return status;
}

/** Whether the commits of the home's branches are all in its own scratch repo, down to every root. */
static int holds_every_commit(const fetched_home *home) {
    char branches[64];
    snprintf(branches, sizeof branches, "--glob=refs/naula/%s/*", home->space);
    const char *arguments[] = {"rev-list", "--quiet", branches, NULL};
    naula_run_result result;
    if (naula_git_run_without_lazy_fetch(home->own, arguments, NULL, 0, NULL, &result, NULL) != NAULA_OK) {
        return 0;
    }
    int whole = result.exit_code == 0;
    naula_run_result_release(&result);
    return whole;
}

/**
 * Drops the `remote.<url>` section a filtered fetch writes, a failed one too: while it stands, a git that does not know
 * GIT_NO_LAZY_FETCH asks the host for any object the scratch repo lacks, outside the fetch's limits.
 */
static int forgets_its_host(const fetched_home *home) {
    char *section = cli_format("remote.%s", home->url);
    if (section == NULL) {
        return 0;
    }
    const char *removal[] = {"config", "--local", "--remove-section", section, NULL};
    const char *left[] = {"config", "--local", "--get-regexp", "^remote[.]", NULL};
    naula_run_result result;
    if (naula_git_run(home->own, removal, NULL, 0, &result, NULL) == NAULA_OK) {
        naula_run_result_release(&result);
    }
    naula_memory_release(section);
    if (naula_git_run(home->own, left, NULL, 0, &result, NULL) != NAULA_OK) {
        return 0;
    }
    int none = result.exit_code == 1;
    naula_run_result_release(&result);
    return none;
}

static naula_status prepare_own(const fetched_home *home, naula_refusal *refusal) {
    char *head = cli_join(home->own, "HEAD");
    if (head == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    int is_made = cli_exists(head);
    naula_memory_release(head);
    if (is_made) {
        return NAULA_OK;
    }
    const char *arguments[] = {"init", "--quiet", "--bare", home->own, NULL};
    naula_run_result result;
    naula_status status = cli_git(NULL, arguments, &result, refusal);
    if (status == NAULA_OK) {
        naula_run_result_release(&result);
    }
    return status;
}

/** Fetches the blobs `ids` name, `count` of them, at most BLOBS_ASKED. */
static naula_status fetch_blobs(cli_history *history, fetched_home *home, char (*ids)[65], size_t count,
                                naula_refusal *refusal) {
    const char *arguments[32 + BLOBS_ASKED] = {JUDGED_SETTINGS, "-c", "fetch.negotiationAlgorithm=noop", "fetch",
                                               "--quiet", "--no-tags", "--filter=blob:none", "--end-of-options",
                                               home->url};
    size_t length = 0;
    while (arguments[length] != NULL) {
        length++;
    }
    for (size_t index = 0; index < count; index++) {
        arguments[length++] = ids[index];
    }
    return run_fetch(history, home, arguments, refusal);
}

/**
 * Fetches every version of `repo.json` the home's trees name and the store lacks, unless the run is offline; `*complete` is
 * 1 once none is missing.
 *
 * @implNote Without the noop negotiation (git 2.27) a fetch tells the host it has the commits, and the host sends none of
 * their files. An older git refuses the setting, and the whole history is fetched as for a host that cannot filter.
 */
static naula_status complete_files(cli_history *history, fetched_home *home, int *complete, naula_refusal *refusal) {
    char branches[64];
    char (*ids)[65] = NULL;
    size_t count = 0;
    *complete = 0;
    snprintf(branches, sizeof branches, "refs/naula/%s/", home->space);
    naula_status status = version_files_missing(home->own, branches, &ids, &count, refusal);
    *complete = status == NAULA_OK && count == 0;
    for (size_t first = 0; !history->is_offline && status == NAULA_OK && first < count; first += BLOBS_ASKED) {
        size_t left = count - first;
        status = fetch_blobs(history, home, ids + first, left < BLOBS_ASKED ? left : BLOBS_ASKED, refusal);
    }
    naula_memory_release(ids);
    if (status == NAULA_OK && !*complete && !history->is_offline && forgets_its_host(home)) {
        status = version_files_missing(home->own, branches, &ids, &count, refusal);
        *complete = status == NAULA_OK && count == 0;
        naula_memory_release(ids);
    }
    return status;
}

static naula_status load_index(const cli_history *history, fetched_home *home, naula_refusal *refusal) {
    char prefix[64];
    snprintf(prefix, sizeof prefix, "refs/naula/%s/", home->space);
    return commit_index_load(scratch_of(history, home), prefix, &home->index, refusal);
}

/**
 * Whether the store of less than the whole lacks nothing its depth promises, what it lacks fetched where it can be.
 *
 * @implNote Asked while the store is locked, and the index made before it is let go: another run may move the branches to
 * commits whose files it never gets, and of a commit in the index `missing` is taken for a file that is not there.
 */
static int is_proven(cli_history *history, fetched_home *home) {
    int complete = 1;
    return holds_every_commit(home) && (home->depth != DEPTH_FILES ||
                                        complete_files(history, home, &complete, &home->refusal) == NAULA_OK) &&
           complete && load_index(history, home, &home->refusal) == NAULA_OK;
}

static char *own_store_of(const cli_history *history, const fetched_home *home) {
    return cli_format("%s/%s/%s.git", history->folder, own_folder_of(home->depth), home->space);
}

/** The file that says the home's whole history was fetched after what its store of less holds, below the history cache. */
static void passed_mark_of(const fetched_home *home, char below[64]) {
    snprintf(below, 64, "files/%s.passed", home->space);
}

static int is_passed(const cli_history *history, const fetched_home *home) {
    char below[64];
    passed_mark_of(home, below);
    char *path = cli_join(history->folder, below);
    int passed = path == NULL || cli_exists(path);
    naula_memory_release(path);
    return passed;
}

static naula_status refuse_mark(const char *below, unsigned long error, naula_refusal *refusal) {
    char why[256];
    disk_error_text(error, why, sizeof why);
    naula_refuse(refusal, "cache-write-failed", "free the file in the history cache", "history/%s: %s", below, why);
    return NAULA_REFUSED;
}

/** Leaves the home with no store of its own, its whole history still to be tried within limits of its own. */
static void forget_own(fetched_home *home) {
    commit_index_release(home->index);
    naula_memory_release(home->own);
    home->index = NULL;
    home->own = NULL;
    home->spent_milliseconds = 0;
    home->spent_bytes = 0;
}

static naula_status take_mark_away(const cli_history *history, const fetched_home *home, naula_refusal *refusal) {
    char below[64];
    unsigned long error = 0;
    passed_mark_of(home, below);
    return !is_passed(history, home) || disk_file_remove(history->folder, below, DISK_FOR_NAULA_FILE, &error) == NAULA_OK
               ? NAULA_OK
               : refuse_mark(below, error, refusal);
}

/** Marks the home's store of less than the whole, where there is one, as older than the whole history just fetched. */
static naula_status put_mark(const cli_history *history, const fetched_home *home, naula_refusal *refusal) {
    char below[64];
    unsigned long error = 0;
    snprintf(below, sizeof below, "files/%s.git", home->space);
    char *store = cli_join(history->folder, below);
    if (store == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    int is_kept = cli_exists(store);
    naula_memory_release(store);
    if (!is_kept) {
        return NAULA_OK;
    }
    disk_lock *lock = NULL;
    naula_status status = lock_own(history, home, DEPTH_FILES, &lock, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    passed_mark_of(home, below);
    if (disk_file_replace(history->folder, below, (const uint8_t *)"", 0, DISK_FOR_NAULA_FILE, &error) != NAULA_OK) {
        status = refuse_mark(below, error, refusal);
    }
    disk_lock_release(lock);
    return status;
}

static naula_status fetch_into(cli_history *history, fetched_home *home, naula_refusal *refusal) {
    disk_lock *lock = NULL;
    naula_status status = lock_named(history, scratch_lock_names[home->format], &lock, refusal);
    if (status == NAULA_OK) {
        status = prepare_scratch(history, home->format, refusal);
    }
    if (status == NAULA_OK) {
        status = fetch_held(history, home, refusal);
    }
    if (status == NAULA_OK) {
        status = refuse_rejected_branches(history, home, refusal);
    }
    if (status == NAULA_OK) {
        status = put_mark(history, home, refusal);
    }
    disk_lock_release(lock);
    return status;
}

/**
 * Fetches less than the home's whole history: 2 s for a repo of 3 GB. The scratch repo is this home's alone, so what its
 * host leaves out shapes no other home's answer. A fetch not proven complete leaves `own` NULL.
 */
static naula_status fetch_own(cli_history *history, fetched_home *home) {
    home->own = own_store_of(history, home);
    if (home->own == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    disk_lock *lock = NULL;
    naula_status status = lock_own(history, home, home->depth, &lock, &home->refusal);
    if (status == NAULA_OK) {
        status = prepare_own(home, &home->refusal);
    }
    if (status == NAULA_OK) {
        status = fetch_held(history, home, &home->refusal);
    }
    if (status == NAULA_OK) {
        status = refuse_rejected_branches(history, home, &home->refusal);
    }
    int is_made = lock != NULL && cli_exists(home->own);
    int proven = is_made && forgets_its_host(home) && status == NAULA_OK && is_proven(history, home);
    int forgotten = is_made && forgets_its_host(home);
    if (status == NAULA_OK && (!proven || !forgotten)) {
        status = NAULA_REFUSED;
    }
    if (status == NAULA_OK && home->depth == DEPTH_FILES) {
        status = take_mark_away(history, home, &home->refusal);
    }
    disk_lock_release(lock);
    if (status != NAULA_OK) {
        forget_own(home);
    }
    return status;
}

static int has_any_branch(cli_history *history, const fetched_home *home) {
    char *branches = cli_format("refs/naula/%s/", home->space);
    if (branches == NULL) {
        return 1;
    }
    const char *arguments[] = {"for-each-ref", "--count=1", "--format=%(refname)", branches, NULL};
    naula_run_result result;
    naula_refusal refusal = cli_fresh_refusal();
    int any = 1;
    if (succeed_in_scratch(history, home, arguments, &result, &refusal) == NAULA_OK) {
        any = result.output_length > 0;
        naula_run_result_release(&result);
    }
    naula_memory_release(branches);
    return any;
}

/**
 * Takes what an earlier run fetched into the home's own store; `*found` is 0 where there is none or the whole is newer.
 *
 * @implNote One that is newer than the whole and not complete is refused: the whole would answer with what the home said
 * before, as a version that dropped it.
 */
static naula_status recall_own(cli_history *history, fetched_home *home, int *found) {
    disk_lock *lock = NULL;
    *found = 0;
    home->depth = DEPTH_FILES;
    home->own = own_store_of(history, home);
    if (home->own == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = cli_exists(home->own) ? lock_own(history, home, home->depth, &lock, &home->refusal) : NAULA_OK;
    *found = status == NAULA_OK && lock != NULL && !is_passed(history, home) && has_any_branch(history, home);
    if (*found && (!forgets_its_host(home) || !is_proven(history, home))) {
        home->refusal = cli_fresh_refusal();
        naula_refuse(&home->refusal, "offline", "run it once while online",
                     "offline, and the last fetch of the home did not bring all of it");
        status = NAULA_UNREACHABLE;
    }
    disk_lock_release(lock);
    if (!*found || status != NAULA_OK) {
        forget_own(home);
        home->depth = DEPTH_WHOLE;
    }
    return status;
}

/** Finds what an earlier run fetched of the home. */
static naula_status recall_home(cli_history *history, fetched_home *home) {
    int found = 0;
    naula_status status = home->depth != DEPTH_WHOLE ? recall_own(history, home, &found) : NAULA_OK;
    if (found || status != NAULA_OK) {
        return status;
    }
    for (int format = FORMAT_SHA1; format <= FORMAT_SHA256; format++) {
        home->format = (object_format)format;
        if (cli_exists(history->scratch[format]) && has_any_branch(history, home)) {
            return NAULA_OK;
        }
    }
    naula_refuse(&home->refusal, "offline", "run it once while online", "offline, and the home was not fetched before");
    return NAULA_UNREACHABLE;
}

/** Whether the whole history would be refused as its commits were: it is larger, and waits for the same lock. */
static int refuses_the_whole_too(const naula_refusal *refusal) {
    return strcmp(refusal->code, "fetch-too-large") == 0 || strcmp(refusal->code, "cache-busy") == 0;
}

static naula_status fetch_online(cli_history *history, fetched_home *home) {
    naula_status status = home->depth != DEPTH_WHOLE ? fetch_own(history, home) : NAULA_REFUSED;
    if (status != NAULA_OK && status != NAULA_OUT_OF_MEMORY && !refuses_the_whole_too(&home->refusal)) {
        home->depth = DEPTH_WHOLE;
        home->refusal = cli_fresh_refusal();
        status = fetch_into(history, home, &home->refusal);
    }
    if (status == NAULA_REFUSED && is_format_mismatch(&home->refusal)) {
        home->format = FORMAT_SHA256;
        home->refusal = cli_fresh_refusal();
        status = fetch_into(history, home, &home->refusal);
    }
    if (status == NAULA_REFUSED && strcmp(home->refusal.code, "git-failed") == 0) {
        status = NAULA_UNREACHABLE;
        memcpy(home->refusal.code, "fetch-failed", sizeof "fetch-failed");
    }
    if (status == NAULA_OK) {
        swap_for_test();
    }
    return status;
}

/** Fetches the home again while its connection is lost and the run is patient with its host. */
static naula_status fetch_patiently(cli_history *history, fetched_home *home) {
    const history_depth depth = home->depth;
    const object_format format = home->format;
    for (;;) {
        naula_status status = fetch_online(history, home);
        int is_lost = status == NAULA_UNREACHABLE && host_patience_is_lost(home->refusal.detail);
        if (!is_lost || !host_patience_ask(home->url, 0)) {
            return status;
        }
        home->depth = depth;
        home->format = format;
        home->refusal = cli_fresh_refusal();
    }
}

/** Whether `fetched` answers for `url`: a deeper history answers what a shallower one would. */
static int serves_as(const fetched_home *fetched, const char *url, history_depth depth) {
    return strcmp(fetched->url, url) == 0 && fetched->depth >= depth;
}

/**
 * Fetches the home's branches once in a run. A fetch that fails is NAULA_UNREACHABLE, never NAULA_NOT_FOUND: a
 * provider already answered that the repository exists, so git failing says only that it could not be read now.
 */
static naula_status fetch_home(cli_history *history, const char *url, history_depth depth, fetched_home **found,
                               naula_refusal *refusal) {
    depth = history->is_whole ? DEPTH_WHOLE : depth;
    for (size_t index = 0; index < history->count; index++) {
        if (serves_as(&history->homes[index], url, depth)) {
            *found = &history->homes[index];
            if (refusal != NULL && (*found)->status != NAULA_OK) {
                *refusal = (*found)->refusal;
            }
            return (*found)->status;
        }
    }
    if (history->count >= FETCHED_LIMIT) {
        naula_refuse(refusal, "too-many-homes", "resolve fewer repos in one run", "more than %d homes in one run",
                     FETCHED_LIMIT);
        return NAULA_REFUSED;
    }
    fetched_home *home = &history->homes[history->count];
    memset(home, 0, sizeof *home);
    home->depth = depth;
    home->url = naula_memory_duplicate_text(url);
    if (home->url == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    history->count++;
    space_of(url, home->space);
    home->refusal = cli_fresh_refusal();
    home->status = history->is_offline ? recall_home(history, home) : fetch_patiently(history, home);
    cli_refusal_conceal(&home->refusal, url);
    *found = home;
    if (refusal != NULL && home->status != NAULA_OK) {
        *refusal = home->refusal;
    }
    return home->status;
}

static int is_fetched(const cli_history *history, const char *url) {
    for (size_t index = 0; index < history->count; index++) {
        if (serves_as(&history->homes[index], url, DEPTH_FILES)) {
            return 1;
        }
    }
    return 0;
}

typedef struct together {
    cli_history *history;
    size_t first;
} together;

static void fetch_one(void *context, size_t index) {
    const together *run = context;
    fetched_home *home = &run->history->homes[run->first + index];
    home->status = fetch_own(run->history, home);
}

#ifdef NAULA_TEST_HOOKS
/** NAULA_TEST_FETCH_ALONE has each home fetched when it is asked for, as one a fetch beside others did not bring is. */
static int is_fetching_alone(void) {
    char *text = cli_environment("NAULA_TEST_FETCH_ALONE");
    int alone = text != NULL;
    naula_memory_release(text);
    return alone;
}
#else
static int is_fetching_alone(void) {
    return 0;
}
#endif

void cli_history_fetch_together(cli_history *history, const char *const *urls, size_t count) {
    size_t first = history->count;
    if (history->is_offline || history->is_whole || is_fetching_alone()) {
        return;
    }
    for (size_t index = 0; index < count && history->count < FETCHED_LIMIT; index++) {
        fetched_home *home = &history->homes[history->count];
        if (!cli_clone_url_is_allowed(urls[index]) || is_fetched(history, urls[index])) {
            continue;
        }
        memset(home, 0, sizeof *home);
        home->url = naula_memory_duplicate_text(urls[index]);
        if (home->url == NULL) {
            break;
        }
        home->depth = DEPTH_FILES;
        home->refusal = cli_fresh_refusal();
        space_of(home->url, home->space);
        history->count++;
    }
    together run = {history, first};
    cli_for_each(history->count - first, WORKERS_AT_A_HOST, fetch_one, &run);
    size_t kept = first;
    for (size_t index = first; index < history->count; index++) {
        if (history->homes[index].status == NAULA_OK) {
            history->homes[kept++] = history->homes[index];
        } else {
            naula_memory_release(history->homes[index].url);
        }
    }
    history->count = kept;
}

static int is_safe_branch(const char *ref) {
    return ref != NULL && repo_file_is_branch(ref) && strstr(ref, "..") == NULL;
}

/** Whether `refs/naula/<space>/<branch>` names a commit in the scratch repo. */
static naula_status has_branch(cli_history *history, const fetched_home *home, const char *branch, int *exists,
                               naula_refusal *refusal) {
    char *name = cli_format("refs/naula/%s/%s^{commit}", home->space, branch);
    if (name == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    const char *arguments[] = {"rev-parse", "--verify", "--quiet", name, NULL};
    naula_run_result result;
    naula_status status = run_in_scratch(history, home, arguments, &result, refusal);
    naula_memory_release(name);
    if (status == NAULA_OK) {
        *exists = result.exit_code == 0;
        naula_run_result_release(&result);
    }
    return status;
}

/** Looks `id` up among the commits the home's own branches reach; `*reachable` is 0 for any other. */
static naula_status find_commit(const cli_history *history, fetched_home *home, const char *id, naula_commit *commit,
                                int *reachable, naula_refusal *refusal) {
    *reachable = 0;
    if (home->index == NULL) {
        naula_status status = load_index(history, home, refusal);
        if (status != NAULA_OK) {
            return status;
        }
    }
    *reachable = commit_index_find(home->index, id, commit);
    return NAULA_OK;
}

/** Asks git whether a branch of the home holds `commit`, never just the scratch repo another home's fetch filled. */
static naula_status ask_on_a_branch(const cli_history *history, const fetched_home *home, const char *commit, int *reachable,
                                    naula_refusal *refusal) {
    char *branches = cli_format("refs/naula/%s/", home->space);
    if (branches == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    const char *arguments[] = {"for-each-ref", "--count=1", "--format=%(refname)", "--contains", commit, branches, NULL};
    naula_run_result result;
    naula_status status = succeed_in_scratch(history, home, arguments, &result, refusal);
    naula_memory_release(branches);
    if (status == NAULA_OK) {
        *reachable = result.output_length > 0;
        naula_run_result_release(&result);
    }
    return status;
}

static naula_status has_commit(const cli_history *history, const fetched_home *home, const char *commit, int *exists,
                               naula_refusal *refusal) {
    char *name = cli_format("%s^{commit}", commit);
    if (name == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    const char *arguments[] = {"cat-file", "-e", name, NULL};
    naula_run_result result;
    naula_status status = run_in_scratch(history, home, arguments, &result, refusal);
    naula_memory_release(name);
    if (status == NAULA_OK) {
        *exists = result.exit_code == 0;
        naula_run_result_release(&result);
    }
    return status;
}

/**
 * Whether a branch of the home holds `commit`. What the index does not hold is asked of git: a push since it was made may
 * have brought the commit, and git also takes the id of a tag for the commit it names.
 */
static naula_status on_a_branch(const cli_history *history, fetched_home *home, const char *commit, int *reachable,
                                naula_refusal *refusal) {
    naula_commit ignored;
    naula_status status = find_commit(history, home, commit, &ignored, reachable, refusal);
    int exists = 0;
    if (status == NAULA_OK && !*reachable) {
        status = has_commit(history, home, commit, &exists, refusal);
    }
    if (status == NAULA_OK && exists) {
        status = ask_on_a_branch(history, home, commit, reachable, refusal);
    }
    return status;
}

static naula_status fetch_place(cli_history *history, const naula_place *place, history_depth depth,
                                fetched_home **home, naula_refusal *refusal) {
    naula_repository repository;
    naula_status status = cli_history_lookup(history, place, &repository, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    status = fetch_home(history, repository.clone_url, depth, home, refusal);
    naula_repository_release(&repository);
    return status;
}

static naula_status refuse_missing(const char *ref, naula_refusal *refusal) {
    naula_refuse(refusal, "missing_commit_or_ref", "name a branch or a commit the home has",
                 "the home has no branch or commit %.120s", ref);
    return NAULA_REFUSED;
}

/**
 * The revision `ref` names on the fetched home: `refs/naula/<space>/<branch>` for a branch it has, or a whole commit
 * one of its own branches reaches, never one only another home's fetch brought into the scratch repo; refused
 * `missing_commit_or_ref` for neither.
 */
static naula_status home_revision(cli_history *history, const naula_place *place, const char *ref,
                                  history_depth depth, fetched_home **home, char **revision, naula_refusal *refusal) {
    *revision = NULL;
    if (place->kind != NAULA_HOME_PROVIDER || place->number == 0) {
        return refuse_unreadable(place, refusal);
    }
    int is_commit = repo_file_is_commit(ref);
    if (!is_commit && !is_safe_branch(ref)) {
        return refuse_missing(ref, refusal);
    }
    naula_status status = fetch_place(history, place, depth, home, refusal);
    int exists = 0;
    if (status == NAULA_OK && is_commit) {
        status = on_a_branch(history, *home, ref, &exists, refusal);
    } else if (status == NAULA_OK) {
        status = has_branch(history, *home, ref, &exists, refusal);
    }
    if (status != NAULA_OK) {
        return status;
    }
    if (!exists) {
        return refuse_missing(ref, refusal);
    }
    *revision = is_commit ? naula_memory_duplicate_text(ref) : cli_format("refs/naula/%s/%s", (*home)->space, ref);
    return *revision == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status history_contains(void *context, const naula_place *place, const char *ref, const char *commit,
                                     int *contained, naula_refusal *refusal) {
    cli_history *history = context;
    fetched_home *home = NULL;
    char *revision = NULL;
    *contained = 0;
    if (!repo_file_is_commit(commit)) {
        return refuse_missing(commit, refusal);
    }
    naula_status status = home_revision(history, place, ref, DEPTH_FILES, &home, &revision, refusal);
    int exists = 0;
    if (status == NAULA_OK) {
        naula_commit ignored;
        status = find_commit(history, home, commit, &ignored, &exists, refusal);
    }
    if (status == NAULA_OK && !exists) {
        status = has_commit(history, home, commit, &exists, refusal);
    }
    if (status == NAULA_OK && exists) {
        status = naula_git_is_ancestor(scratch_of(history, home), commit, revision, contained, refusal);
    }
    naula_memory_release(revision);
    return status;
}

static naula_status history_commit(void *context, const naula_place *place, const char *ref, naula_commit *commit,
                                   naula_refusal *refusal) {
    cli_history *history = context;
    fetched_home *home = NULL;
    char *revision = NULL;
    naula_status status = home_revision(history, place, ref, DEPTH_FILES, &home, &revision, refusal);
    int is_indexed = 0;
    if (status == NAULA_OK && repo_file_is_commit(ref)) {
        status = find_commit(history, home, ref, commit, &is_indexed, refusal);
    }
    if (status == NAULA_OK && !is_indexed) {
        status = naula_git_commit(scratch_of(history, home), revision, commit, refusal);
    }
    naula_memory_release(revision);
    return status;
}

static naula_status history_root(void *context, const naula_place *place, const char *ref, char root[65],
                                 naula_refusal *refusal) {
    cli_history *history = context;
    fetched_home *home = NULL;
    char *revision = NULL;
    root[0] = '\0';
    naula_status status = home_revision(history, place, ref, DEPTH_FILES, &home, &revision, refusal);
    if (status == NAULA_OK) {
        status = naula_git_first_parent_root(scratch_of(history, home), revision, root, refusal);
    }
    naula_memory_release(revision);
    return status;
}

/** Whether the store holds the object `name` names; a name git cannot resolve is one it does not hold. */
static naula_status holds_object(const cli_history *history, const fetched_home *home, const char *name, int *held,
                                 naula_refusal *refusal) {
    const char *arguments[] = {"cat-file", "-e", name, NULL};
    naula_run_result result;
    naula_status status = run_in_scratch(history, home, arguments, &result, refusal);
    *held = status == NAULA_OK && result.exit_code == 0;
    if (status == NAULA_OK) {
        naula_run_result_release(&result);
    }
    return status;
}

/**
 * Refuses a file the tree of `commit` names and the store lacks, as where another run's fetch is between the two. A
 * folder is held like every tree, and a submodule is no file.
 */
static naula_status refuse_named_but_lacking(const cli_history *history, const fetched_home *home, const char *commit,
                                             const char *path, naula_refusal *refusal) {
    const char *arguments[] = {"ls-tree", commit, "--", path, NULL};
    char id[65] = "";
    char kind[16] = "";
    int held = 0;
    naula_run_result result;
    naula_status status = succeed_in_scratch(history, home, arguments, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    int is_file = sscanf(result.output, "%*s %15s %64s", kind, id) == 2 && strcmp(kind, "blob") == 0;
    naula_run_result_release(&result);
    status = is_file ? holds_object(history, home, id, &held, refusal) : NAULA_OK;
    if (status != NAULA_OK || !is_file || held) {
        return status;
    }
    naula_refuse(refusal, "history-incomplete", "run it again", "%s names a %s that was not fetched", commit, path);
    return NAULA_UNREACHABLE;
}

/** Asks git for the file at `commit`, one the home has; `*bytes` stays NULL when it has none. */
static naula_status ask_file(const cli_history *history, const fetched_home *home, const char *commit, const char *path,
                             uint8_t **bytes, size_t *length, naula_refusal *refusal) {
    char *object = cli_format("%s:%s", commit, path);
    if (object == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    const char *arguments[] = {"cat-file", "blob", object, NULL};
    naula_run_result result;
    naula_status status = run_in_scratch(history, home, arguments, &result, refusal);
    naula_memory_release(object);
    if (status != NAULA_OK) {
        return status;
    }
    int is_held = result.exit_code == 0;
    if (is_held) {
        *bytes = (uint8_t *)result.output;
        *length = result.output_length;
        result.output = NULL;
    }
    naula_run_result_release(&result);
    return is_held || home->own == NULL ? NAULA_OK : refuse_named_but_lacking(history, home, commit, path, refusal);
}

static naula_status history_read_file(void *context, const naula_place *place, const char *commit, const char *path,
                                      uint8_t **bytes, size_t *length, naula_refusal *refusal) {
    cli_history *history = context;
    fetched_home *home = NULL;
    char *revision = NULL;
    *bytes = NULL;
    *length = 0;
    if (!repo_file_is_commit(commit) || strcmp(path, "repo.json") != 0) {
        return refuse_missing(commit, refusal);
    }
    naula_status status = home_revision(history, place, commit, DEPTH_FILES, &home, &revision, refusal);
    naula_memory_release(revision);
    int known = 0;
    if (status == NAULA_OK) {
        status = commit_index_file(home->index, commit, &known, bytes, length, refusal);
    }
    if (status == NAULA_OK && !known) {
        status = ask_file(history, home, commit, path, bytes, length, refusal);
    }
    if (status == NAULA_OK && *bytes == NULL) {
        naula_refuse(refusal, "missing_file_or_ref", "commit repo.json", "%s holds no %s", commit, path);
        return NAULA_REFUSED;
    }
    return status;
}

naula_status cli_history_holding(cli_history *history, const naula_place *place, const char *commit,
                                 const char **repository, naula_refusal *refusal) {
    fetched_home *home = NULL;
    char *revision = NULL;
    *repository = NULL;
    if (!repo_file_is_commit(commit)) {
        return refuse_missing(commit, refusal);
    }
    naula_status status = home_revision(history, place, commit, DEPTH_WHOLE, &home, &revision, refusal);
    naula_memory_release(revision);
    if (status == NAULA_OK) {
        *repository = scratch_of(history, home);
    }
    return status;
}

naula_status cli_history_id(cli_history *history, const char *url, const char *default_branch, const char *stated_id,
                            naula_id *id, char **working_branch, naula_refusal *refusal) {
    fetched_home *home = NULL;
    *working_branch = NULL;
    memset(id, 0, sizeof *id);
    id->size = sizeof *id;
    naula_status status = fetch_home(history, url, DEPTH_COMMITS, &home, refusal);
    int exists = 0;
    if (status == NAULA_OK) {
        status = has_branch(history, home, "development", &exists, refusal);
    }
    if (status != NAULA_OK) {
        return status;
    }
    const char *branch = exists ? "development" : default_branch;
    if (!exists && is_safe_branch(branch)) {
        status = has_branch(history, home, branch, &exists, refusal);
        if (status != NAULA_OK) {
            return status;
        }
    }
    if (!exists && !has_any_branch(history, home)) {
        naula_refuse(refusal, "repo-empty", "push a first commit to it",
                     "the home has no branch yet, so it holds no history to read");
        return NAULA_NOT_FOUND;
    }
    if (!is_safe_branch(branch) || !exists) {
        naula_refuse(refusal, "no-working-branch", "give the repo a development or default branch",
                     "the home has neither a development branch nor a default branch naula reads");
        return NAULA_REFUSED;
    }
    char *tip = cli_format("refs/naula/%s/%s", home->space, branch);
    *working_branch = naula_memory_duplicate_text(branch);
    if (tip == NULL || *working_branch == NULL) {
        naula_memory_release(tip);
        naula_memory_release(*working_branch);
        *working_branch = NULL;
        return NAULA_OUT_OF_MEMORY;
    }
    status = naula_git_repository_id(scratch_of(history, home), tip, stated_id, id, refusal);
    naula_memory_release(tip);
    if (status != NAULA_OK) {
        naula_memory_release(*working_branch);
        *working_branch = NULL;
    }
    return status;
}

static naula_status id_at_commit(cli_history *history, const fetched_home *home, const char *commit,
                                 const char *stated_id, int *same, const naula_id *wanted, naula_refusal *refusal) {
    naula_id found;
    memset(&found, 0, sizeof found);
    found.size = sizeof found;
    naula_status status = naula_git_repository_id(scratch_of(history, home), commit, stated_id, &found, refusal);
    if (status == NAULA_OK) {
        *same = naula_id_compare(&found, wanted) == 0;
        naula_id_release(&found);
    }
    return status;
}

static naula_status refuse_not_on_home(const char *commit, naula_refusal *refusal) {
    naula_refuse(refusal, "commit-not-on-home", "pin a commit that a branch of a home serving the true tip holds",
                 "no branch of the home holds %s", commit);
    return NAULA_REFUSED;
}

naula_status cli_history_check_commit(cli_history *history, const char *url, const char *commit, const char *id_text,
                                      naula_refusal *refusal) {
    fetched_home *home = NULL;
    naula_id wanted;
    memset(&wanted, 0, sizeof wanted);
    wanted.size = sizeof wanted;
    if (!repo_file_is_commit(commit)) {
        naula_refuse(refusal, "commit-invalid", "pin the dependency by a whole commit", "%s is not a whole commit", commit);
        return NAULA_REFUSED;
    }
    naula_status status = id_text == NULL ? NAULA_OK : naula_id_parse(id_text, strlen(id_text), &wanted, refusal);
    if (status == NAULA_OK) {
        status = fetch_home(history, url, DEPTH_COMMITS, &home, refusal);
    }
    int exists = 0;
    if (status == NAULA_OK) {
        status = on_a_branch(history, home, commit, &exists, refusal);
    }
    if (status == NAULA_OK && !exists) {
        status = refuse_not_on_home(commit, refusal);
    }
    if (status != NAULA_OK || id_text == NULL) {
        naula_id_release(&wanted);
        return status;
    }
    int same = 0;
    if (status == NAULA_OK) {
        status = id_at_commit(history, home, commit, NULL, &same, &wanted, refusal);
    }
    if (status == NAULA_OK && !same) {
        naula_refusal stated = cli_fresh_refusal();
        if (id_at_commit(history, home, commit, id_text, &same, &wanted, &stated) != NAULA_OK) {
            same = 0;
        }
    }
    if (status == NAULA_OK && !same) {
        naula_refuse(refusal, "commit-not-in-id", "pin a commit of the repo the id names",
                     "%s is not a commit of %s: its first-parent line neither starts at the id nor passes it",
                     commit, id_text);
        status = NAULA_REFUSED;
    }
    naula_id_release(&wanted);
    return status;
}

static naula_status count_range(const cli_history *history, const fetched_home *home, const char *from, const char *to,
                                size_t *count, naula_refusal *refusal) {
    char *range = cli_format("%s..%s", from, to);
    if (range == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    const char *arguments[] = {"rev-list", "--count", range, "--", NULL};
    naula_run_result result;
    naula_status status = succeed_in_scratch(history, home, arguments, &result, refusal);
    naula_memory_release(range);
    if (status == NAULA_OK) {
        *count = (size_t)strtoull(result.output, NULL, 10);
        naula_run_result_release(&result);
    }
    return status;
}

naula_status cli_history_count(cli_history *history, const naula_place *place, const char *from, const char *to,
                               int *holds_from, size_t *count, naula_refusal *refusal) {
    *holds_from = 0;
    *count = 0;
    naula_status status = history_contains(history, place, to, from, holds_from, refusal);
    fetched_home *home = NULL;
    if (status == NAULA_OK && *holds_from) {
        status = fetch_place(history, place, DEPTH_FILES, &home, refusal);
    }
    if (home == NULL || status != NAULA_OK) {
        return status;
    }
    return count_range(history, home, from, to, count, refusal);
}

/** The home at `url` with its history to `depth`, refused `commit-not-on-home` where no branch of it holds `commit`. */
static naula_status fetch_holding(cli_history *history, const char *url, const char *commit, history_depth depth,
                                  fetched_home **home, naula_refusal *refusal) {
    int exists = 0;
    if (!repo_file_is_commit(commit)) {
        return refuse_missing(commit, refusal);
    }
    naula_status status = fetch_home(history, url, depth, home, refusal);
    if (status == NAULA_OK) {
        status = on_a_branch(history, *home, commit, &exists, refusal);
    }
    return status == NAULA_OK && !exists ? refuse_not_on_home(commit, refusal) : status;
}

naula_status cli_history_held(cli_history *history, const char *url, const char *commit, const char **repository,
                              char branches[CLI_HELD_BRANCHES_SIZE], naula_refusal *refusal) {
    fetched_home *home = NULL;
    naula_status status = fetch_holding(history, url, commit, DEPTH_WHOLE, &home, refusal);
    *repository = NULL;
    if (status == NAULA_OK) {
        *repository = scratch_of(history, home);
        snprintf(branches, CLI_HELD_BRANCHES_SIZE, "refs/naula/%s/", home->space);
    }
    return status;
}

/** The commit `branch` of the home stands at, "" where it has no such branch. */
static naula_status branch_tip(const cli_history *history, const fetched_home *home, const char *branch, char tip[65],
                               naula_refusal *refusal) {
    char *name = cli_format("refs/naula/%s/%s^{commit}", home->space, branch);
    tip[0] = '\0';
    if (name == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    const char *arguments[] = {"rev-parse", "--verify", "--quiet", name, NULL};
    naula_run_result result;
    naula_status status = run_in_scratch(history, home, arguments, &result, refusal);
    naula_memory_release(name);
    if (status == NAULA_OK) {
        size_t length = strcspn(result.output, "\r\n");
        if (result.exit_code == 0 && length < 65) {
            memcpy(tip, result.output, length);
            tip[length] = '\0';
        }
        naula_run_result_release(&result);
    }
    return status;
}

/** Whether the tree of `commit` names `path` at all, as a file, a folder, a link or a submodule. */
static naula_status names_path(const cli_history *history, const fetched_home *home, const char *commit,
                               const char *path, int *named, naula_refusal *refusal) {
    const char *arguments[] = {"ls-tree", commit, "--", path, NULL};
    naula_run_result result;
    naula_status status = succeed_in_scratch(history, home, arguments, &result, refusal);
    *named = status == NAULA_OK && result.output_length > 0;
    if (status == NAULA_OK) {
        naula_run_result_release(&result);
    }
    return status;
}

/** The `repo.json` of `commit`; `*known` is 0 where its tree names one that is no file, which its host answers for. */
static naula_status file_of_commit(const cli_history *history, fetched_home *home, const char *commit, int *known,
                                   uint8_t **bytes, size_t *length, naula_refusal *refusal) {
    int named = 0;
    naula_status status = commit_index_file(home->index, commit, known, bytes, length, refusal);
    if (status == NAULA_OK && *known && *bytes == NULL) {
        status = names_path(history, home, commit, "repo.json", &named, refusal);
        *known = status == NAULA_OK && !named;
    }
    return status;
}

naula_status cli_history_tip_file(cli_history *history, const char *url, const char *branch, int *known, uint8_t **bytes,
                                  size_t *length, naula_refusal *refusal) {
    fetched_home *home = NULL;
    char tip[65];
    *known = 0;
    *bytes = NULL;
    *length = 0;
    for (size_t index = 0; home == NULL && index < history->count; index++) {
        int serves = serves_as(&history->homes[index], url, DEPTH_FILES) && history->homes[index].status == NAULA_OK;
        home = serves ? &history->homes[index] : NULL;
    }
    if (home == NULL || home->index == NULL || !is_safe_branch(branch)) {
        return NAULA_OK;
    }
    naula_status status = branch_tip(history, home, branch, tip, refusal);
    if (status == NAULA_OK && tip[0] != '\0') {
        status = file_of_commit(history, home, tip, known, bytes, length, refusal);
    }
    return status;
}

naula_status cli_history_file_at(cli_history *history, const char *url, const char *commit, uint8_t **bytes,
                                 size_t *length, naula_refusal *refusal) {
    fetched_home *home = NULL;
    *bytes = NULL;
    *length = 0;
    naula_status status = fetch_holding(history, url, commit, DEPTH_FILES, &home, refusal);
    if (status == NAULA_OK) {
        status = ask_file(history, home, commit, "repo.json", bytes, length, refusal);
    }
    if (status == NAULA_OK && *bytes == NULL) {
        naula_refuse(refusal, "missing_file_or_ref", "commit repo.json", "%s holds no repo.json", commit);
        return NAULA_REFUSED;
    }
    return status;
}

naula_status cli_history_ahead(cli_history *history, const char *url, const char *from, const char *to,
                               int *holds_from, size_t *count, naula_refusal *refusal) {
    fetched_home *home = NULL;
    int exists = 0;
    *holds_from = 0;
    *count = 0;
    naula_status status = fetch_holding(history, url, to, DEPTH_COMMITS, &home, refusal);
    if (status == NAULA_OK) {
        status = has_commit(history, home, from, &exists, refusal);
    }
    if (status == NAULA_OK && exists) {
        status = naula_git_is_ancestor(scratch_of(history, home), from, to, holds_from, refusal);
    }
    return status == NAULA_OK && *holds_from ? count_range(history, home, from, to, count, refusal) : status;
}

naula_status cli_history_newest(cli_history *history, const char *url, char tip[65], naula_refusal *refusal) {
    fetched_home *home = NULL;
    tip[0] = '\0';
    naula_status status = fetch_home(history, url, DEPTH_COMMITS, &home, refusal);
    if (status == NAULA_OK) {
        status = branch_tip(history, home, "development", tip, refusal);
    }
    return status == NAULA_OK && tip[0] == '\0' ? cli_remote_tip(url, NULL, tip, refusal) : status;
}

static naula_status read_line(const char *output, char (**commits)[65], size_t *count) {
    size_t room = 1;
    for (const char *each = output; *each != '\0'; each++) {
        room += *each == '\n';
    }
    *commits = naula_memory_allocate(room * sizeof **commits);
    if (*commits == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (const char *line = output; *line != '\0' && *count < room; (*count)++) {
        size_t length = strcspn(line, "\r\n");
        snprintf((*commits)[*count], sizeof **commits, "%.*s", (int)(length < 64 ? length : 64), line);
        line += length + strspn(line + length, "\r\n");
    }
    return NAULA_OK;
}

/** @implNote A commit that does not hold `from` has no parent that does, so the ones to leave out are all at the end. */
static naula_status leave_out_commits_beside(const cli_history *history, const fetched_home *home, const char *from,
                                             char (*commits)[65], size_t *count, naula_refusal *refusal) {
    size_t holding = 0;
    size_t unknown = *count;
    while (holding < unknown) {
        size_t middle = holding + (unknown - holding) / 2;
        int holds = 0;
        naula_status status = naula_git_is_ancestor(scratch_of(history, home), from, commits[middle], &holds, refusal);
        if (status != NAULA_OK) {
            return status;
        }
        holding = holds ? middle + 1 : holding;
        unknown = holds ? unknown : middle;
    }
    *count = holding;
    return NAULA_OK;
}

naula_status cli_history_line(cli_history *history, const naula_place *place, const char *from, const char *to,
                              char (**commits)[65], size_t *count, naula_refusal *refusal) {
    *commits = NULL;
    *count = 0;
    if (!repo_file_is_commit(from) || !repo_file_is_commit(to)) {
        return refuse_missing(repo_file_is_commit(from) ? to : from, refusal);
    }
    fetched_home *home = NULL;
    char *revision = NULL;
    naula_status status = home_revision(history, place, to, DEPTH_FILES, &home, &revision, refusal);
    naula_memory_release(revision);
    if (status != NAULA_OK) {
        return status;
    }
    char *range = cli_format("%s..%s", from, to);
    if (range == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    const char *arguments[] = {"rev-list", "--first-parent", range, "--", NULL};
    naula_run_result result;
    status = succeed_in_scratch(history, home, arguments, &result, refusal);
    naula_memory_release(range);
    if (status == NAULA_OK) {
        status = read_line(result.output, commits, count);
        naula_run_result_release(&result);
    }
    if (status == NAULA_OK) {
        status = leave_out_commits_beside(history, home, from, *commits, count, refusal);
    }
    if (status != NAULA_OK) {
        naula_memory_release(*commits);
        *commits = NULL;
        *count = 0;
    }
    return status;
}

naula_status cli_history_open(const char *cache_directory, naula_providers *providers, cli_credentials *credentials,
                              cli_history **opened, naula_refusal *refusal) {
    cli_history *history = naula_memory_allocate(sizeof *history);
    if (history == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(history, 0, sizeof *history);
    history->providers = providers;
    history->credentials = credentials;
    history->time_limit = limit_from("NAULA_FETCH_TIME_LIMIT_MS", FETCH_TIME_LIMIT_MILLISECONDS);
    history->byte_limit = limit_from("NAULA_FETCH_BYTE_LIMIT", FETCH_BYTE_LIMIT);
    char *folder = cli_join(cache_directory, "history");
    history->folder = folder;
    for (int format = 0; format < 2 && folder != NULL; format++) {
        history->scratch[format] = cli_join(folder, scratch_names[format]);
    }
    naula_status status = folder == NULL || history->scratch[0] == NULL || history->scratch[1] == NULL
                              ? NAULA_OUT_OF_MEMORY
                              : cli_make_folders(folder, refusal);
    if (status != NAULA_OK) {
        cli_history_close(history);
        return status;
    }
    history->reader.size = sizeof history->reader;
    history->reader.context = history;
    history->reader.contains = history_contains;
    history->reader.commit = history_commit;
    history->reader.read_file = history_read_file;
    history->reader.root = history_root;
    *opened = history;
    return NAULA_OK;
}

void cli_history_stay_offline(cli_history *history) {
    history->is_offline = 1;
}

void cli_history_fetch_whole(cli_history *history) {
    history->is_whole = 1;
}

const naula_history *cli_history_reader(cli_history *history) {
    return &history->reader;
}

static void release_fetches(cli_history *history) {
    for (size_t index = 0; index < history->count; index++) {
        naula_memory_release(history->homes[index].url);
        naula_memory_release(history->homes[index].own);
        commit_index_release(history->homes[index].index);
    }
    history->count = 0;
}

void cli_history_forget_fetches(cli_history *history) {
    release_fetches(history);
    naula_providers_forget_passing(history->providers);
}

void cli_history_close(cli_history *history) {
    if (history == NULL) {
        return;
    }
    release_fetches(history);
    naula_memory_release(history->folder);
    naula_memory_release(history->scratch[0]);
    naula_memory_release(history->scratch[1]);
    naula_memory_release(history);
}
