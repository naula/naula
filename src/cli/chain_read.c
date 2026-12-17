#include <stdio.h>
#include <string.h>

#include "chain.h"
#include "layout_apply_internal.h"
#include "naula/memory.h"
#include "status_internal.h"

/** The entry for `id`, a new one for an id not seen yet; `repo_count` unchanged when memory ran out. */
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
    char **grown = chain_grow(repo->folders, repo->folder_count, sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    repo->folders = grown;
    grown[repo->folder_count] = naula_memory_duplicate_text(below == NULL ? "." : below);
    if (grown[repo->folder_count] == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    repo->folder_count++;
    return NAULA_OK;
}

/** Takes `reason` over. Nothing of the repo is known then but its first folder, which names it. */
static naula_status leave_unread(chain *chain, size_t repo, char *reason, int is_unknown) {
    chain_repo *left = &chain->repos[repo];
    left->unread = reason;
    chain->is_incomplete |= is_unknown;
    if (left->name == NULL) {
        left->name = naula_memory_duplicate_text(left->folders[0]);
    }
    return left->name == NULL || reason == NULL ? NAULA_OUT_OF_MEMORY
                                                : chain_leave_out(chain, repo, naula_memory_duplicate_text(reason));
}

/** A checkout whose id cannot be told is an entry of its own, under its folder. */
static naula_status add_unknown(chain *chain, const char *path, char *reason) {
    size_t repo = 0;
    naula_status status = find_or_add(chain, path, &repo);
    if (status == NAULA_OK) {
        status = add_folder(chain, &chain->repos[repo], path);
    }
    if (status != NAULA_OK) {
        naula_memory_release(reason);
        return status;
    }
    return leave_unread(chain, repo, reason, 1);
}

/** Whether a remote of the checkout leads off this disk, or to a host naula knows. */
static naula_status has_remote(const char *path, int *has, naula_refusal *refusal) {
    char *urls[CLI_REMOTE_LIMIT];
    size_t count = 0;
    *has = 0;
    naula_status status = cli_remote_urls(path, urls, &count, refusal);
    for (size_t index = 0; index < count; index++) {
        naula_home home;
        char *name = NULL;
        *has = *has || !status_url_is_local(urls[index]);
        if (!*has) {
            *has = cli_home_for_url(urls[index], &home, &name);
            naula_home_release(&home);
            naula_memory_release(name);
        }
        naula_memory_release(urls[index]);
    }
    return status;
}

static naula_status refuse_shallow(const char *path, naula_refusal *refusal) {
    const char *arguments[] = {"rev-parse", "--is-shallow-repository", NULL};
    naula_run_result result;
    naula_status status = cli_git(path, arguments, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    int is_shallow = strncmp(result.output, "true", 4) == 0;
    naula_run_result_release(&result);
    if (is_shallow) {
        naula_refuse(refusal, "shallow-checkout", "run git fetch --unshallow there",
                     "it is a shallow clone, so its oldest commit says nothing of its id; git fetch --unshallow there");
        return NAULA_REFUSED;
    }
    return NAULA_OK;
}

/** The file in the checkout, empty where naula does not read it: what the repo is, its home says. */
static naula_status read_own_file(const char *path, naula_repo_file *file) {
    naula_refusal ignored = cli_fresh_refusal();
    naula_status status = cli_read_repo_file(path, file, &ignored);
    if (status != NAULA_OK) {
        naula_repo_file_release(file);
        memset(file, 0, sizeof *file);
        file->size = sizeof *file;
    }
    return status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
}

/** Takes `places` over as one origin more, unless one the repo has holds them all. */
static naula_status add_origin(chain_repo *repo, checkout_places *places) {
    int is_known = places->count == 0;
    for (size_t index = 0; !is_known && index < repo->origin_count; index++) {
        size_t held = 0;
        while (held < places->count && checkout_places_hold(&repo->origins[index], &places->items[held])) {
            held++;
        }
        is_known = held == places->count;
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

/** Places custody gave the checkout belong together; any other is an origin of its own, since one may be a fork. */
static naula_status add_origins(chain_repo *repo, checkout_places *places) {
    naula_status status = NAULA_OK;
    if (places->are_kept) {
        return add_origin(repo, places);
    }
    for (size_t index = 0; status == NAULA_OK && index < places->count; index++) {
        checkout_places one = {0};
        const naula_place *place = &places->items[index];
        status = checkout_places_add(&one, place->provider, place->host, place->number);
        status = status == NAULA_OK ? add_origin(repo, &one) : status;
    }
    checkout_places_release(places);
    return status;
}

static naula_status identify(chain *chain, const char *path, const naula_repo_file *file, naula_refusal *refusal) {
    checkout_places places = {0};
    char id[80];
    size_t repo = 0;
    naula_status status = refuse_shallow(path, refusal);
    if (status == NAULA_OK) {
        status = checkout_id_read(path, file, id, refusal);
    }
    if (status == NAULA_OK) {
        status = find_or_add(chain, id, &repo);
    }
    if (status == NAULA_OK) {
        status = add_folder(chain, &chain->repos[repo], path);
    }
    if (status == NAULA_OK) {
        status = checkout_places_read(chain->context, path, file, &places, refusal);
    }
    if (status == NAULA_OK) {
        return add_origins(&chain->repos[repo], &places);
    }
    checkout_places_release(&places);
    return status;
}

static naula_status add_checkout(chain *chain, const char *path) {
    naula_refusal refusal = cli_fresh_refusal();
    char *file_path = cli_join(path, "repo.json");
    int has_file = file_path != NULL && cli_exists(file_path);
    int is_published = 0;
    naula_repo_file file;
    if (!has_file) {
        naula_memory_release(file_path);
        return file_path == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    naula_memory_release(file_path);
    naula_status status = has_remote(path, &is_published, &refusal);
    if (status == NAULA_OK && !is_published) {
        return NAULA_OK;
    }
    if (status == NAULA_OK) {
        status = read_own_file(path, &file);
        if (status == NAULA_OK) {
            status = identify(chain, path, &file, &refusal);
            naula_repo_file_release(&file);
        }
    }
    return status == NAULA_OK || status == NAULA_OUT_OF_MEMORY
               ? status
               : add_unknown(chain, path, cli_format("%s", refusal.detail));
}

static naula_status find_repos(chain *chain, naula_refusal *refusal) {
    status_found_list found;
    naula_status status = status_find(chain->root, chain->root, &found, refusal);
    for (size_t index = 0; status == NAULA_OK && index < found.count; index++) {
        const status_found *item = &found.items[index];
        if (item->fold != STATUS_NOT_FOLDED) {
            continue;
        }
        status = item->unreadable != NULL ? add_unknown(chain, item->path, cli_format("%s", item->unreadable))
                                          : add_checkout(chain, item->path);
    }
    status_found_release(&found);
    return status;
}

static naula_status name_by_host(chain_repo *repo) {
    const naula_repository *serving = cli_serving_repository(&repo->resolution);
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

/** Resolves the repo from one origin more; `*reason` is why nothing can be said of it, `*no_home` why that one is none. */
static naula_status try_origin(chain *chain, chain_repo *repo, const checkout_places *origin, char **reason,
                               char **no_home) {
    naula_refusal refusal = cli_fresh_refusal();
    naula_reference reference = {sizeof reference, repo->id, NULL, (naula_place *)origin->items, origin->count};
    naula_resolution found;
    naula_status status = cli_resolve(chain->context, &reference, &found, &refusal);
    char **said = status != NAULA_OK && is_no_home(status, &refusal) ? no_home : reason;
    char *words = NULL;
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (status != NAULA_OK) {
        words = chain_reason(chain->context, repo->id, &refusal);
    } else if (found.state != NAULA_CURRENT || cli_serving_repository(&found) == NULL) {
        words = cli_format("no home serving its true tip answered");
    } else if (repo->resolution.home_count == 0) {
        repo->resolution = found;
        return NAULA_OK;
    } else if (share_a_home(&repo->resolution, &found)) {
        naula_resolution_release(&found);
        return NAULA_OK;
    } else {
        words = say_contested(&repo->resolution, &found);
    }
    naula_resolution_release(&found);
    naula_memory_release(*said);
    *said = words;
    return words == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/**
 * Resolves the repo from each origin apart.
 *
 * @implNote Custody takes every place of one `at` for a home where no version of the file states any, so a fork named
 * beside the original would be admitted with it. Asked alone, a fork is refused as the copy it is.
 */
static naula_status resolve(chain *chain, size_t index) {
    chain_repo *repo = &chain->repos[index];
    char *reason = NULL;
    char *no_home = NULL;
    naula_status status = NAULA_OK;
    for (size_t each = 0; status == NAULA_OK && reason == NULL && each < repo->origin_count; each++) {
        status = try_origin(chain, repo, &repo->origins[each], &reason, &no_home);
    }
    if (status == NAULA_OK && reason == NULL && repo->resolution.home_count == 0) {
        reason = no_home != NULL ? no_home
                                 : cli_format("no host answered for a home its naula-at, its repo.json or its remotes "
                                              "name");
        no_home = reason == no_home ? NULL : no_home;
        status = reason == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    naula_memory_release(no_home);
    if (status != NAULA_OK || reason != NULL) {
        if (status == NAULA_OK) {
            return leave_unread(chain, index, reason, 1);
        }
        naula_memory_release(reason);
        return status;
    }
    status = name_by_host(repo);
    if (status == NAULA_OK && repo->resolution.file.name == NULL) {
        return leave_unread(chain, index, cli_format("its home holds no repo.json naula reads"), 0);
    }
    return status;
}

naula_status chain_read(chain *chain, naula_refusal *refusal) {
    int is_watched = cli_is_watched();
    naula_status status = find_repos(chain, refusal);
    for (size_t index = 0; status == NAULA_OK && index < chain->repo_count; index++) {
        if (chain->repos[index].unread == NULL) {
            status = resolve(chain, index);
        }
        if (status == NAULA_OK && is_watched) {
            fprintf(stderr, "read %s\n", chain->repos[index].name);
        }
    }
    return status;
}
