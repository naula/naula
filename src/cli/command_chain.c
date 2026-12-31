#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "chain.h"
#include "chain_land.h"
#include "layout_apply_internal.h"
#include "naula/memory.h"
#include "resolve_internal.h"
#include "status_internal.h"

int chain_is_asked(int count, char **values) {
    for (int index = 0; index < count; index++) {
        if (strcmp(values[index], "--chain") == 0) {
            return 1;
        }
    }
    return 0;
}

void *chain_grow(void *items, size_t count, size_t size) {
    char *grown = naula_memory_reallocate(items, (count + 1) * size);
    if (grown != NULL) {
        memset(grown + count * size, 0, size);
    }
    return grown;
}

naula_status chain_sort(void *items, size_t count, size_t size, int (*compare)(const void *left, const void *right)) {
    char *all = items;
    char *moved = naula_memory_allocate(size);
    if (moved == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (size_t index = 1; index < count; index++) {
        size_t place = index;
        while (place > 0 && compare(all + (place - 1) * size, all + index * size) > 0) {
            place--;
        }
        memcpy(moved, all + index * size, size);
        memmove(all + (place + 1) * size, all + place * size, (index - place) * size);
        memcpy(all + place * size, moved, size);
    }
    naula_memory_release(moved);
    return NAULA_OK;
}

size_t chain_find(const chain *chain, const char *id) {
    size_t index = 0;
    while (index < chain->repo_count && (id == NULL || strcmp(chain->repos[index].id, id) != 0)) {
        index++;
    }
    return index;
}

/** Whether the place may be the home known by account and name alone; a host that does not say leaves it open. */
static int may_be(const chain *chain, const checkout_places *origin, const naula_place *place) {
    const naula_home *home = &origin->unheard_home;
    naula_repository repository;
    naula_refusal refusal = cli_fresh_refusal();
    if (place->kind != NAULA_HOME_PROVIDER || strcmp(home->provider, place->provider) != 0 ||
        !naula_resolver_same_host(home->provider, home->host, place->host)) {
        return 0;
    }
    naula_status status = cli_history_lookup(chain->context->history, place, &repository, &refusal);
    if (status != NAULA_OK) {
        return status != NAULA_NOT_FOUND;
    }
    int is_same = naula_resolver_equals_ignoring_case(repository.account, home->account) &&
                  naula_resolver_equals_ignoring_case(repository.name, origin->unheard_name);
    naula_repository_release(&repository);
    return is_same;
}

static int leads_to(const chain *chain, const chain_repo *repo, const naula_reference *reference) {
    for (size_t index = 0; index < repo->origin_count; index++) {
        const checkout_places *origin = &repo->origins[index];
        for (size_t place = 0; place < reference->at_count; place++) {
            if (checkout_places_hold(origin, &reference->at[place]) ||
                (origin->unheard_name != NULL && may_be(chain, origin, &reference->at[place]))) {
                return 1;
            }
        }
    }
    return 0;
}

size_t chain_find_target(const chain *chain, const naula_dependency *dependency) {
    size_t found = chain_find(chain, dependency->reference.id);
    for (size_t index = 0; found == chain->repo_count && index < chain->repo_count; index++) {
        const chain_repo *repo = &chain->repos[index];
        if (repo->unread != NULL && leads_to(chain, repo, &dependency->reference)) {
            return index;
        }
    }
    return found;
}

const char *chain_short_name(const char *name) {
    const char *slash = strrchr(name, '/');
    return slash == NULL || slash[1] == '\0' || strstr(name, "://") != NULL ? name : slash + 1;
}

const char *chain_called(const chain *chain, const char *name) {
    const char *brief = chain_short_name(name);
    int is_shared = 0;
    for (size_t index = 0; index < chain->repo_count; index++) {
        const char *other = chain->repos[index].name;
        is_shared |= strcmp(other, name) != 0 && strcmp(chain_short_name(other), brief) == 0;
    }
    for (size_t index = 0; index < chain->unmoved_count; index++) {
        const char *other = chain->unmoved[index].name;
        is_shared |= strcmp(other, name) != 0 && strcmp(chain_short_name(other), brief) == 0;
    }
    return is_shared ? name : brief;
}

char *chain_reason(const cli_context *context, const char *id, const naula_refusal *refusal) {
    for (size_t index = context->question_count; index > 0; index--) {
        const char *question = context->questions[index - 1];
        if (strstr(question, id) != NULL && strncmp(question, refusal->code, strlen(refusal->code)) == 0) {
            return naula_memory_duplicate_text(question);
        }
    }
    return cli_format("%s: %s", refusal->code[0] == '\0' ? "refused" : refusal->code, refusal->detail);
}

naula_status chain_leave_out(chain *chain, size_t repo, char *reason) {
    chain_left_out *grown =
        reason == NULL ? NULL : chain_grow(chain->left_out, chain->left_out_count, sizeof *grown);
    if (grown == NULL) {
        naula_memory_release(reason);
        return NAULA_OUT_OF_MEMORY;
    }
    chain->left_out = grown;
    grown[chain->left_out_count].repo = repo;
    grown[chain->left_out_count++].reason = reason;
    chain->repos[repo].is_left_out = 1;
    return NAULA_OK;
}

static int same_ignoring_case(const char *left, const char *right) {
    for (; *left != '\0' && tolower((unsigned char)*left) == tolower((unsigned char)*right); left++, right++) {
    }
    return *left == *right;
}

static int is_named(const chain *chain, const chain_repo *repo, const char *word, const char *path) {
    const char *below = apply_below(chain->root, path);
    int is_it = strcmp(repo->id, word) == 0 || same_ignoring_case(repo->name, word) ||
                same_ignoring_case(chain_short_name(repo->name), word);
    for (size_t index = 0; !is_it && index < repo->folder_count; index++) {
        const char *folder = repo->folders[index];
        is_it = same_ignoring_case(folder, word) || same_ignoring_case(chain_short_name(folder), word) ||
                (below != NULL && same_ignoring_case(below, folder));
    }
    return is_it;
}

static int is_archived(const chain *chain, const char *word) {
    for (size_t index = 0; index < chain->archived_count; index++) {
        if (same_ignoring_case(chain->archived[index], word) ||
            same_ignoring_case(chain_short_name(chain->archived[index]), word)) {
            return 1;
        }
    }
    return 0;
}

static naula_status choose_start(chain *chain, const char *word, naula_refusal *refusal) {
    char *path = cli_absolute_path(word);
    char found[400] = "";
    size_t count = 0;
    for (size_t index = 0; path != NULL && index < chain->repo_count; index++) {
        if (is_named(chain, &chain->repos[index], word, path)) {
            size_t length = strlen(found);
            snprintf(found + length, sizeof found - length, "%s%s", count == 0 ? "" : ", ", chain->repos[index].name);
            chain->repos[index].is_start = 1;
            count++;
        }
    }
    naula_memory_release(path);
    if (path == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    if (count == 0 && is_archived(chain, word)) {
        naula_refuse(refusal, "repo-archived", "name a repo that still takes commits",
                     "%s is archived on its host, so no chain starts from it", word);
    } else if (count == 0) {
        naula_refuse(refusal, "repo-unknown", "name a checkout beneath the root by its folder, its name or its id",
                     "no repo beneath %s is named %s", chain->root, word);
    } else if (count > 1) {
        naula_refuse(refusal, "repo-ambiguous", "name it as <account>/<name>, by its folder beneath the root, or by its id",
                     "%s names more than one repo: %s", word, found);
    }
    return count == 1 ? NAULA_OK : NAULA_REFUSED;
}

naula_status chain_add_text(char ***list, size_t *count, const char *text) {
    char **grown = chain_grow(*list, *count, sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    *list = grown;
    grown[*count] = naula_memory_duplicate_text(text);
    if (grown[*count] == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    (*count)++;
    return NAULA_OK;
}

naula_status chain_note_unread(chain *chain, const char *name, const char *why) {
    char *words = cli_format("%s: %s", name, why);
    int is_known = 0;
    chain->is_incomplete = 1;
    for (size_t index = 0; words != NULL && index < chain->unread_count; index++) {
        is_known |= strcmp(chain->unread[index], words) == 0;
    }
    naula_status status = words == NULL ? NAULA_OUT_OF_MEMORY
                          : is_known    ? NAULA_OK
                                        : chain_add_text(&chain->unread, &chain->unread_count, words);
    naula_memory_release(words);
    return status;
}

static void release_texts(char **list, size_t count) {
    for (size_t index = 0; index < count; index++) {
        naula_memory_release(list[index]);
    }
    naula_memory_release(list);
}

/**
 * Whether a home may know more than the ones that answered. One known by no number that is `unverifiable` is an account
 * that holds no such repo, and one that is gone knows nothing.
 */
static int is_silent(const naula_verdict *verdict) {
    return strcmp(verdict->code, "home-unheard") == 0 || verdict->spent ||
           (verdict->home.number != 0 && strcmp(verdict->code, "unverifiable") == 0);
}

naula_status chain_unheard_home(const naula_resolution *resolution, char **words) {
    char told[CLI_TOLD_SIZE];
    *words = NULL;
    for (size_t index = 0; index < resolution->verdict_count; index++) {
        const naula_verdict *verdict = &resolution->verdicts[index];
        if (verdict->home.kind != NAULA_HOME_PROVIDER || !is_silent(verdict)) {
            continue;
        }
        char *place = verdict->home.number == 0 ? cli_format("a home") : naula_place_text(&verdict->home);
        *words = place == NULL ? NULL : cli_format("%s was not heard: %s", place, cli_verdict_told(verdict, told));
        naula_memory_release(place);
        return *words == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    return NAULA_OK;
}

void chain_repo_release(chain_repo *repo) {
    naula_memory_release(repo->id);
    naula_memory_release(repo->name);
    naula_memory_release(repo->home);
    naula_memory_release(repo->unread);
    naula_memory_release(repo->doubt);
    naula_memory_release(repo->needs);
    for (size_t index = 0; index < repo->folder_count; index++) {
        naula_memory_release(repo->folders[index]);
    }
    naula_memory_release(repo->folders);
    for (size_t index = 0; index < repo->origin_count; index++) {
        checkout_places_release(&repo->origins[index]);
    }
    naula_memory_release(repo->origins);
    release_texts(repo->later, repo->later_count);
    naula_resolution_release(&repo->resolution);
}

static void release(chain *chain) {
    chain_moves_release(chain);
    release_texts(chain->archived, chain->archived_count);
    release_texts(chain->unreadable, chain->unreadable_count);
    release_texts(chain->unread, chain->unread_count);
    for (size_t index = 0; index < chain->repo_count; index++) {
        chain_repo_release(&chain->repos[index]);
    }
    for (size_t index = 0; index < chain->left_out_count; index++) {
        naula_memory_release(chain->left_out[index].reason);
    }
    for (size_t index = 0; index < chain->held_count; index++) {
        naula_memory_release(chain->held[index].reason);
    }
    for (size_t index = 0; index < chain->failure_count; index++) {
        naula_memory_release(chain->failures[index].detail);
    }
    naula_memory_release(chain->repos);
    naula_memory_release(chain->left_out);
    naula_memory_release(chain->held);
    naula_memory_release(chain->failures);
}

static naula_status make_plan(chain *chain, const cli_arguments *arguments, naula_refusal *refusal) {
    naula_status status = chain_read(chain, refusal);
    chain->has_starts = arguments->positional_count > 0;
    for (size_t index = 0; status == NAULA_OK && index < arguments->positional_count; index++) {
        status = choose_start(chain, arguments->positional[index], refusal);
    }
    return status == NAULA_OK ? chain_plan(chain, refusal) : status;
}

/** Makes the plan, shows it and, where asked, carries it out; `*is_whole` 0 where not all of it could be. */
static naula_status run(chain *chain, const cli_arguments *arguments, int *is_whole, naula_refusal *refusal) {
    disk_lock *lock = NULL;
    naula_status status =
        arguments->land ? chain_land_lock(chain->context->cache_directory, chain->root, &lock, refusal) : NAULA_OK;
    if (status == NAULA_OK) {
        status = make_plan(chain, arguments, refusal);
    }
    if (status == NAULA_OK) {
        status = chain_print(chain, arguments->json, arguments->land);
    }
    for (size_t index = 0; index < chain->unreadable_count; index++) {
        cli_print_plain_format(stderr, "naula: warning: %s, so it is passed over", chain->unreadable[index]);
        fputc('\n', stderr);
    }
    *is_whole = !chain->is_incomplete;
    if (status == NAULA_OK && arguments->land) {
        status = chain_land(chain, arguments, is_whole, refusal);
    }
    disk_lock_release(lock);
    return status;
}

static void print_incomplete(void) {
    fputs("naula: chain-incomplete: something could not be read, as the plan says beside it; the rest of it stands\n",
          stderr);
}

int chain_command(int count, char **values) {
    cli_arguments arguments;
    if (!cli_parse_arguments("update --chain", count, values,
                             CLI_ALLOW_CHAIN | CLI_ALLOW_ROOT | CLI_ALLOW_JSON | CLI_ALLOW_ACCEPT, 0, CLI_LIST_LIMIT,
                             &arguments)) {
        return CLI_USAGE;
    }
    naula_refusal refusal = cli_fresh_refusal();
    cli_context context;
    chain chain;
    memset(&context, 0, sizeof context);
    memset(&chain, 0, sizeof chain);
    char *root = NULL;
    int is_open = 0;
    int is_whole = 0;
    naula_status status = status_open_root(&arguments, &root, &refusal);
    if (status == NAULA_OK) {
        status = cli_context_open(&arguments, &context, &refusal);
        is_open = status == NAULA_OK;
    }
    if (status == NAULA_OK) {
        chain.context = &context;
        chain.root = root;
        status = run(&chain, &arguments, &is_whole, &refusal);
    }
    int is_incomplete = chain.is_incomplete;
    release(&chain);
    if (is_open) {
        cli_print_questions(&context);
        cli_context_close(&context);
    }
    naula_memory_release(root);
    if (status != NAULA_OK) {
        return cli_refused(status, &refusal);
    }
    if (is_incomplete) {
        print_incomplete();
    }
    return is_whole ? CLI_DONE : CLI_REFUSED;
}
