#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"
#include "resolve_internal.h"
#include "cli.h"
#include "disk.h"
#include "forge_common.h"
#include "naula/git.h"
#include "naula/json.h"
#include "naula/memory.h"
#include "repository_internal.h"
#include "shape.h"

#define SPENT_SECONDS 3

/**
 * A provider named `forge` whose repositories a test describes in the JSON file `NAULA_TEST_FORGE`: `{ "repos": [ {
 * "number", "account", "name", "path", "default_branch"?, "archived"?, "fork_parent"?, "gone"?, "topics"?, "timed_out"?,
 * "forbidden"?, "contents_forbidden"?, "refuse_rename"?, "refuse_transfer"?, "topics_shown_for_reads"?, "private"?,
 * "description"?, "language"?, "fork"?, "size"?, "language_apart"?, "completion_forbidden"?, "checks"?,
 * "checks_forbidden"?, "refuse_rerun"?, "address"?, "listed_in_part"? } ], "log"?: [], "addresses"?: { "<address>":
 * "<path>" } }`, each served from the local git repository at `path`. The facts are read as GitHub's are, those of a
 * listing too, which leaves out whether a repo `listed_in_part` is private; `language_apart` has a lookup show an empty
 * language whatever there is, as Gitea's does.
 * Every write it takes is applied to the file and appended to `log`, and a repo it creates is a bare repository beside the
 * file. A run's listing numbered `NAULA_TEST_LIST_FAILS_AT` (from 1) times out, and so does every find of the
 * `<account>/<name>` `NAULA_TEST_FIND_TIMES_OUT_FOR` names. Every read it answers appends one line `<operation> <subject>`
 * to the file `NAULA_TEST_FORGE_READS` when that is set, so a test counts what a run asks a host, and while
 * `NAULA_TEST_FORGE_RATE_LIMITED` is set every read past the number it names is refused `rate_limited`, as a host whose
 * budget ran out answers; while `NAULA_TEST_FORGE_SPENT_AT` names a number, the first read of that number is refused so. So
 * is every one while the file `NAULA_TEST_FORGE_SPENT_WHILE` names is there, until `NAULA_TEST_FORGE_RESET`. While
 * `NAULA_TEST_FORGE_CHANGED_AFTER` is `<operation> <number> <times> <changed> <member> <value>`, somebody sets that
 * member of the repo `changed` by hand once that many such reads of the run are answered. A transferred repo's next
 * `old_account_shown_for` lookups still show the account it left. While
 * `NAULA_TEST_FORGE_TOKEN_HIDES` is set the credential says it may not see every repo, and while
 * `NAULA_TEST_FORGE_HIDING_SILENT` is set it answers nothing about that; while `NAULA_TEST_FORGE_NO_ROLES` is set the forge
 * tells no account's role. `NAULA_TEST_FORGE_WITHOUT_CHECKS` makes it a provider built before a commit's checks could be
 * read, and so before it could say what a credential hides, and `NAULA_TEST_FORGE_QUIET` adds such a one beside it, named
 * `quiet`, which serves the same repositories. `checks` is `{ "<whole commit or *>": [ [ { "workflow", "branch"?, "event",
 * "state", "number"? } ], ... ] }`, `state` one of `running`, `passed`, `failed`, `skipped` and `unclaimed`. A commit's
 * reads answer its lists one after the other, the last repeating; an answer may also be the word `silent`, which times out,
 * or `spent`, which is `rate_limited` for the next three seconds. `attempt` is what the host says of a check whose rerun it
 * does not show yet. Under `*` every commit has reads of its own. A rerun passes one list over, so a test sees that it
 * happened. What was read and rerun is kept in `<forge>.checks`, a line each, so each program a test starts goes on where
 * the last one stopped. A check without a `number` gets one from its place, so one keeps its number by keeping its place
 * from list to list; `number` 0 is another reporter's. It lets a test drive the naula program end to end with no host, and
 * exists only in a test build. `addresses` serves the repository at a path from an address no number has, and an address
 * neither names answers nothing, so no test reaches a network.
 */
static cJSON *forge;
static char *forge_path;

static const cJSON *repos_of(void) {
    return cJSON_GetObjectItemCaseSensitive(forge, "repos");
}

static const char *text_of(const cJSON *repo, const char *name) {
    const cJSON *member = cJSON_GetObjectItemCaseSensitive(repo, name);
    return cJSON_IsString(member) ? member->valuestring : NULL;
}

static uint64_t number_of(const cJSON *repo, const char *name) {
    const cJSON *member = cJSON_GetObjectItemCaseSensitive(repo, name);
    return cJSON_IsNumber(member) ? (uint64_t)member->valuedouble : 0;
}

static int flag_of(const cJSON *repo, const char *name) {
    return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(repo, name));
}

static naula_status refuse(naula_refusal *refusal, naula_status status, const char *code, const char *detail) {
    naula_refuse(refusal, code, "fix the test forge", "the test forge answered %s", detail);
    return status;
}

static const cJSON *by_number(uint64_t number, naula_refusal *refusal, naula_status *status) {
    const cJSON *repo = NULL;
    cJSON_ArrayForEach(repo, repos_of()) {
        if (number_of(repo, "number") == number) {
            *status = flag_of(repo, "gone")        ? refuse(refusal, NAULA_NOT_FOUND, "not_found", "gone")
                      : flag_of(repo, "forbidden") ? refuse(refusal, NAULA_REFUSED, "forbidden", "forbidden")
                      : flag_of(repo, "timed_out") ? refuse(refusal, NAULA_TIMED_OUT, "timed_out", "too slowly")
                                                   : NAULA_OK;
            return *status == NAULA_OK ? repo : NULL;
        }
    }
    *status = refuse(refusal, NAULA_NOT_FOUND, "not_found", "no such number");
    return NULL;
}

static naula_status keep(const char *format, ...);
static naula_status set_member(cJSON *repo, const char *name, cJSON *made);

/** What somebody changes by hand before the next call to the forge is answered; number 0 is nothing. */
typedef struct hand_change {
    unsigned long long number;
    char member[40];
    char value[1024];
} hand_change;

static hand_change by_hand;

static void watch_for_the_change(const char *operation, uint64_t number) {
    static unsigned seen;
    char wanted_operation[32];
    unsigned long long wanted = 0;
    unsigned times = 0;
    hand_change change;
    char *given = cli_environment("NAULA_TEST_FORGE_CHANGED_AFTER");
    if (given != NULL &&
        sscanf(given, "%31s %llu %u %llu %39s %1023[^\n]", wanted_operation, &wanted, &times, &change.number,
               change.member, change.value) == 6 &&
        wanted == number && strcmp(wanted_operation, operation) == 0 && ++seen == times) {
        by_hand = change;
    }
    naula_memory_release(given);
}

