#include <stdio.h>
#include <string.h>

#include "check_run.h"
#include "naula/git.h"
#include "naula/memory.h"

static const char *const UNREAD_FIX = "run the check again once the original's homes answer";
static const char *const FORK_FIX = "push the fork to a new place; a home of the original keeps the original's id";

#define NUMBER_CACHE_LIMIT 32

/** A provider answer for one account and name, so a long history asks each once. */
typedef struct known_number {
    char key[512];
    uint64_t number;
} known_number;

/** The versions of the original a stated id is judged against, and the numbers their homes answer. */
typedef struct original_versions {
    check_run *run;
    cli_context *context;
    const char *stated;
    int home_was_listed;
    naula_repo_file newest;
    int has_newest;
    known_number numbers[NUMBER_CACHE_LIMIT];
    size_t number_count;
} original_versions;

/** Condition 1 of spec 5.2: the stated id is a commit on HEAD's first-parent line that is not the root. */
static int stated_id_is_on_the_line(check_run *run) {
    naula_id id;
    memset(&id, 0, sizeof id);
    id.size = sizeof id;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = naula_git_repository_id(run->repository, "HEAD", run->file.id, &id, &refusal);
    if (status != NAULA_OK) {
        check_add_refusal(&run->findings, status, &refusal);
        return 0;
    }
    naula_id_release(&id);
    return 1;
}

static uint64_t number_of(original_versions *versions, const naula_home *home, const char *name) {
    char key[512];
    snprintf(key, sizeof key, "%s %s %s %s", home->provider, home->host == NULL ? "" : home->host, home->account,
             name == NULL ? "" : name);
    for (size_t index = 0; index < versions->number_count; index++) {
        if (strcmp(versions->numbers[index].key, key) == 0) {
            return versions->numbers[index].number;
        }
    }
    uint64_t number = check_find_number(versions->context, home, name);
    if (versions->number_count < NUMBER_CACHE_LIMIT) {
        known_number *known = &versions->numbers[versions->number_count++];
        snprintf(known->key, sizeof known->key, "%s", key);
        known->number = number;
    }
    return number;
}

static int is_home_number(const check_run *run, const naula_home *home, uint64_t number) {
    return number != 0 && number == run->home.number && strcmp(home->provider, run->home.provider) == 0 &&
           ((home->host == NULL && run->home.host == NULL) ||
            (home->host != NULL && run->home.host != NULL && strcmp(home->host, run->home.host) == 0));
}

/** A version of the original states no id, or another id than the one the change states. */
static int is_original_version(const original_versions *versions, const naula_repo_file *file) {
    return file->id == NULL || strcmp(file->id, versions->stated) != 0;
}

/**
 * Condition 3 of spec 5.2, read from the history the change carries: a version of the original that lists a home
 * whose number is the pushed place's makes that place a home of the original. The newest such version is kept for
 * condition 2.
 */
static int weigh_version(void *context, const char *commit) {
    original_versions *versions = context;
    naula_repo_file file;
    if (!check_git_file_at(versions->run->repository, commit, &file)) {
        return 1;
    }
    int keep = 0;
    if (is_original_version(versions, &file)) {
        for (size_t index = 0; index < file.home_count && !versions->home_was_listed; index++) {
            const naula_home *home = &file.homes[index];
            versions->home_was_listed = home->kind == NAULA_HOME_PROVIDER &&
                                        is_home_number(versions->run, home, number_of(versions, home, file.name));
        }
        keep = !versions->has_newest;
    }
    if (keep) {
        versions->newest = file;
        versions->has_newest = 1;
    } else {
        naula_repo_file_release(&file);
    }
    return !versions->home_was_listed;
}

static void read_original_versions(original_versions *versions, const char *tip) {
    char *commits = check_git_versions(versions->run->repository, tip, 1);
    check_each_commit(commits, weigh_version, versions);
    naula_memory_release(commits);
}

static void fork_unverifiable(check_run *run, const char *why) {
    check_add(&run->findings, CHECK_WARNING, "fork-unverifiable", UNREAD_FIX,
              "whether the original holds the stated id %s could not be judged: %s", run->file.id, why);
}

/**
 * The places of the original's newest version's homes, the pushed place left out, into `places`; `unread` counts
 * the listed homes whose number could not be read.
 */
static size_t original_places(original_versions *versions, naula_place *places, size_t capacity, size_t *unread) {
    size_t count = 0;
    const naula_repo_file *newest = &versions->newest;
    for (size_t index = 0; index < newest->home_count && count < capacity; index++) {
        const naula_home *home = &newest->homes[index];
        if (home->kind != NAULA_HOME_PROVIDER) {
            continue;
        }
        uint64_t number = number_of(versions, home, newest->name);
        *unread += number == 0;
        if (number != 0 && !is_home_number(versions->run, home, number)) {
            memset(&places[count], 0, sizeof places[count]);
            places[count].size = sizeof places[count];
            places[count].kind = NAULA_HOME_PROVIDER;
            places[count].provider = home->provider;
            places[count].host = home->host;
            places[count].number = number;
            count++;
        }
    }
    return count;
}

