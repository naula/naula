#include <stdio.h>
#include <string.h>

#include "chain.h"
#include "chain_probe.h"
#include "layout_apply_internal.h"
#include "naula/git.h"
#include "naula/memory.h"
#include "status_git.h"
#include "status_internal.h"

/**
 * What a host says of one place: `id` of the repo there, or `has_no_file`, where its development branch holds no repo.json
 * for certain, or `is_archived`, where the host takes no commit that could mend a file naula cannot read, or `why` none of
 * these is known. `is_gone` says no repo is there any more.
 */
typedef struct place_answer {
    char *place;
    char *name;
    char *id;
    char *why;
    int has_no_file;
    int is_archived;
    int is_gone;
} place_answer;

/** One reading of the root; each place is asked once, since many worktrees are from one repo. */
typedef struct chain_reading {
    chain *chain;
    place_answer **answers;
    size_t count;
} chain_reading;

/** The entry for `id`, a new one for an id not seen yet. */
static naula_status find_or_add(chain *chain, const char *id, size_t *repo) {
    *repo = chain_find(chain, id);
    if (*repo < chain->repo_count) {
        return NAULA_OK;
    }
    chain_repo *grown = chain_grow(chain->repos, chain->repo_count, sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    chain->repos = grown;
    grown[*repo].id = naula_memory_duplicate_text(id);
    grown[*repo].resolution.size = sizeof grown[*repo].resolution;
    if (grown[*repo].id == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    chain->repo_count++;
    return NAULA_OK;
}

static naula_status add_folder(const chain *chain, chain_repo *repo, const char *path) {
    const char *below = apply_below(chain->root, path);
    const char *folder = below == NULL ? "." : below;
    for (size_t index = 0; index < repo->folder_count; index++) {
        if (strcmp(repo->folders[index], folder) == 0) {
            return NAULA_OK;
        }
    }
    return chain_add_text(&repo->folders, &repo->folder_count, folder);
}

/** The entry of the checkout at `path` under `id`, or under its path where its id cannot be told. */
static naula_status add_checkout(chain *chain, const char *id, const char *path, size_t *repo) {
    naula_status status = find_or_add(chain, id == NULL ? path : id, repo);
    return status == NAULA_OK ? add_folder(chain, &chain->repos[*repo], path) : status;
}

static naula_status say(char **slot, const char *text) {
    if (*slot == NULL) {
        *slot = naula_memory_duplicate_text(text);
    }
    return *slot == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static int is_shallow(const char *path) {
    const char *arguments[] = {"rev-parse", "--is-shallow-repository", NULL};
    naula_run_result result;
    naula_refusal ignored = cli_fresh_refusal();
    if (cli_git(path, arguments, &result, &ignored) != NAULA_OK) {
        return 1;
    }
    int is_cut = strncmp(result.output, "true", 4) == 0;
    naula_run_result_release(&result);
    return is_cut;
}

/** The id the repo.json at `tip` of the checkout states, NULL for none naula reads; `*id` is released by the caller. */
static naula_status read_stated_id(const char *path, const char *tip, char **id) {
    char *object = cli_format("%s:repo.json", tip);
    const char *arguments[] = {"cat-file", "blob", object, NULL};
    naula_run_result result;
    char *reason = NULL;
    *id = NULL;
    if (object == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = status_git(path, arguments, &result, &reason);
    naula_memory_release(object);
    if (status != NAULA_OK || reason != NULL) {
        naula_memory_release(reason);
        return status;
    }
    naula_repo_file file;
    naula_refusal ignored = cli_fresh_refusal();
    memset(&file, 0, sizeof file);
    file.size = sizeof file;
    int states = naula_repo_file_parse_past((const uint8_t *)result.output, result.output_length, &file, &ignored) == NAULA_OK &&
                 file.id != NULL;
    *id = states ? naula_memory_duplicate_text(file.id) : NULL;
    naula_repo_file_release(&file);
    naula_run_result_release(&result);
    return states && *id == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/**
 * The id of the repo the remote leads to as its last fetch tells it, for one no home answers for; NULL where it cannot be
 * told. `HEAD` is asked last, and only where `is_sole` says that the checkout has no other remote it may be from.
 *
 * @implNote Never read from the branch checked out while a fetched one is there: that may be a history of its own.
 */
static naula_status read_fetched_id(const char *path, const char *remote, int is_sole, char **id) {
    static const char *const branches[] = {"development", "HEAD", "main", "master"};
    const size_t count = sizeof branches / sizeof branches[0];
    naula_status status = NAULA_OK;
    *id = NULL;
    if (is_shallow(path)) {
        return NAULA_OK;
    }
    for (size_t index = 0; status == NAULA_OK && *id == NULL && index < count + (is_sole ? 1 : 0); index++) {
        char *tip = index == count ? cli_format("HEAD") : cli_format("refs/remotes/%s/%s", remote, branches[index]);
        char root[65];
        naula_refusal ignored = cli_fresh_refusal();
        status = tip == NULL ? NAULA_OUT_OF_MEMORY : naula_git_first_parent_root(path, tip, root, &ignored);
        if (status == NAULA_OK) {
            status = read_stated_id(path, tip, id);
        } else if (status != NAULA_OUT_OF_MEMORY) {
            naula_memory_release(tip);
            status = NAULA_OK;
            continue;
        }
        if (status == NAULA_OK && *id == NULL) {
            *id = cli_format("git:%s", root);
            status = *id == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
        }
        naula_memory_release(tip);
    }
    return status;
}

/**
 * Whether any commit fetched from `remote`, or for NULL any the checkout holds, touched a repo.json, on whatever branch; so
 * too where git cannot say.
 */
static naula_status ever_held_a_file(const char *path, const char *remote, int *held) {
    char *branches = remote == NULL ? cli_format("--all") : cli_format("--remotes=%s", remote);
    const char *arguments[] = {"rev-list", "--max-count=1", branches, "--", "repo.json", NULL};
    naula_run_result result;
    char *reason = NULL;
    *held = 1;
    if (branches == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = status_git(path, arguments, &result, &reason);
    naula_memory_release(branches);
    if (status == NAULA_OK && reason == NULL) {
        *held = result.output_length > 0;
        naula_run_result_release(&result);
    }
    naula_memory_release(reason);
    return status;
}

/** Whether one of the branches custody reads holds a repo.json, as the host says without its history being fetched. */
static naula_status ask_for_file(cli_context *context, const naula_place *place, const char *default_branch, int *has,
                                 naula_refusal *refusal) {
    const char *const branches[] = {"development", default_branch};
    *has = 0;
    for (size_t index = 0; !*has && index < 2 && branches[index] != NULL; index++) {
        uint8_t *bytes = NULL;
        size_t length = 0;
        *refusal = cli_fresh_refusal();
        naula_status status = cli_read_home_file(context, place, branches[index], &bytes, &length, refusal);
        naula_memory_release(bytes);
        if (status != NAULA_OK && status != NAULA_NOT_FOUND) {
            return status;
        }
        *has = status == NAULA_OK;
    }
    return NAULA_OK;
}

static naula_status fill_answer(cli_context *context, const naula_place *place, place_answer *answer) {
    naula_repository repository;
    naula_refusal refusal = cli_fresh_refusal();
    int has_file = 0;
    int takes_nothing = 0;
    naula_status status = cli_history_lookup(context->history, place, &repository, &refusal);
    answer->is_gone = status == NAULA_NOT_FOUND;
    if (status == NAULA_OK) {
        answer->name = cli_format("%s/%s", repository.account, repository.name);
        takes_nothing = repository.archived;
        status = answer->name == NULL ? NAULA_OUT_OF_MEMORY
                                      : ask_for_file(context, place, repository.default_branch, &has_file, &refusal);
        naula_repository_release(&repository);
    }
    if (status == NAULA_OK && !has_file) {
        answer->has_no_file = 1;
        return NAULA_OK;
    }
    if (status == NAULA_OK) {
        status = cli_derive_id(context, place, &answer->id, &refusal);
    }
    if (status == NAULA_OK || status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    answer->is_archived = takes_nothing && strncmp(refusal.code, "repo-file", 9) == 0;
    answer->why = cli_format("%s: %s: %s", answer->place, refusal.code, refusal.detail);
    return answer->why == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status ask_place(chain_reading *reading, const naula_place *place, const place_answer **answer) {
    char *text = naula_place_text(place);
    for (size_t index = 0; text != NULL && index < reading->count; index++) {
        if (strcmp(reading->answers[index]->place, text) == 0) {
            naula_memory_release(text);
            *answer = reading->answers[index];
            return NAULA_OK;
        }
    }
    place_answer **grown = text == NULL ? NULL : chain_grow(reading->answers, reading->count, sizeof *grown);
    reading->answers = grown == NULL ? reading->answers : grown;
    place_answer *added = grown == NULL ? NULL : naula_memory_allocate(sizeof *added);
    if (added == NULL) {
        naula_memory_release(text);
        return NAULA_OUT_OF_MEMORY;
    }
    memset(added, 0, sizeof *added);
    added->place = text;
    grown[reading->count++] = added;
    *answer = added;
    return fill_answer(reading->chain->context, place, added);
}

static void release_answers(chain_reading *reading) {
    for (size_t index = 0; index < reading->count; index++) {
        naula_memory_release(reading->answers[index]->place);
        naula_memory_release(reading->answers[index]->name);
        naula_memory_release(reading->answers[index]->id);
        naula_memory_release(reading->answers[index]->why);
        naula_memory_release(reading->answers[index]);
    }
    naula_memory_release(reading->answers);
}

/** Takes `places` over as one origin more, unless one the repo has holds them all. */
static naula_status add_origin(chain_repo *repo, checkout_places *places) {
    int is_known = places->count == 0 && places->unheard_name == NULL;
    for (size_t index = 0; !is_known && index < repo->origin_count; index++) {
        size_t held = 0;
        while (held < places->count && checkout_places_hold(&repo->origins[index], &places->items[held])) {
            held++;
        }
        is_known = places->unheard_name == NULL && held == places->count;
    }
    checkout_places *grown = is_known ? NULL : chain_grow(repo->origins, repo->origin_count, sizeof *grown);
    if (grown == NULL) {
        checkout_places_release(places);
        return is_known ? NAULA_OK : NAULA_OUT_OF_MEMORY;
    }
    repo->origins = grown;
    grown[repo->origin_count++] = *places;
    memset(places, 0, sizeof *places);
    return NAULA_OK;
}

static naula_status add_single_origin(chain_repo *repo, const naula_place *place, uint64_t number) {
    checkout_places one = {0};
    naula_status status = checkout_places_add(&one, place->provider, place->host, number);
    return status == NAULA_OK ? add_origin(repo, &one) : status;
}

/** What is asked of a checkout: `is_found` where a remote led to something to say, `is_unsure` where one led nowhere. */
typedef struct checkout_tally {
    size_t remote_count;
    int is_found;
    int is_unsure;
} checkout_tally;

/**
 * Adds a checkout nothing sure can be said of, under the id its last fetch from `remote` gives it, and else under its path.
 * Its places are kept, as what depends on the repo may name those alone. They are taken over.
 */
static naula_status add_unread(chain *chain, const char *path, const checkout_tally *tally, checkout_remote *remote,
                               const char *name, const char *why) {
    char *id = NULL;
    size_t repo = 0;
    naula_status status =
        remote == NULL ? NAULA_OK : read_fetched_id(path, remote->name, tally->remote_count == 1, &id);
    if (status == NAULA_OK) {
        status = add_checkout(chain, id, path, &repo);
    }
    if (status == NAULA_OK) {
        status = say(&chain->repos[repo].unread, why);
    }
    if (status == NAULA_OK && name != NULL) {
        status = say(&chain->repos[repo].name, name);
    }
    if (status == NAULA_OK && remote != NULL) {
        status = add_origin(&chain->repos[repo], &remote->places);
    }
    naula_memory_release(id);
    return status;
}

/** The host did not say which repo the remote leads to, so it is known by its account and name alone. */
static naula_status add_unheard(chain *chain, const char *path, const checkout_tally *tally, checkout_remote *remote) {
    char *why = naula_memory_duplicate_text(remote->places.unheard);
    char *name = cli_format("%s/%s", remote->places.unheard_home.account, remote->places.unheard_name);
    naula_status status =
        why == NULL || name == NULL ? NAULA_OUT_OF_MEMORY : add_unread(chain, path, tally, remote, name, why);
    naula_memory_release(why);
    naula_memory_release(name);
    return status;
}

/** Counts an archived repo, once however often it is checked out. */
static naula_status pass_over(chain *chain, const char *name) {
    for (size_t index = 0; index < chain->archived_count; index++) {
        if (strcmp(chain->archived[index], name) == 0) {
            return NAULA_OK;
        }
    }
    return chain_add_text(&chain->archived, &chain->archived_count, name);
}

/** The answer of the remote's places: the first that is sure, but `silent` where one that is not may know better. */
static naula_status ask_remote(chain_reading *reading, const checkout_places *places, const place_answer **sure,
                               const place_answer **silent) {
    naula_status status = NAULA_OK;
    *sure = NULL;
    *silent = NULL;
    for (size_t index = 0; status == NAULA_OK && (*sure == NULL || (*sure)->id == NULL) && index < places->count; index++) {
        const place_answer *answer = NULL;
        status = ask_place(reading, &places->items[index], &answer);
        if (status == NAULA_OK && (answer->id != NULL || ((answer->has_no_file || answer->is_archived) && *sure == NULL))) {
            *sure = answer;
        } else if (status == NAULA_OK && *silent == NULL && answer->why != NULL && !answer->is_gone &&
                   !answer->is_archived) {
            *silent = answer;
        }
    }
    return status;
}

static const char *const LEADS_NOWHERE = "no host naula can ask holds a repo its naula-at or its remotes name";

/** Keeps the repo of a remote that leads nowhere naula knows, as by an alias of the ssh configuration, if it had a file. */
static naula_status keep_unplaced(chain *chain, const char *path, checkout_tally *tally, checkout_remote *remote) {
    int held = 0;
    naula_status status = ever_held_a_file(path, remote->name, &held);
    if (status != NAULA_OK || !held) {
        tally->is_unsure = 1;
        return status;
    }
    tally->is_found = 1;
    return add_unread(chain, path, tally, remote, NULL, LEADS_NOWHERE);
}

/** Adds the repo the remote leads to, if it is one of these. */
static naula_status follow_remote(chain_reading *reading, const char *path, checkout_tally *tally,
                                  checkout_remote *remote) {
    chain *chain = reading->chain;
    const place_answer *sure = NULL;
    const place_answer *silent = NULL;
    size_t repo = 0;
    if (remote->places.unheard != NULL) {
        tally->is_found = 1;
        return add_unheard(chain, path, tally, remote);
    }
    naula_status status = ask_remote(reading, &remote->places, &sure, &silent);
    if (status != NAULA_OK) {
        return status;
    }
    if (sure != NULL && sure->id != NULL) {
        tally->is_found = 1;
        status = add_checkout(chain, sure->id, path, &repo);
        return status == NAULA_OK ? add_origin(&chain->repos[repo], &remote->places) : status;
    }
    if (silent != NULL) {
        tally->is_found = 1;
        return add_unread(chain, path, tally, remote, silent->name, silent->why);
    }
    if (sure != NULL && sure->is_archived) {
        tally->is_found = 1;
        return pass_over(chain, sure->name);
    }
    return sure == NULL && !remote->is_local ? keep_unplaced(chain, path, tally, remote) : NAULA_OK;
}

/**
 * Asks every remote of the checkout, since it is each repo that one of them serves. One that leads to none of these is
 * passed over, but for a remote that leads nowhere naula knows while the checkout holds or held a repo.json.
 */
static naula_status read_checkout(chain_reading *reading, const char *path, naula_refusal *refusal) {
    checkout_remote *remotes = NULL;
    checkout_tally tally = {0, 0, 0};
    int held = 0;
    naula_status status =
        checkout_remotes_read(reading->chain->context, path, &remotes, &tally.remote_count, refusal);
    for (size_t index = 0; status == NAULA_OK && index < tally.remote_count; index++) {
        status = follow_remote(reading, path, &tally, &remotes[index]);
    }
    if (status == NAULA_OK && !tally.is_found && tally.is_unsure) {
        status = ever_held_a_file(path, NULL, &held);
    }
    if (status == NAULA_OK && held) {
        status = add_unread(reading->chain, path, &tally, tally.remote_count == 1 ? &remotes[0] : NULL, NULL,
                            LEADS_NOWHERE);
    }
    checkout_remotes_release(remotes, tally.remote_count);
    return status;
}

/**
 * Says in `*reason` why git itself cannot read the `.git` at `path`, NULL where it can or where git did not get to say.
 *
 * @implNote The second question goes on to the folders above, so any answer to it shows that git ran.
 */
static naula_status find_broken(const char *path, char **reason) {
    const char *arguments[] = {"rev-parse", "--git-dir", NULL};
    naula_run_result result;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = status_git(path, arguments, &result, reason);
    if (status != NAULA_OK) {
        return status;
    }
    if (*reason == NULL) {
        naula_run_result_release(&result);
        return NAULA_OK;
    }
    status = cli_git(path, arguments, &result, &refusal);
    if (status == NAULA_OK) {
        naula_run_result_release(&result);
    } else if (strcmp(refusal.code, "git-failed") != 0) {
        naula_memory_release(*reason);
        *reason = NULL;
    }
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

static naula_status warn_of(chain *chain, const char *path, const char *reason) {
    const char *below = apply_below(chain->root, path);
    char *words = cli_format("%s: git cannot read it: %s", below == NULL ? path : below, reason);
    naula_status status =
        words == NULL ? NAULA_OUT_OF_MEMORY : chain_add_text(&chain->unreadable, &chain->unreadable_count, words);
    naula_memory_release(words);
    return status;
}

/** Reads the checkout at `path`, whatever is checked out in it. */
static naula_status look_at(chain_reading *reading, const char *path) {
    naula_refusal refusal = cli_fresh_refusal();
    char *broken = NULL;
    naula_status status = find_broken(path, &broken);
    if (status == NAULA_OK && broken != NULL) {
        status = warn_of(reading->chain, path, broken);
        naula_memory_release(broken);
        return status;
    }
    if (status == NAULA_OK) {
        status = read_checkout(reading, path, &refusal);
    }
    return status == NAULA_OK || status == NAULA_OUT_OF_MEMORY
               ? status
               : add_unread(reading->chain, path, NULL, NULL, NULL, refusal.detail);
}

static int compare_paths(const void *left, const void *right) {
    return strcmp(((const chain_probe *)left)->path, ((const chain_probe *)right)->path);
}

/** Probes the checkouts of `found` that stand for themselves; the caller releases `*probes`, one for each item found. */
static naula_status probe_found(const status_found_list *found, chain_probe **probes) {
    size_t count = 0;
    *probes = naula_memory_allocate((found->count + 1) * sizeof **probes);
    if (*probes == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(*probes, 0, (found->count + 1) * sizeof **probes);
    for (size_t index = 0; index < found->count; index++) {
        if (found->items[index].fold == STATUS_NOT_FOLDED && found->items[index].unreadable == NULL) {
            (*probes)[count++].path = found->items[index].path;
        }
    }
    naula_status status = chain_sort(*probes, count, sizeof **probes, compare_paths);
    return status == NAULA_OK ? chain_probe_all(*probes, count) : status;
}

static naula_status find_repos(chain_reading *reading, int is_watched, naula_refusal *refusal) {
    const char *root = reading->chain->root;
    status_found_list found;
    chain_probe *probes = NULL;
    naula_status status = status_find(root, root, &found, refusal);
    if (status == NAULA_OK) {
        status = probe_found(&found, &probes);
    }
    for (size_t index = 0; status == NAULA_OK && index < found.count; index++) {
        const status_found *item = &found.items[index];
        if (item->fold == STATUS_NOT_FOLDED && item->unreadable != NULL) {
            status = add_unread(reading->chain, item->path, NULL, NULL, NULL, item->unreadable);
        }
    }
    for (const chain_probe *each = probes; status == NAULA_OK && each->path != NULL; each++) {
        if (is_watched && !each->is_without_file) {
            cli_print_plain_format(stderr, "look at %s", each->path);
            fputc('\n', stderr);
        }
        status = each->is_without_file ? NAULA_OK : look_at(reading, each->path);
    }
    naula_memory_release(probes);
    status_found_release(&found);
    return status;
}

static naula_status name_by_host(chain_repo *repo) {
    const naula_repository *serving = cli_serving_repository(&repo->resolution);
    naula_memory_release(repo->name);
    repo->name = cli_format("%s/%s", serving->account, serving->name);
    repo->home = naula_place_text(&repo->resolution.homes[cli_serving_home(&repo->resolution)]);
    return repo->name == NULL || repo->home == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/** Whether custody says for good that a place is no home of the repo, which speaks against no other place. */
static int is_no_home(naula_status status, const naula_refusal *refusal) {
    return status == NAULA_NOT_FOUND || strcmp(refusal->code, "copy-of") == 0 ||
           strcmp(refusal->code, "not-in-history") == 0;
}

static int share_a_home(const naula_resolution *left, const naula_resolution *right) {
    naula_reference homes = {sizeof homes, NULL, NULL, left->homes, left->home_count};
    for (size_t index = 0; index < right->home_count; index++) {
        if (cli_reference_names(&homes, &right->homes[index])) {
            return 1;
        }
    }
    return 0;
}

/** Why the repo cannot be taken for one: checkouts of its id lead to two repos that know nothing of each other. */
static char *say_contested(const naula_resolution *left, const naula_resolution *right) {
    const naula_repository *one = cli_serving_repository(left);
    const naula_repository *other = cli_serving_repository(right);
    return cli_format("id-contested: %s/%s and %s/%s both hold its id and neither names the other as a home", one->account,
                      one->name, other->account, other->name);
}

/** Adds what a fork among the origin's places was forked from, which is where the repo is when only the fork is here. */
static naula_status add_parents(chain *chain, chain_repo *repo, size_t origin) {
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < repo->origins[origin].count; index++) {
        naula_repository repository;
        naula_refusal ignored = cli_fresh_refusal();
        naula_place place = repo->origins[origin].items[index];
        status = cli_history_lookup(chain->context->history, &place, &repository, &ignored);
        if (status == NAULA_OK) {
            status = add_single_origin(repo, &place, repository.fork_parent);
            naula_repository_release(&repository);
        } else if (status != NAULA_OUT_OF_MEMORY) {
            status = NAULA_OK;
        }
    }
    return status;
}

/** Why a resolution cannot be relied on though custody answered, or NULL: no newest commit, or a home that may know one. */
static naula_status doubt_resolution(const naula_resolution *found, char **doubt) {
    *doubt = NULL;
    if (found->state != NAULA_CURRENT || cli_serving_repository(found) == NULL) {
        *doubt = cli_format("no home serving its true tip answered");
        return *doubt == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    return chain_unheard_home(found, doubt);
}

/** Resolves the repo from one origin more; `*reason` is why nothing can be said of it, `*no_home` why that one is none. */
static naula_status try_origin(chain *chain, chain_repo *repo, size_t origin, char **reason, char **no_home) {
    naula_refusal refusal = cli_fresh_refusal();
    naula_reference reference = {sizeof reference, repo->id, NULL, repo->origins[origin].items,
                                 repo->origins[origin].count};
    naula_resolution found;
    naula_status status = cli_resolve(chain->context, &reference, &found, &refusal);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    char *words = NULL;
    int is_none = status != NAULA_OK && is_no_home(status, &refusal);
    if (status != NAULA_OK) {
        words = chain_reason(chain->context, repo->id, &refusal);
        status = words == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    } else {
        status = doubt_resolution(&found, &words);
        if (status == NAULA_OK && words == NULL && repo->resolution.home_count == 0) {
            repo->resolution = found;
            return NAULA_OK;
        }
        if (status == NAULA_OK && words == NULL && !share_a_home(&repo->resolution, &found)) {
            words = say_contested(&repo->resolution, &found);
            status = words == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
        }
    }
    naula_resolution_release(&found);
    if (words != NULL) {
        char **said = is_none ? no_home : reason;
        naula_memory_release(*said);
        *said = words;
    }
    return status == NAULA_OK && is_none ? add_parents(chain, repo, origin) : status;
}

/** Tells a true tip without a repo.json, which is an answer, from one whose file naula cannot read, which is none. */
static naula_status weigh_missing_file(chain *chain, chain_repo *repo, int *has_no_file) {
    const naula_history *history = cli_history_reader(chain->context->history);
    const naula_place *home = &repo->resolution.homes[cli_serving_home(&repo->resolution)];
    naula_refusal refusal = cli_fresh_refusal();
    naula_repo_file file;
    uint8_t *bytes = NULL;
    size_t length = 0;
    memset(&file, 0, sizeof file);
    file.size = sizeof file;
    naula_status status =
        history->read_file(history->context, home, repo->resolution.true_tip, "repo.json", &bytes, &length, &refusal);
    *has_no_file = status == NAULA_REFUSED && strcmp(refusal.code, "missing_file_or_ref") == 0;
    if (status == NAULA_OK) {
        status = naula_repo_file_parse(bytes, length, &file, &refusal);
        naula_repo_file_release(&file);
    }
    naula_memory_release(bytes);
    if (*has_no_file || status == NAULA_OUT_OF_MEMORY) {
        return *has_no_file ? NAULA_OK : status;
    }
    repo->unread = status == NAULA_OK ? cli_format("its repo.json states another id than its history has")
                                      : cli_format("%s: %s", refusal.code, refusal.detail);
    return repo->unread == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/** Whether every home that serves the true tip is archived, so that no commit can follow it and no update land. */
static int takes_no_commit(const naula_resolution *resolution) {
    int is_served = 0;
    for (size_t index = 0; index < resolution->home_count; index++) {
        if (resolution->repositories[index].clone_url == NULL || !cli_serves_true_tip(resolution, index)) {
            continue;
        }
        if (!resolution->repositories[index].archived) {
            return 0;
        }
        is_served = 1;
    }
    return is_served;
}

/**
 * Resolves the repo from each origin apart.
 *
 * @implNote Custody takes every place of one `at` for a home where no version of the file states any, so a fork named
 * beside the original would be admitted with it. Asked alone, a fork is refused as the copy it is.
 */
static naula_status resolve(chain *chain, chain_repo *repo, int *is_dropped) {
    char *no_home = NULL;
    naula_status status = NAULA_OK;
    *is_dropped = 0;
    for (size_t each = 0; status == NAULA_OK && repo->unread == NULL && each < repo->origin_count; each++) {
        status = try_origin(chain, repo, each, &repo->unread, &no_home);
    }
    if (status == NAULA_OK && repo->unread == NULL && repo->resolution.home_count == 0) {
        status = say(&repo->unread, no_home == NULL ? "no home of it answered" : no_home);
    }
    naula_memory_release(no_home);
    if (status == NAULA_OK && repo->resolution.home_count > 0) {
        status = name_by_host(repo);
    }
    if (status != NAULA_OK || repo->unread != NULL) {
        return status;
    }
    if (repo->resolution.file.name == NULL) {
        status = weigh_missing_file(chain, repo, is_dropped);
    }
    if (status == NAULA_OK && !*is_dropped && takes_no_commit(&repo->resolution)) {
        *is_dropped = 1;
        status = pass_over(chain, repo->name);
    }
    return status;
}

static int compare_repos(const void *left, const void *right) {
    const chain_repo *one = left;
    const chain_repo *other = right;
    int order = strcmp(one->name, other->name);
    return order != 0 ? order : strcmp(one->id, other->id);
}

/** Sorts the repos and leaves out, for what is not known of them, those that could not be read. */
static naula_status settle_repos(chain *chain) {
    naula_status status = chain_sort(chain->repos, chain->repo_count, sizeof *chain->repos, compare_repos);
    for (size_t index = 0; status == NAULA_OK && index < chain->repo_count; index++) {
        if (chain->repos[index].unread != NULL) {
            status = chain_note_unread(chain, chain->repos[index].name, chain->repos[index].unread);
        }
        if (status == NAULA_OK && chain->repos[index].unread != NULL) {
            status = chain_leave_out(chain, index, naula_memory_duplicate_text(chain->repos[index].unread));
        }
    }
    return status;
}

/** Takes out the repo looked at: it is a dependency like any outside the root. */
static void drop_repo(chain *chain, size_t index) {
    chain_repo_release(&chain->repos[index]);
    chain->repo_count--;
    memmove(&chain->repos[index], &chain->repos[index + 1], (chain->repo_count - index) * sizeof *chain->repos);
}

naula_status chain_read(chain *chain, naula_refusal *refusal) {
    int is_watched = cli_is_watched();
    chain_reading reading = {chain, NULL, 0};
    naula_status status = find_repos(&reading, is_watched, refusal);
    release_answers(&reading);
    for (size_t index = 0; status == NAULA_OK && index < chain->repo_count;) {
        int is_dropped = 0;
        status = resolve(chain, &chain->repos[index], &is_dropped);
        if (status == NAULA_OK && is_dropped) {
            drop_repo(chain, index);
            continue;
        }
        if (status == NAULA_OK) {
            status = say(&chain->repos[index].name, chain->repos[index].folders[0]);
        }
        if (status == NAULA_OK && is_watched) {
            cli_print_plain_format(stderr, "read %s", chain->repos[index].name);
            fputc('\n', stderr);
        }
        index++;
    }
    return status == NAULA_OK ? settle_repos(chain) : status;
}