static void change_by_hand(void) {
    uint64_t number = by_hand.number;
    by_hand.number = 0;
    cJSON *repo = NULL;
    cJSON_ArrayForEach(repo, cJSON_GetObjectItemCaseSensitive(forge, "repos")) {
        if (number != 0 && number_of(repo, "number") == number) {
            int is_flag = strcmp(by_hand.value, "true") == 0;
            set_member(repo, by_hand.member, is_flag ? cJSON_CreateTrue() : cJSON_CreateString(by_hand.value));
            keep("by hand %llu %s", (unsigned long long)number, by_hand.member);
        }
    }
}

static void note_read(const char *operation, const char *subject, uint64_t number) {
    char *reads = cli_environment("NAULA_TEST_FORGE_READS");
    if (reads != NULL) {
        FILE *file = fopen(reads, "ab");
        if (file != NULL) {
            fprintf(file, "%s %s %llu\n", operation, subject == NULL ? "-" : subject, (unsigned long long)number);
            fclose(file);
        }
        naula_memory_release(reads);
    }
}

/** Counts one read and refuses it while the forge's budget is spent. */
static naula_status take_read(const char *operation, const char *subject, uint64_t number, naula_refusal *refusal) {
    change_by_hand();
    watch_for_the_change(operation, number);
    note_read(operation, subject, number);
    static unsigned taken;
    char *spent = cli_environment("NAULA_TEST_FORGE_RATE_LIMITED");
    unsigned budget = spent == NULL ? 0 : (unsigned)strtoul(spent, NULL, 10);
    naula_memory_release(spent);
    char *spent_at = cli_environment("NAULA_TEST_FORGE_SPENT_AT");
    int spent_here = spent_at != NULL && number != 0 && strtoull(spent_at, NULL, 10) == number;
    naula_memory_release(spent_at);
    char *while_there = cli_environment("NAULA_TEST_FORGE_SPENT_WHILE");
    spent_here |= while_there != NULL && cli_exists(while_there);
    naula_memory_release(while_there);
    if ((spent != NULL && ++taken > budget) || spent_here) {
        char *reset = cli_environment("NAULA_TEST_FORGE_RESET");
        naula_refuse(refusal, "rate_limited", "wait for the host's rate limit to reset, then try again",
                     "the test forge's request budget is spent; it resets at %s",
                     reset == NULL ? "2026-12-05T13:00:00Z" : reset);
        naula_memory_release(reset);
        return NAULA_REFUSED;
    }
    return NAULA_OK;
}

static char *copy(const char *text) {
    return text == NULL ? NULL : naula_memory_duplicate_text(text);
}

static char *clone_url_of(const cJSON *repo) {
    const char *path = text_of(repo, "path");
    return path == NULL ? NULL : cli_format("file://%s%s", path[0] == '/' ? "" : "/", path);
}

#define ADDRESS_START "https://forge.invalid/n/"

/** `address`, or `https://forge.invalid/n/<number>`, which stays the repo's through a rename as a redirect would. */
static char *address_of(const cJSON *repo) {
    const char *address = text_of(repo, "address");
    return address != NULL ? copy(address)
                           : cli_format(ADDRESS_START "%llu", (unsigned long long)number_of(repo, "number"));
}

char *cli_test_forge_address(uint64_t number) {
    const cJSON *repo = NULL;
    cJSON_ArrayForEach(repo, repos_of()) {
        if (number_of(repo, "number") == number) {
            return address_of(repo);
        }
    }
    return NULL;
}

char *cli_test_forge_fetch_url(const char *address) {
    const char *path = text_of(cJSON_GetObjectItemCaseSensitive(forge, "addresses"), address);
    const cJSON *repo = NULL;
    cJSON_ArrayForEach(repo, repos_of()) {
        int is_silent = flag_of(repo, "gone") || flag_of(repo, "timed_out");
        char *own = path != NULL || is_silent ? NULL : address_of(repo);
        path = own != NULL && strcmp(own, address) == 0 ? text_of(repo, "path") : path;
        naula_memory_release(own);
    }
    path = path == NULL ? "/no/such/repository" : path;
    return cli_format("file://%s%s", path[0] == '/' ? "" : "/", path);
}

static const forge_silence told_whole = {0, 0};
static const forge_flavor flavor_of_facts = {"The test forge", "", NULL, naula_forge_visibility_of_private};

/** Leaves the language to the listing and the completion. */
static naula_status hide_language(naula_repository *out) {
    naula_repository unread = naula_repository_fresh();
    return naula_repository_take_facts(out, &unread, NAULA_FACT_LANGUAGE);
}

static naula_status fill(const cJSON *repo, const forge_silence *silence, naula_repository *out) {
    naula_shape_clear(out, sizeof *out);
    out->number = number_of(repo, "number");
    out->fork_parent = number_of(repo, "fork_parent");
    out->archived = flag_of(repo, "archived");
    const char *branch = text_of(repo, "default_branch");
    out->account = copy(text_of(repo, "account"));
    out->name = copy(text_of(repo, "name"));
    out->default_branch = copy(branch == NULL ? "main" : branch);
    out->clone_url = clone_url_of(repo);
    if (out->account == NULL || out->name == NULL || out->default_branch == NULL || out->clone_url == NULL ||
        naula_forge_fill_facts(&flavor_of_facts, repo, silence, out) != NAULA_OK) {
        naula_repository_release(out);
        return NAULA_OUT_OF_MEMORY;
    }
    return NAULA_OK;
}

static naula_status forge_describe(void *context, uint32_t *supported, int *anonymous_lookup) {
    (void)context;
    *supported = NAULA_OP_LOOKUP | NAULA_OP_FIND | NAULA_OP_READ_FILE | NAULA_OP_LIST_REPOS | NAULA_OP_READ_METADATA |
                 NAULA_OP_CREATE | NAULA_OP_RENAME | NAULA_OP_TRANSFER | NAULA_OP_ARCHIVE | NAULA_OP_WRITE_METADATA |
                 NAULA_OP_ACCOUNT_ROLE | NAULA_OP_READ_CHECKS | NAULA_OP_RERUN;
    char *no_roles = cli_environment("NAULA_TEST_FORGE_NO_ROLES");
    if (no_roles != NULL) {
        *supported &= ~(uint32_t)NAULA_OP_ACCOUNT_ROLE;
    }
    naula_memory_release(no_roles);
    if (!flag_of(forge, "creates_no_account")) {
        *supported |= NAULA_OP_CREATE_ACCOUNT;
    }
    if (!flag_of(forge, "renames_no_account")) {
        *supported |= NAULA_OP_RENAME_ACCOUNT;
    }
    *anonymous_lookup = 1;
    return NAULA_OK;
}