/** Whether a home of `resolution` other than the pushed place holds `commit` at the true tip; -1 for no answer. */
static int original_holds(check_run *run, cli_context *context, const naula_resolution *resolution,
                          const char *commit) {
    const naula_history *reader = cli_history_reader(context->history);
    for (size_t index = 0; index < resolution->home_count; index++) {
        if (resolution->homes[index].number == run->home.number || !cli_serves_true_tip(resolution, index)) {
            continue;
        }
        int contained = 0;
        naula_refusal asked = cli_fresh_refusal();
        naula_status status =
            reader->contains(reader->context, &resolution->homes[index], resolution->true_tip, commit, &contained, &asked);
        if (status == NAULA_REFUSED && strcmp(asked.code, "missing_commit_or_ref") == 0) {
            contained = 0;
        } else if (status != NAULA_OK) {
            fork_unverifiable(run, asked.detail);
            return -1;
        }
        if (contained) {
            return 1;
        }
    }
    return 0;
}

/**
 * Condition 2 of spec 5.2: the homes the original's newest version lists, other than the pushed place, are asked
 * whether the original holds the stated commit. Where no such home is listed nothing can say (`fork-unwitnessed`),
 * the single-home residual spec 12.3 states.
 */
static void judge_against_the_original(original_versions *versions) {
    check_run *run = versions->run;
    naula_place places[16];
    size_t unread = 0;
    size_t count = versions->has_newest ? original_places(versions, places, 16, &unread) : 0;
    if (count == 0 && unread > 0) {
        fork_unverifiable(run, "the number of a home the original lists could not be read");
        return;
    }
    if (count == 0) {
        check_add(&run->findings, CHECK_NOTE, "fork-unwitnessed", NULL,
                  "no home of the original but the place the change was pushed to is listed, so whether the original "
                  "holds the stated id %s is not judged",
                  run->file.id);
        return;
    }
    const char *original_id = versions->newest.id != NULL ? versions->newest.id : run->root_id;
    naula_reference reference = {sizeof reference, (char *)original_id, NULL, places, count};
    naula_resolution resolution;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = cli_resolve(versions->context, &reference, &resolution, &refusal);
    check_out_of_memory(&run->findings, status);
    if (status != NAULA_OK) {
        if (status != NAULA_OUT_OF_MEMORY) {
            fork_unverifiable(run, refusal.detail);
        }
        return;
    }
    int held = original_holds(run, versions->context, &resolution, run->file.id + 4);
    if (held == 0 && unread > 0) {
        fork_unverifiable(run, "the number of a home the original lists could not be read");
    }
    if (held == 1) {
        check_add(&run->findings, CHECK_ERROR, "fork-id-in-original",
                  "state the fork's own first commit on its first-parent line, one the original does not hold",
                  "the stated id %s is a commit the original holds at its true tip", run->file.id);
    }
    naula_resolution_release(&resolution);
}

/** Conditions 2 and 3 of spec 5.2 for an id the change states first; condition 1 is already read. */
static void judge_new_stated_id(check_run *run, cli_context *context) {
    original_versions *versions = naula_memory_allocate(sizeof *versions);
    if (versions == NULL) {
        run->findings.out_of_memory = 1;
        return;
    }
    memset(versions, 0, sizeof *versions);
    versions->run = run;
    versions->context = context;
    versions->stated = run->file.id;
    read_original_versions(versions, "HEAD");
    if (!versions->home_was_listed && run->replaced[0] != '\0') {
        read_original_versions(versions, run->replaced);
    }
    if (versions->home_was_listed) {
        check_add(&run->findings, CHECK_ERROR, "id-changed", FORK_FIX,
                  "a version of the original lists the place the change was pushed to as a home, so it may not state "
                  "an id");
    } else {
        judge_against_the_original(versions);
    }
    if (versions->has_newest) {
        naula_repo_file_release(&versions->newest);
    }
    naula_memory_release(versions);
}

/** A first-parent root of `commit` other than the change's makes the change another repository. */
static void keeps_the_root_of(check_run *run, const char *commit, const char *what) {
    char root[65];
    naula_refusal refusal = cli_fresh_refusal();
    if (commit[0] == '\0' || naula_git_first_parent_root(run->repository, commit, root, &refusal) != NAULA_OK ||
        strcmp(root, run->root) == 0) {
        return;
    }
    check_add(&run->findings, CHECK_ERROR, "id-changed", "keep the history the repo's id is the root of",
              "the change's first-parent root is %s and %s's is %s, so it is another repository", run->root, what,
              root);
}

/** Whether `file`, carried by `what`, states the id the change states; an id it states and the change drops is refused. */
static int keeps_the_id_of(check_run *run, const naula_repo_file *file, int has_file, const char *what) {
    if (!has_file || file->id == NULL) {
        return 0;
    }
    const char *stated = run->file.id;
    if (stated != NULL && strcmp(stated, file->id) == 0) {
        return 1;
    }
    check_add(&run->findings, CHECK_ERROR, "id-changed", "keep the id the repo states",
              "%s states the id %s, and the change states %s", what, file->id, stated == NULL ? "none" : stated);
    return 0;
}

/**
 * Spec 12.3 step 5 against the base and any replaced tip: their root is the change's, an id they state is kept, and
 * an id neither states is judged as new. An id the base already states was judged when it was first stated, so only
 * condition 1 is read again.
 */
void check_identity(check_run *run, cli_context *context) {
    keeps_the_root_of(run, run->base, "the base");
    keeps_the_root_of(run, run->replaced, "the previous tip");
    int kept = keeps_the_id_of(run, &run->base_file, run->has_base_file, "the base");
    kept = keeps_the_id_of(run, &run->replaced_file, run->has_replaced_file, "the previous tip") || kept;
    if (run->file.id == NULL || !stated_id_is_on_the_line(run) || kept || context == NULL || !run->home_known) {
        return;
    }
    judge_new_stated_id(run, context);
}
