#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "chain.h"
#include "naula/memory.h"

#define SHORT_COMMIT 7

#define say(...) cli_print_plain_format(stdout, __VA_ARGS__)

static void say_line(int width, const char *name, const char *words) {
    say("  %-*s  %s", width, name, words);
    putchar('\n');
}

static const char *plural(size_t count) {
    return count == 1 ? "" : "s";
}

static char *names_of(const chain *chain, const chain_unmoved *entry) {
    char *names = NULL;
    for (size_t index = 0; index < entry->repo_count; index++) {
        const char *name = chain->repos[entry->repos[index]].name;
        char *longer = names == NULL ? cli_format("%s", name) : cli_format("%s, %s", names, name);
        naula_memory_release(names);
        names = longer;
        if (names == NULL) {
            return NULL;
        }
    }
    return names;
}

/** Why the dependency stays and what moves it, the same words for a person and a program; NULL when memory ran out. */
static char *words_on(const chain *chain, const chain_unmoved *entry) {
    if (entry->kind == CHAIN_STAYS_BEHIND) {
        return cli_format("%s%zu commit%s behind in %zu repo%s; naula update %s moves it",
                          entry->is_behind_by_several ? "up to " : "", entry->behind, plural(entry->behind),
                          entry->repo_count, plural(entry->repo_count), entry->folder);
    }
    char *names = names_of(chain, entry);
    char *words = NULL;
    if (names != NULL && entry->kind == CHAIN_STAYS_COPIED) {
        words = cli_format("copied at %s in %s; naula update %s there folds it", entry->detail, names, entry->folder);
    } else if (names != NULL) {
        words = cli_format("%s; in %s", entry->detail, names);
    }
    naula_memory_release(names);
    return words;
}

static int wider(int width, const char *name) {
    int length = (int)strlen(name);
    return length > width ? length : width;
}

static void print_heading(const chain *chain) {
    size_t named = 0;
    printf("chain %s", chain->has_starts ? "from " : "of every repo");
    for (size_t index = 0; index < chain->repo_count; index++) {
        if (chain->repos[index].is_start) {
            say("%s%s", named++ == 0 ? "" : " and ", chain->repos[index].name);
        }
    }
    if (chain->landing_count == 0) {
        printf(", nothing to move");
    } else {
        printf(", %zu repo%s in %zu step%s", chain->landing_count, plural(chain->landing_count), chain->step_count,
               plural(chain->step_count));
    }
    printf("; %zu already current\n", chain->current_count);
}

/** Whether an earlier entry of the repo makes the same move, as one checked out at two paths does. */
static int is_said(const chain_repo *repo, size_t index) {
    const chain_move *move = &repo->moves[index];
    for (size_t earlier = 0; earlier < index; earlier++) {
        const chain_move *said = &repo->moves[earlier];
        if (said->target == move->target && strcmp(said->to, move->to) == 0 &&
            (move->to[0] == '\0' || strcmp(said->from, move->from) == 0)) {
            return 1;
        }
    }
    return 0;
}

static void print_moves(const chain *chain, const chain_repo *repo) {
    for (size_t index = 0; index < repo->move_count; index++) {
        const chain_move *move = &repo->moves[index];
        if (is_said(repo, index)) {
            continue;
        }
        say("%s%s", index == 0 ? "" : ", ", chain_called(chain, chain->repos[move->target].name));
        if (move->to[0] != '\0') {
            printf(" %.*s to %.*s", SHORT_COMMIT, move->from, SHORT_COMMIT, move->to);
        }
    }
}

/** Names the CI that no update branch starts, so nobody takes the landing for tested by it, and ends the line. */
static void print_later(const chain_repo *repo) {
    for (size_t index = 0; index < repo->later_count; index++) {
        say("%s%s", index == 0 ? "; answers only after landing: " : ", ", repo->later[index]);
    }
    putchar('\n');
}

static void print_step(const chain *chain, size_t step, int width) {
    int is_first = 1;
    for (size_t index = 0; index < chain->repo_count; index++) {
        if (chain->repos[index].step != step) {
            continue;
        }
        if (is_first) {
            printf("%3zu  ", step);
        } else {
            printf("     ");
        }
        say("%-*s  ", width, chain->repos[index].name);
        print_moves(chain, &chain->repos[index]);
        print_later(&chain->repos[index]);
        is_first = 0;
    }
}

static void print_steps(const chain *chain) {
    int width = 0;
    for (size_t index = 0; index < chain->repo_count; index++) {
        width = chain->repos[index].step > 0 ? wider(width, chain->repos[index].name) : width;
    }
    for (size_t step = 1; step <= chain->step_count; step++) {
        print_step(chain, step, width);
    }
}