/** Counts one lookup of a transferred repo, whose answer names the account it left while it still shows that. */
static naula_status show_the_old_account(cJSON *repo, naula_repository *out) {
    uint64_t shown_for = number_of(repo, "old_account_shown_for");
    const char *old_account = text_of(repo, "old_account");
    if (shown_for == 0 || old_account == NULL) {
        return NAULA_OK;
    }
    char *shown = copy(old_account);
    if (shown == NULL ||
        set_member(repo, "old_account_shown_for", cJSON_CreateNumber((double)(shown_for - 1))) != NAULA_OK) {
        naula_memory_release(shown);
        return NAULA_OUT_OF_MEMORY;
    }
    naula_memory_release(out->account);
    out->account = shown;
    return NAULA_OK;
}

static naula_status forge_lookup(void *context, const char *host, uint64_t number, const char *token,
                                 naula_repository *out, naula_refusal *refusal) {
    naula_status budget = take_read("lookup", NULL, number, refusal);
    if (budget != NAULA_OK) {
        return budget;
    }
    (void)context;
    (void)host;
    (void)token;
    naula_status status = NAULA_OK;
    cJSON *repo = (cJSON *)by_number(number, refusal, &status);
    status = repo == NULL ? status : fill(repo, &told_whole, out);
    status = status == NAULA_OK ? show_the_old_account(repo, out) : status;
    return status == NAULA_OK && flag_of(repo, "language_apart") ? hide_language(out) : status;
}

static int find_times_out(const char *account, const char *name) {
    char *named = cli_environment("NAULA_TEST_FIND_TIMES_OUT_FOR");
    size_t length = strlen(account);
    int times_out = named != NULL && strncmp(named, account, length) == 0 && named[length] == '/' &&
                    strcmp(named + length + 1, name) == 0;
    naula_memory_release(named);
    return times_out;
}

static naula_status forge_find(void *context, const char *host, const char *account, const char *name,
                               const char *token, uint64_t *number, naula_refusal *refusal) {
    naula_status budget = take_read("find", account, 0, refusal);
    if (budget != NAULA_OK) {
        return budget;
    }
    if (find_times_out(account, name)) {
        return refuse(refusal, NAULA_TIMED_OUT, "timed_out", "the find too slowly");
    }
    (void)context;
    (void)host;
    (void)token;
    *number = 0;
    const cJSON *repo = NULL;
    cJSON_ArrayForEach(repo, repos_of()) {
        const char *each_account = text_of(repo, "account");
        const char *each_name = text_of(repo, "name");
        if (!flag_of(repo, "gone") && each_account != NULL && each_name != NULL && strcmp(each_account, account) == 0 &&
            strcmp(each_name, name) == 0) {
            if (flag_of(repo, "timed_out")) {
                return refuse(refusal, NAULA_TIMED_OUT, "timed_out", "too slowly");
            }
            *number = number_of(repo, "number");
        }
    }
    return NAULA_OK;
}

/** The file NAULA_TEST_FORGED_FILE gives as `<number>=<path>`, which that repo's host answers in place of its own. */
static char *forged_file(uint64_t number) {
    char *given = cli_environment("NAULA_TEST_FORGED_FILE");
    char *end = NULL;
    int is_this = given != NULL && strtoull(given, &end, 10) == number && *end == '=';
    char *path = is_this ? naula_memory_duplicate_text(end + 1) : NULL;
    naula_memory_release(given);
    return path;
}