static void print_reasons(const chain *chain, const char *heading, const chain_left_out *list, size_t count) {
    int width = 0;
    for (size_t index = 0; index < count; index++) {
        width = wider(width, chain->repos[list[index].repo].name);
    }
    if (count > 0) {
        puts(heading);
    }
    for (size_t index = 0; index < count; index++) {
        say_line(width, chain->repos[list[index].repo].name, list[index].reason);
    }
}

/** `words` holds what is said of each entry of `unmoved`. */
static void print_unmoved(const chain *chain, char *const *words) {
    int width = 0;
    for (size_t index = 0; index < chain->unmoved_count; index++) {
        width = wider(width, chain_called(chain, chain->unmoved[index].name));
    }
    if (chain->unmoved_count > 0) {
        puts("not moved");
    }
    for (size_t index = 0; index < chain->unmoved_count; index++) {
        say_line(width, chain_called(chain, chain->unmoved[index].name), words[index]);
    }
}

static void print_failures(const chain *chain) {
    int width = 0;
    for (size_t index = 0; index < chain->failure_count; index++) {
        width = wider(width, chain->repos[chain->failures[index].repo].name);
    }
    if (chain->failure_count > 0) {
        puts("would fail");
    }
    for (size_t index = 0; index < chain->failure_count; index++) {
        say_line(width, chain->repos[chain->failures[index].repo].name, chain->failures[index].detail);
    }
}

static int add_text(cJSON *object, const char *name, const char *text) {
    return (text == NULL ? cJSON_AddNullToObject(object, name) : cJSON_AddStringToObject(object, name, text)) != NULL;
}

/** Adds `item` to `list`, releasing it where it is not `is_whole`. */
static int add_item(cJSON *list, cJSON *item, int is_whole) {
    if (item != NULL && is_whole && cJSON_AddItemToArray(list, item)) {
        return 1;
    }
    cJSON_Delete(item);
    return 0;
}

static int add_repo(cJSON *object, const chain_repo *repo) {
    const char *id = naula_id_is_valid(repo->id, strlen(repo->id)) ? repo->id : NULL;
    return object != NULL && add_text(object, "id", id) && add_text(object, "name", repo->name) &&
           add_text(object, "home", repo->home);
}

static cJSON *move_json(const chain *chain, const chain_move *move) {
    const chain_repo *target = &chain->repos[move->target];
    cJSON *object = cJSON_CreateObject();
    if (object != NULL && add_text(object, "id", target->id) && add_text(object, "name", target->name) &&
        add_text(object, "from", move->from) && add_text(object, "to", move->to[0] == '\0' ? NULL : move->to) &&
        add_text(object, "path", move->path)) {
        return object;
    }
    cJSON_Delete(object);
    return NULL;
}

static int add_moves(const chain *chain, cJSON *object, const chain_repo *repo) {
    cJSON *moves = cJSON_AddArrayToObject(object, "moves");
    int made = moves != NULL;
    for (size_t index = 0; made && index < repo->move_count; index++) {
        made = add_item(moves, move_json(chain, &repo->moves[index]), 1);
    }
    return made;
}

static int add_texts(cJSON *whole, const char *name, char *const *list, size_t count) {
    cJSON *array = cJSON_AddArrayToObject(whole, name);
    int made = array != NULL;
    for (size_t index = 0; made && index < count; index++) {
        made = add_item(array, cJSON_CreateString(list[index]), 1);
    }
    return made;
}

static int add_steps(const chain *chain, cJSON *whole) {
    cJSON *steps = cJSON_AddArrayToObject(whole, "steps");
    int made = steps != NULL;
    for (size_t step = 1; made && step <= chain->step_count; step++) {
        cJSON *list = cJSON_CreateArray();
        made = add_item(steps, list, 1);
        for (size_t index = 0; made && index < chain->repo_count; index++) {
            const chain_repo *repo = &chain->repos[index];
            if (repo->step == step) {
                cJSON *item = cJSON_CreateObject();
                made = add_item(list, item, add_repo(item, repo) && add_moves(chain, item, repo) &&
                                                add_texts(item, "answers_later", repo->later, repo->later_count));
            }
        }
    }
    return made;
}

static int add_reasons(const chain *chain, cJSON *whole, const char *name, const chain_left_out *list, size_t count) {
    cJSON *array = cJSON_AddArrayToObject(whole, name);
    int made = array != NULL;
    for (size_t index = 0; made && index < count; index++) {
        cJSON *item = cJSON_CreateObject();
        made = add_item(array, item,
                        add_repo(item, &chain->repos[list[index].repo]) && add_text(item, "reason", list[index].reason));
    }
    return made;
}

static int add_names(const chain *chain, cJSON *object, const chain_unmoved *entry) {
    cJSON *repos = cJSON_AddArrayToObject(object, "repos");
    int made = repos != NULL;
    for (size_t index = 0; made && index < entry->repo_count; index++) {
        made = add_item(repos, cJSON_CreateString(chain->repos[entry->repos[index]].name), 1);
    }
    return made;
}

static int add_unmoved(const chain *chain, cJSON *whole, char *const *words) {
    cJSON *list = cJSON_AddArrayToObject(whole, "not_moved");
    int made = list != NULL;
    for (size_t index = 0; made && index < chain->unmoved_count; index++) {
        const chain_unmoved *entry = &chain->unmoved[index];
        int has_count = entry->kind == CHAIN_STAYS_BEHIND;
        cJSON *item = cJSON_CreateObject();
        made = add_item(list, item,
                        item != NULL && add_text(item, "id", entry->id) && add_text(item, "name", entry->name) &&
                            add_text(item, "reason", words[index]) &&
                            (!has_count || cJSON_AddNumberToObject(item, "behind", (double)entry->behind) != NULL) &&
                            add_names(chain, item, entry));
    }
    return made;
}

static int add_failures(const chain *chain, cJSON *whole) {
    cJSON *list = cJSON_AddArrayToObject(whole, "would_fail");
    int made = list != NULL;
    for (size_t index = 0; made && index < chain->failure_count; index++) {
        const chain_failure *failure = &chain->failures[index];
        cJSON *item = cJSON_CreateObject();
        made = add_item(list, item,
                        add_repo(item, &chain->repos[failure->repo]) && add_text(item, "code", failure->code) &&
                            add_text(item, "detail", failure->detail) && add_text(item, "fix", failure->fix));
    }
    return made;
}

static void print_text(const chain *chain, char *const *words, int is_landed) {
    print_heading(chain);
    print_steps(chain);
    print_reasons(chain, "left out", chain->left_out, chain->left_out_count);
    print_reasons(chain, "held", chain->held, chain->held_count);
    print_unmoved(chain, words);
    print_failures(chain);
    if (chain->archived_count > 0) {
        printf("passed over: %zu archived repo%s\n", chain->archived_count, plural(chain->archived_count));
    }
    if (chain->landing_count > 0 && !is_landed) {
        puts("run it with --land");
    }
}

static int add_event(cJSON *whole) {
    char now[CLI_TIME_SIZE];
    cli_write_time(now);
    return add_text(whole, "event", "plan") && add_text(whole, "time", now);
}

static naula_status print_json(const chain *chain, char *const *words, int is_landed) {
    cJSON *whole = cJSON_CreateObject();
    int made = whole != NULL && (!is_landed || add_event(whole)) && add_steps(chain, whole) &&
               add_reasons(chain, whole, "left_out", chain->left_out, chain->left_out_count) &&
               add_reasons(chain, whole, "held", chain->held, chain->held_count) &&
               add_unmoved(chain, whole, words) && add_failures(chain, whole) &&
               cJSON_AddNumberToObject(whole, "current", (double)chain->current_count) != NULL &&
               add_texts(whole, "passed_over", chain->archived, chain->archived_count) &&
               add_texts(whole, "unreadable", chain->unreadable, chain->unreadable_count) &&
               add_texts(whole, "unread", chain->unread, chain->unread_count) &&
               cJSON_AddBoolToObject(whole, "complete", !chain->is_incomplete) != NULL;
    char *printed = made ? cJSON_PrintUnformatted(whole) : NULL;
    cJSON_Delete(whole);
    if (printed == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    cli_print_json_line(stdout, printed);
    cJSON_free(printed);
    return NAULA_OK;
}

naula_status chain_print(const chain *chain, int as_json, int is_landed) {
    char **words = naula_memory_allocate((chain->unmoved_count + 1) * sizeof *words);
    naula_status status = words == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    size_t count = 0;
    for (; status == NAULA_OK && count < chain->unmoved_count; count++) {
        words[count] = words_on(chain, &chain->unmoved[count]);
        status = words[count] == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    if (status == NAULA_OK && as_json) {
        status = print_json(chain, words, is_landed);
    } else if (status == NAULA_OK) {
        print_text(chain, words, is_landed);
    }
    for (size_t index = 0; index < count; index++) {
        naula_memory_release(words[index]);
    }
    naula_memory_release(words);
    return status;
}