/** Refuses what a tree names under `object` but is no file, as GitHub does, and a name nothing has. */
static naula_status refuse_unread_object(const char *folder, const char *object, naula_refusal *refusal) {
    const char *arguments[] = {"rev-parse", "--verify", "--quiet", object, NULL};
    naula_run_result result;
    naula_status status = naula_git_run(folder, arguments, NULL, 0, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    int is_named = result.exit_code == 0;
    naula_run_result_release(&result);
    return is_named ? refuse(refusal, NAULA_REFUSED, "not_a_file", "a folder or a submodule")
                    : refuse(refusal, NAULA_REFUSED, "missing_file_or_ref", "no such file or ref");
}

static naula_status forge_read_file(void *context, const char *host, uint64_t number, const char *ref,
                                    const char *path, const char *token, uint8_t **bytes, size_t *length,
                                    naula_refusal *refusal) {
    naula_status budget = take_read("read_file", path, number, refusal);
    if (budget != NAULA_OK) {
        return budget;
    }
    (void)context;
    (void)host;
    (void)token;
    *bytes = NULL;
    *length = 0;
    naula_status status = NAULA_OK;
    const cJSON *repo = by_number(number, refusal, &status);
    if (repo == NULL) {
        return status;
    }
    if (flag_of(repo, "contents_forbidden")) {
        return refuse(refusal, NAULA_REFUSED, "forbidden_or_rate_limited", "forbidden");
    }
    char *forged = forged_file(number);
    if (forged != NULL) {
        status = cli_read_file(forged, bytes, length, refusal);
        naula_memory_release(forged);
        return status;
    }
    char *object = cli_format("%s:%s", ref == NULL ? "HEAD" : ref, path);
    if (object == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    const char *arguments[] = {"cat-file", "blob", object, NULL};
    naula_run_result result;
    status = naula_git_run(text_of(repo, "path"), arguments, NULL, 0, &result, refusal);
    if (status == NAULA_OK && result.exit_code != 0) {
        naula_run_result_release(&result);
        status = refuse_unread_object(text_of(repo, "path"), object, refusal);
    }
    naula_memory_release(object);
    if (status != NAULA_OK) {
        return status;
    }
    *bytes = (uint8_t *)result.output;
    *length = result.output_length;
    result.output = NULL;
    naula_run_result_release(&result);
    return NAULA_OK;
}

static naula_status forge_unsupported(naula_refusal *refusal) {
    return refuse(refusal, NAULA_REFUSED, "unsupported_operation", "an operation it lacks");
}

static naula_status forge_contains(void *context, const char *host, uint64_t number, const char *ref,
                                   const char *commit, const char *token, int *contained, naula_refusal *refusal) {
    (void)context;
    (void)host;
    (void)number;
    (void)ref;
    (void)commit;
    (void)token;
    *contained = 0;
    return forge_unsupported(refusal);
}

static naula_status forge_commit(void *context, const char *host, uint64_t number, const char *ref, const char *token,
                                 naula_commit *out, naula_refusal *refusal) {
    (void)context;
    (void)host;
    (void)number;
    (void)ref;
    (void)token;
    (void)out;
    return forge_unsupported(refusal);
}

/** The entry a listing gives of `repo`, judged whole or not as a real host's is. */
static naula_status list_one(const cJSON *repo, naula_repository *out) {
    cJSON *entry = cJSON_Duplicate(repo, 1);
    if (entry == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    if (flag_of(repo, "listed_in_part")) {
        cJSON_DeleteItemFromObjectCaseSensitive(entry, "private");
    }
    naula_status status = fill(entry, &naula_forge_silence_of_a_listing, out);
    out->is_whole = status == NAULA_OK && naula_forge_tells_what_a_lookup_does(entry, out);
    cJSON_Delete(entry);
    return status;
}

static naula_status forge_list_repos(void *context, const char *host, const char *account, const char *token,
                                     naula_repository **out, size_t *count, naula_refusal *refusal) {
    naula_status budget = take_read("list_repos", account, 0, refusal);
    if (budget != NAULA_OK) {
        return budget;
    }
    (void)context;
    (void)host;
    *out = NULL;
    *count = 0;
    static unsigned listed;
    char *failing = cli_environment("NAULA_TEST_LIST_FAILS_AT");
    int fails = failing != NULL && ++listed == (unsigned)strtoul(failing, NULL, 10);
    naula_memory_release(failing);
    if (fails) {
        return refuse(refusal, NAULA_TIMED_OUT, "timed_out", "the listing too slowly");
    }
    size_t total = (size_t)cJSON_GetArraySize(repos_of());
    naula_repository *list = naula_memory_allocate((total + 1) * sizeof *list);
    if (list == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    size_t made = 0;
    const cJSON *repo = NULL;
    cJSON_ArrayForEach(repo, repos_of()) {
        const char *each_account = text_of(repo, "account");
        if (flag_of(repo, "gone") || each_account == NULL || !naula_resolver_equals_ignoring_case(each_account, account) ||
            (token == NULL && flag_of(repo, "private"))) {
            continue;
        }
        list[made].size = sizeof list[made];
        if (list_one(repo, &list[made]) != NAULA_OK) {
            naula_repository_list_release(list, made);
            return NAULA_OUT_OF_MEMORY;
        }
        made++;
    }
    *out = list;
    *count = made;
    return NAULA_OK;
}

static naula_status forge_release_index(void *context, const char *host, uint64_t number, const char *tag,
                                        const char *asset, const char *token, naula_release_index *out,
                                        naula_refusal *refusal) {
    (void)context;
    (void)host;
    (void)number;
    (void)tag;
    (void)asset;
    (void)token;
    (void)out;
    return forge_unsupported(refusal);
}

/** Appends one line to the log and writes the whole forge back, so the next run and the test both see the write. */
static naula_status keep(const char *format, ...) {
    char line[512];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(line, sizeof line, format, arguments);
    va_end(arguments);
    cJSON *log = cJSON_GetObjectItemCaseSensitive(forge, "log");
    if (log == NULL) {
        log = cJSON_AddArrayToObject(forge, "log");
    }
    cJSON *entry = cJSON_CreateString(line);
    if (log == NULL || entry == NULL || !cJSON_AddItemToArray(log, entry)) {
        cJSON_Delete(entry);
        return NAULA_OUT_OF_MEMORY;
    }
    char *text = cJSON_PrintUnformatted(forge);
    const char *slash = strrchr(forge_path, '/');
    char *folder = text == NULL || slash == NULL ? NULL : cli_format("%.*s", (int)(slash - forge_path), forge_path);
    unsigned long error = 0;
    naula_status status = folder == NULL ? NAULA_OUT_OF_MEMORY
                                         : disk_file_replace(folder, slash + 1, (const uint8_t *)text, strlen(text),
                                                             DISK_FOR_NAULA_FILE, &error);
    naula_memory_release(folder);
    cJSON_free(text);
    return status;
}

static cJSON *writable(uint64_t number, naula_refusal *refusal, naula_status *status) {
    change_by_hand();
    return (cJSON *)by_number(number, refusal, status);
}

static int name_is_taken(const char *account, const char *name) {
    const cJSON *repo = NULL;
    cJSON_ArrayForEach(repo, repos_of()) {
        const char *each_account = text_of(repo, "account");
        const char *each_name = text_of(repo, "name");
        if (!flag_of(repo, "gone") && each_account != NULL && each_name != NULL && strcmp(each_account, account) == 0 &&
            strcmp(each_name, name) == 0) {
            return 1;
        }
    }
    return 0;
}

static naula_status set_member(cJSON *repo, const char *name, cJSON *made) {
    if (made == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    if (cJSON_GetObjectItemCaseSensitive(repo, name) != NULL) {
        cJSON_ReplaceItemInObjectCaseSensitive(repo, name, made);
    } else if (!cJSON_AddItemToObject(repo, name, made)) {
        cJSON_Delete(made);
        return NAULA_OUT_OF_MEMORY;
    }
    return NAULA_OK;
}

static naula_status make_bare(const char *path, naula_refusal *refusal) {
    const char *initialise[] = {"init", "--quiet", "--bare", path, NULL};
    const char *allow[] = {"config", "uploadpack.allowFilter", "true", NULL};
    naula_run_result result;
    naula_status status = naula_git_run(NULL, initialise, NULL, 0, &result, refusal);
    if (status == NAULA_OK) {
        naula_run_result_release(&result);
        status = naula_git_run(path, allow, NULL, 0, &result, refusal);
    }
    if (status == NAULA_OK) {
        naula_run_result_release(&result);
    }
    return status;
}

/** The caller-sized shape every real provider refuses below, so a caller that never sized its metadata fails here too. */
static int is_sized_metadata(const naula_metadata *metadata) {
    return metadata == NULL || metadata->size >= offsetof(naula_metadata, present) + sizeof metadata->present;
}

/** Private unless the metadata's settings say public, as every provider's `create` sends it. */
static int creates_private(const naula_metadata *metadata) {
    if (metadata == NULL || !(metadata->present & NAULA_METADATA_SETTINGS)) {
        return 1;
    }
    const cJSON *visibility = cJSON_GetObjectItemCaseSensitive(metadata->settings, "visibility");
    return !(cJSON_IsString(visibility) && strcmp(visibility->valuestring, "public") == 0);
}

static naula_status forge_create(void *context, const char *host, const char *account, const char *name,
                                 const naula_metadata *metadata, const char *token, uint64_t *number,
                                 naula_refusal *refusal) {
    (void)context;
    (void)host;
    (void)token;
    *number = 0;
    if (!is_sized_metadata(metadata)) {
        return refuse(refusal, NAULA_REFUSED, "invalid_request", "the metadata's size is below its first shape");
    }
    if (name_is_taken(account, name)) {
        return refuse(refusal, NAULA_REFUSED, "name_taken", "the name is taken");
    }
    uint64_t next = 900;
    const cJSON *each = NULL;
    cJSON_ArrayForEach(each, repos_of()) {
        next = number_of(each, "number") >= next ? number_of(each, "number") + 1 : next;
    }
    const char *slash = strrchr(forge_path, '/');
    char *path = cli_format("%.*s/created-%llu.git", (int)(slash - forge_path), forge_path, (unsigned long long)next);
    if (path == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = make_bare(path, refusal);
    cJSON *repo = status == NAULA_OK ? cJSON_CreateObject() : NULL;
    if (status == NAULA_OK &&
        (repo == NULL || !cJSON_AddItemToArray(cJSON_GetObjectItemCaseSensitive(forge, "repos"), repo) ||
         set_member(repo, "number", cJSON_CreateNumber((double)next)) != NAULA_OK ||
         set_member(repo, "account", cJSON_CreateString(account)) != NAULA_OK ||
         set_member(repo, "name", cJSON_CreateString(name)) != NAULA_OK ||
         set_member(repo, "path", cJSON_CreateString(path)) != NAULA_OK ||
         set_member(repo, "private", cJSON_CreateBool(creates_private(metadata))) != NAULA_OK)) {
        status = NAULA_OUT_OF_MEMORY;
    }
    naula_memory_release(path);
    if (status == NAULA_OK) {
        *number = next;
        status = keep("create %llu %s/%s", (unsigned long long)next, account, name);
    }
    return status;
}

static naula_status forge_rename(void *context, const char *host, uint64_t number, const char *name,
                                 const char *token, naula_refusal *refusal) {
    (void)context;
    (void)host;
    (void)token;
    naula_status status = NAULA_OK;
    cJSON *repo = writable(number, refusal, &status);
    if (repo == NULL) {
        return status;
    }
    if (flag_of(repo, "refuse_rename")) {
        return refuse(refusal, NAULA_REFUSED, "refused_by_validation", "422 for the rename");
    }
    if (strcmp(text_of(repo, "name"), name) != 0 && name_is_taken(text_of(repo, "account"), name)) {
        return refuse(refusal, NAULA_REFUSED, "name_taken", "the name is taken");
    }
    status = set_member(repo, "name", cJSON_CreateString(name));
    return status == NAULA_OK ? keep("rename %llu %s", (unsigned long long)number, name) : status;
}

static naula_status forge_transfer(void *context, const char *host, uint64_t number, const char *account,
                                   const char *token, naula_refusal *refusal) {
    (void)context;
    (void)host;
    (void)token;
    naula_status status = NAULA_OK;
    cJSON *repo = writable(number, refusal, &status);
    if (repo == NULL) {
        return status;
    }
    if (flag_of(repo, "refuse_transfer")) {
        return refuse(refusal, NAULA_REFUSED, "refused_by_validation", "422 for the transfer");
    }
    if (name_is_taken(account, text_of(repo, "name"))) {
        return refuse(refusal, NAULA_REFUSED, "name_taken", "the name is taken");
    }
    status = set_member(repo, "old_account", cJSON_CreateString(text_of(repo, "account")));
    if (status == NAULA_OK) {
        status = set_member(repo, "account", cJSON_CreateString(account));
    }
    return status == NAULA_OK ? keep("transfer %llu %s", (unsigned long long)number, account) : status;
}

static naula_status forge_archive(void *context, const char *host, uint64_t number, const char *token,
                                  naula_refusal *refusal) {
    (void)context;
    (void)host;
    (void)token;
    naula_status status = NAULA_OK;
    cJSON *repo = writable(number, refusal, &status);
    if (repo == NULL) {
        return status;
    }
    status = set_member(repo, "archived", cJSON_CreateTrue());
    return status == NAULA_OK ? keep("archive %llu", (unsigned long long)number) : status;
}

/** Counts one read of the repo's metadata: past `topics_shown_for_reads` of them, when it is set, no topic shows. */
static int topics_hidden_now(cJSON *repo) {
    uint64_t shown_for = number_of(repo, "topics_shown_for_reads");
    uint64_t reads = number_of(repo, "metadata_reads") + 1;
    set_member(repo, "metadata_reads", cJSON_CreateNumber((double)reads));
    return shown_for > 0 && reads > shown_for;
}

static naula_status forge_read_metadata(void *context, const char *host, uint64_t number, const char *token,
                                        naula_metadata *out, naula_refusal *refusal) {
    naula_status budget = take_read("read_metadata", NULL, number, refusal);
    if (budget != NAULA_OK) {
        return budget;
    }
    (void)context;
    (void)host;
    (void)token;
    naula_status status = NAULA_OK;
    cJSON *repo = writable(number, refusal, &status);
    if (repo == NULL) {
        return status;
    }
    naula_shape_clear(out, sizeof *out);
    out->present = NAULA_METADATA_TOPICS;
    const cJSON *topics = topics_hidden_now(repo) ? NULL : cJSON_GetObjectItemCaseSensitive(repo, "topics");
    size_t total = (size_t)cJSON_GetArraySize(topics);
    out->topics = total == 0 ? NULL : naula_memory_allocate(total * sizeof *out->topics);
    if (total > 0 && out->topics == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    const cJSON *topic = NULL;
    cJSON_ArrayForEach(topic, topics) {
        if (cJSON_IsString(topic)) {
            out->topics[out->topic_count] = copy(topic->valuestring);
            if (out->topics[out->topic_count] == NULL) {
                naula_metadata_release(out);
                return NAULA_OUT_OF_MEMORY;
            }
            out->topic_count++;
        }
    }
    return NAULA_OK;
}

/** Writes topics alone, the one member the forge shows, and leaves every other member out of `applied`. */
static naula_status forge_write_metadata(void *context, const char *host, uint64_t number,
                                         const naula_metadata *wanted, const char *token, uint32_t *applied,
                                         naula_refusal *refusal) {
    (void)context;
    (void)host;
    (void)token;
    *applied = 0;
    if (!is_sized_metadata(wanted)) {
        return refuse(refusal, NAULA_REFUSED, "invalid_request", "the metadata's size is below its first shape");
    }
    naula_status status = NAULA_OK;
    cJSON *repo = writable(number, refusal, &status);
    if (repo == NULL || !(wanted->present & NAULA_METADATA_TOPICS)) {
        return status;
    }
    cJSON *topics = cJSON_CreateArray();
    for (size_t index = 0; topics != NULL && index < wanted->topic_count; index++) {
        cJSON *topic = cJSON_CreateString(wanted->topics[index]);
        if (topic == NULL || !cJSON_AddItemToArray(topics, topic)) {
            cJSON_Delete(topic);
            cJSON_Delete(topics);
            topics = NULL;
        }
    }
    status = set_member(repo, "topics", topics);
    if (status == NAULA_OK) {
        *applied = NAULA_METADATA_TOPICS;
        status = keep("topics %llu %zu", (unsigned long long)number, wanted->topic_count);
    }
    return status;
}

static cJSON *account_entry(const char *account) {
    cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, cJSON_GetObjectItemCaseSensitive(forge, "accounts")) {
        const char *name = text_of(entry, "account");
        if (name != NULL && naula_resolver_equals_ignoring_case(name, account)) {
            return entry;
        }
    }
    return NULL;
}

static int account_holds_a_repo(const char *account) {
    const cJSON *repo = NULL;
    cJSON_ArrayForEach(repo, repos_of()) {
        const char *each = text_of(repo, "account");
        if (!flag_of(repo, "gone") && each != NULL && naula_resolver_equals_ignoring_case(each, account)) {
            return 1;
        }
    }
    return 0;
}

/** The role the forge's `accounts` gives the account; one it does not list is owned where it holds a repo, else absent. */
static uint32_t role_held_in(const char *account) {
    const cJSON *entry = account_entry(account);
    const char *role = entry == NULL ? NULL : text_of(entry, "role");
    if (entry == NULL) {
        return account_holds_a_repo(account) ? NAULA_ACCOUNT_OWNER : NAULA_ACCOUNT_ABSENT;
    }
    return role == NULL || strcmp(role, "absent") == 0 ? NAULA_ACCOUNT_ABSENT
           : strcmp(role, "owner") == 0                ? NAULA_ACCOUNT_OWNER
           : strcmp(role, "member") == 0               ? NAULA_ACCOUNT_MEMBER
                                                       : NAULA_ACCOUNT_NONE;
}

/** Answers role_held_in, but nothing without a token, and for a `role` naming how a host fails that failure. */
static naula_status forge_account_role(void *context, const char *host, const char *account, const char *token,
                                       uint32_t *role, naula_refusal *refusal) {
    naula_status budget = take_read("account_role", account, 0, refusal);
    if (budget != NAULA_OK) {
        return budget;
    }
    (void)context;
    (void)host;
    if (token == NULL) {
        return refuse(refusal, NAULA_REFUSED, "token_needed", "that a role needs a token");
    }
    const cJSON *entry = account_entry(account);
    const char *answered = entry == NULL ? NULL : text_of(entry, "role");
    if (answered != NULL && strcmp(answered, "timed_out") == 0) {
        return refuse(refusal, NAULA_TIMED_OUT, answered, "the role too slowly");
    }
    if (answered != NULL && (strcmp(answered, "forbidden") == 0 || strcmp(answered, "rate_limited") == 0)) {
        return refuse(refusal, NAULA_REFUSED, answered, "no role");
    }
    *role = role_held_in(account);
    return NAULA_OK;
}

static naula_status forge_listing_may_hide(void *context, const char *host, const char *token, int *may_hide,
                                           naula_refusal *refusal) {
    (void)context;
    (void)host;
    (void)token;
    note_read("listing_may_hide", NULL, 0);
    char *silent = cli_environment("NAULA_TEST_FORGE_HIDING_SILENT");
    naula_memory_release(silent);
    if (silent != NULL) {
        return refuse(refusal, NAULA_TIMED_OUT, "timed_out", "what the token sees too slowly");
    }
    char *hides = cli_environment("NAULA_TEST_FORGE_TOKEN_HIDES");
    *may_hide = hides != NULL;
    naula_memory_release(hides);
    return NAULA_OK;
}

static naula_status set_account_role(const char *account, const char *role) {
    cJSON *entry = account_entry(account);
    if (entry == NULL) {
        cJSON *accounts = cJSON_GetObjectItemCaseSensitive(forge, "accounts");
        if (accounts == NULL) {
            accounts = cJSON_AddArrayToObject(forge, "accounts");
        }
        entry = cJSON_CreateObject();
        if (accounts == NULL || entry == NULL || cJSON_AddStringToObject(entry, "account", account) == NULL ||
            !cJSON_AddItemToArray(accounts, entry)) {
            return NAULA_OUT_OF_MEMORY;
        }
    }
    return set_member(entry, "role", cJSON_CreateString(role));
}

static naula_status forge_create_account(void *context, const char *host, const char *account, const char *token,
                                         naula_refusal *refusal) {
    (void)context;
    (void)host;
    (void)token;
    if (role_held_in(account) != NAULA_ACCOUNT_ABSENT) {
        return refuse(refusal, NAULA_REFUSED, "name_taken", "the account exists");
    }
    naula_status status = set_account_role(account, "owner");
    return status == NAULA_OK ? keep("create-account %s", account) : status;
}

static naula_status forge_rename_account(void *context, const char *host, const char *account, const char *name,
                                         const char *token, naula_refusal *refusal) {
    (void)context;
    (void)host;
    (void)token;
    if (role_held_in(name) != NAULA_ACCOUNT_ABSENT) {
        return refuse(refusal, NAULA_REFUSED, "name_taken", "the account exists");
    }
    cJSON *repo = NULL;
    naula_status status = NAULA_OK;
    cJSON_ArrayForEach(repo, cJSON_GetObjectItemCaseSensitive(forge, "repos")) {
        const char *each = text_of(repo, "account");
        if (status == NAULA_OK && each != NULL && naula_resolver_equals_ignoring_case(each, account)) {
            status = set_member(repo, "account", cJSON_CreateString(name));
        }
    }
    if (status == NAULA_OK) {
        status = set_account_role(account, "absent");
    }
    if (status == NAULA_OK) {
        status = set_account_role(name, "owner");
    }
    return status == NAULA_OK ? keep("rename-account %s %s", account, name) : status;
}

/** The checks `repo` gives a commit, under its whole id or else under `*`: one list for each read; NULL for none. */
static const cJSON *checks_for(const cJSON *repo, const char *commit) {
    const cJSON *checks = cJSON_GetObjectItemCaseSensitive(repo, "checks");
    const cJSON *own = cJSON_GetObjectItemCaseSensitive(checks, commit);
    return own != NULL ? own : cJSON_GetObjectItemCaseSensitive(checks, "*");
}

static FILE *open_checks_log(const char *mode) {
    char *path = cli_format("%s.checks", forge_path);
    FILE *file = path == NULL ? NULL : fopen(path, mode);
    naula_memory_release(path);
    return file;
}

static unsigned times_noted(const char *line) {
    char each[256];
    unsigned times = 0;
    FILE *file = open_checks_log("rb");
    while (file != NULL && fgets(each, sizeof each, file) != NULL) {
        each[strcspn(each, "\n")] = '\0';
        times += strcmp(each, line) == 0;
    }
    if (file != NULL) {
        fclose(file);
    }
    return times;
}

static naula_status note(const char *line, naula_refusal *refusal) {
    FILE *file = open_checks_log("ab");
    if (file == NULL) {
        return refuse(refusal, NAULA_REFUSED, "test-forge-unwritable", "no place for the checks it has answered");
    }
    int written = fprintf(file, "%s\n", line) > 0;
    return fclose(file) == 0 && written
               ? NAULA_OK
               : refuse(refusal, NAULA_REFUSED, "test-forge-unwritable", "no place for the checks it has answered");
}

static int state_of_word(const char *word, naula_check_state *state) {
    static const char *const words[] = {"running", "passed", "failed", "skipped", "unclaimed"};
    for (size_t index = 0; word != NULL && index < sizeof words / sizeof words[0]; index++) {
        if (strcmp(words[index], word) == 0) {
            *state = (naula_check_state)index;
            return 1;
        }
    }
    return 0;
}

/** A check's `number`, or one made of where its commit stands in `checks` and where it stands in its list. */
static uint64_t check_number(const cJSON *repo, const cJSON *answers, const cJSON *described, size_t index) {
    if (cJSON_GetObjectItemCaseSensitive(described, "number") != NULL) {
        return number_of(described, "number");
    }
    uint64_t key = 1;
    const cJSON *each = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(repo, "checks"), 0);
    for (; each != NULL && each != answers; each = each->next) {
        key++;
    }
    return key * 1000 + index + 1;
}

static naula_status add_described(const cJSON *repo, const cJSON *answers, const cJSON *described, unsigned attempt,
                                  forge_check_list *list, naula_refusal *refusal) {
    const char *event = text_of(described, "event");
    naula_check check;
    memset(&check, 0, sizeof check);
    check.workflow = (char *)text_of(described, "workflow");
    check.branch = (char *)text_of(described, "branch");
    check.is_push = event != NULL && strcmp(event, "push") == 0;
    check.attempt = attempt;
    if (cJSON_GetObjectItemCaseSensitive(described, "attempt") != NULL) {
        check.attempt = (unsigned)number_of(described, "attempt");
    }
    if (check.workflow == NULL || event == NULL || !state_of_word(text_of(described, "state"), &check.state)) {
        return refuse(refusal, NAULA_MALFORMED, "malformed_answer", "a check with no workflow, event or known state");
    }
    check.number = check_number(repo, answers, described, list->count);
    const char *url = text_of(described, "url");
    check.url = url != NULL ? copy(url)
                            : cli_format("https://forge.example/%llu/checks/%llu",
                                         (unsigned long long)number_of(repo, "number"), (unsigned long long)check.number);
    naula_status status = check.url == NULL ? NAULA_OUT_OF_MEMORY : naula_forge_add_check(list, &check);
    naula_memory_release(check.url);
    return status;
}

/** What a host that is down or has enough of the caller answers in place of its checks; NAULA_OK where it answers them. */
static naula_status refuse_by_word(const cJSON *answer, naula_refusal *refusal) {
    char reset[CLI_TIME_SIZE];
    time_t next = time(NULL) + SPENT_SECONDS;
    if (!cJSON_IsString(answer)) {
        return NAULA_OK;
    }
    if (strcmp(answer->valuestring, "silent") == 0) {
        return refuse(refusal, NAULA_TIMED_OUT, "timed_out", "the checks too slowly");
    }
    strftime(reset, sizeof reset, "%Y-%m-%dT%H:%M:%SZ", gmtime(&next));
    naula_refuse(refusal, "rate_limited", "wait for the host's rate limit to reset, then try again",
                 "the test forge's request budget is spent; it resets at %s", reset);
    return NAULA_REFUSED;
}

static naula_status forge_read_checks(void *context, const char *host, uint64_t number, const char *commit,
                                      const char *token, naula_check **out, size_t *count, naula_refusal *refusal) {
    (void)context;
    (void)host;
    (void)token;
    *out = NULL;
    *count = 0;
    naula_status status = take_read("read_checks", commit, number, refusal);
    const cJSON *repo = status == NAULA_OK ? by_number(number, refusal, &status) : NULL;
    if (repo == NULL) {
        return status;
    }
    if (!naula_forge_is_whole_commit(commit)) {
        return refuse(refusal, NAULA_REFUSED, "invalid_request", "that the commit is no whole id");
    }
    if (flag_of(repo, "checks_forbidden")) {
        return refuse(refusal, NAULA_REFUSED, "forbidden", "that the token may not read checks");
    }
    const cJSON *answers = checks_for(repo, commit);
    int last = cJSON_GetArraySize(answers) - 1;
    if (last < 0) {
        return NAULA_OK;
    }
    char read[160];
    char rerun[160];
    snprintf(read, sizeof read, "read %llu %s", (unsigned long long)number, commit);
    snprintf(rerun, sizeof rerun, "rerun %llu %s", (unsigned long long)number, answers->string);
    unsigned reruns = times_noted(rerun);
    unsigned position = times_noted(read) + reruns;
    const cJSON *answer = cJSON_GetArrayItem(answers, position < (unsigned)last ? (int)position : last);
    forge_check_list list = {NULL, 0, 0};
    status = note(read, refusal);
    if (status == NAULA_OK) {
        status = refuse_by_word(answer, refusal);
    }
    const cJSON *described = NULL;
    cJSON_ArrayForEach(described, answer) {
        if (status == NAULA_OK) {
            status = add_described(repo, answers, described, reruns + 1, &list, refusal);
        }
    }
    return naula_forge_hand_over_checks(status, &list, out, count);
}

/** The answers of the commit that hold the check `wanted`, or NULL. */
static const cJSON *answers_holding(const cJSON *repo, uint64_t wanted) {
    const cJSON *answers = NULL;
    cJSON_ArrayForEach(answers, cJSON_GetObjectItemCaseSensitive(repo, "checks")) {
        const cJSON *answer = NULL;
        cJSON_ArrayForEach(answer, answers) {
            const cJSON *described = NULL;
            size_t index = 0;
            cJSON_ArrayForEach(described, answer) {
                if (check_number(repo, answers, described, index++) == wanted) {
                    return answers;
                }
            }
        }
    }
    return NULL;
}

static naula_status forge_rerun(void *context, const char *host, uint64_t number, uint64_t check, const char *token,
                                naula_refusal *refusal) {
    (void)context;
    (void)host;
    (void)token;
    naula_status status = NAULA_OK;
    const cJSON *repo = by_number(number, refusal, &status);
    if (repo == NULL) {
        return status;
    }
    if (flag_of(repo, "refuse_rerun")) {
        return refuse(refusal, NAULA_REFUSED, "forbidden", "that the token may not run a job again");
    }
    const cJSON *answers = check == 0 ? NULL : answers_holding(repo, check);
    if (answers == NULL) {
        return refuse(refusal, NAULA_REFUSED, "not_permitted", "no such check");
    }
    char rerun[160];
    snprintf(rerun, sizeof rerun, "rerun %llu %s", (unsigned long long)number, answers->string);
    status = note(rerun, refusal);
    return status == NAULA_OK ? keep("rerun %llu %llu", (unsigned long long)number, (unsigned long long)check) : status;
}

static naula_status forge_mark_commit(void *context, const char *host, uint64_t number, const char *commit,
                                      const char *check, const char *token, naula_refusal *refusal) {
    (void)context;
    (void)host;
    (void)token;
    naula_status status = NAULA_OK;
    const cJSON *repo = by_number(number, refusal, &status);
    if (repo == NULL) {
        return status;
    }
    if (flag_of(repo, "refuse_rerun")) {
        return refuse(refusal, NAULA_REFUSED, "forbidden", "that the token may not mark a commit");
    }
    return keep("mark %llu %s %s", (unsigned long long)number, commit, check);
}

static naula_status forge_complete_facts(void *context, const char *host, const char *token,
                                         naula_repository *repository, naula_refusal *refusal) {
    (void)context;
    (void)host;
    (void)token;
    naula_status status = take_read("complete_facts", NULL, repository->number, refusal);
    const cJSON *repo = status == NAULA_OK ? by_number(repository->number, refusal, &status) : NULL;
    if (repo == NULL) {
        return status;
    }
    if (flag_of(repo, "completion_forbidden")) {
        return refuse(refusal, NAULA_REFUSED, "forbidden", "that the token may not read it by name");
    }
    naula_repository told = naula_repository_fresh();
    status = naula_forge_fill_facts(&flavor_of_facts, repo, &told_whole, &told);
    if (status == NAULA_OK) {
        status = naula_repository_take_facts(repository, &told, naula_repository_unread(repository));
    }
    naula_repository_release(&told);
    return status;
}

static const naula_provider forge_provider = {
    sizeof(naula_provider), "forge",          NULL,           forge_describe,      forge_lookup,
    forge_find,             forge_read_file,  forge_contains, forge_commit,  forge_list_repos,
    forge_release_index,    forge_create,     forge_rename,   forge_transfer,      forge_archive,
    forge_read_metadata,    forge_write_metadata, forge_account_role, forge_create_account, forge_rename_account,
    forge_read_checks,      forge_rerun,      forge_listing_may_hide, NULL, forge_complete_facts, NULL, NULL, NULL, NULL,
    forge_mark_commit,
};

void cli_test_forge_read_again(void) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    cJSON *read = NULL;
    const char *reason = NULL;
    naula_refusal ignored = cli_fresh_refusal();
    if (forge_path != NULL && cli_read_file(forge_path, &bytes, &length, &ignored) == NAULA_OK &&
        naula_json_parse(bytes, length, &read, &reason) == NAULA_OK) {
        cJSON_Delete(forge);
        forge = read;
    }
    naula_memory_release(bytes);
}

naula_status cli_test_forge_register(naula_providers *providers, naula_refusal *refusal) {
    char *path = cli_environment("NAULA_TEST_FORGE");
    if (path == NULL) {
        return NAULA_OK;
    }
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_status status = forge != NULL ? NAULA_OK : cli_read_file(path, &bytes, &length, refusal);
    if (forge_path == NULL) {
        forge_path = path;
    } else {
        naula_memory_release(path);
    }
    if (status == NAULA_OK && forge == NULL) {
        const char *reason = NULL;
        status = naula_json_parse(bytes, length, &forge, &reason);
        if (status != NAULA_OK) {
            naula_refuse(refusal, "test-forge-invalid", "write NAULA_TEST_FORGE as JSON", "%s",
                         reason == NULL ? "not JSON" : reason);
        }
    }
    naula_memory_release(bytes);
    naula_provider registered = forge_provider;
    char *without_checks = cli_environment("NAULA_TEST_FORGE_WITHOUT_CHECKS");
    if (without_checks != NULL) {
        registered.size = (uint32_t)offsetof(naula_provider, read_checks);
    }
    naula_memory_release(without_checks);
    if (status == NAULA_OK) {
        status = naula_providers_register(providers, &registered, refusal);
    }
    char *quiet = cli_environment("NAULA_TEST_FORGE_QUIET");
    if (status == NAULA_OK && quiet != NULL) {
        registered.word = "quiet";
        registered.size = (uint32_t)offsetof(naula_provider, read_checks);
        status = naula_providers_register(providers, &registered, refusal);
    }
    naula_memory_release(quiet);
    return status;
}


int cli_test_forge_repo_for_url(const char *url, char **account, char **name) {
    *account = NULL;
    *name = NULL;
    const cJSON *repo = NULL;
    cJSON_ArrayForEach(repo, repos_of()) {
        char *clone_url = clone_url_of(repo);
        char *address = address_of(repo);
        int same = ((clone_url != NULL && strcmp(clone_url, url) == 0) ||
                    (address != NULL && strcmp(address, url) == 0)) &&
                   !flag_of(repo, "gone");
        naula_memory_release(address);
        naula_memory_release(clone_url);
        if (same) {
            *account = copy(text_of(repo, "account"));
            *name = copy(text_of(repo, "name"));
            return *account != NULL && *name != NULL;
        }
    }
    return 0;
}

const char *cli_test_forge_token(void) {
    const char *token = getenv("NAULA_TEST_FORGE_TOKEN");
    return token == NULL || token[0] == '\0' ? NULL : token;
}
