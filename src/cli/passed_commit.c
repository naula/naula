#include "passed_commit.h"

#include <string.h>

#include "naula/memory.h"

/** A home that may say whether a commit passed, with its own development branch; `status` is why it cannot, if so. */
typedef struct judge {
    const naula_place *home;
    const char *branch;
    int is_public;
    naula_status status;
    naula_refusal refusal;
} judge;

typedef struct judges {
    judge *items;
    size_t count;
} judges;

/**
 * What the homes say of one commit together. `url` is the check the verdict hangs on, and `failed_at` the first one that
 * failed, or its home where the host gives it no address. Each is NULL for none, and an address of a home its host does
 * not call public counts as none, since it holds the repo's name.
 */
typedef struct answer {
    commit_verdict verdict;
    char *url;
    char *failed_at;
} answer;

naula_status passed_commit_host_tells(const cli_context *context, const naula_place *home, int *tells,
                                      naula_refusal *refusal) {
    const naula_provider *provider = naula_providers_find(context->providers, home->provider, refusal);
    uint32_t supported = 0;
    int anonymous = 0;
    *tells = 0;
    if (provider == NULL) {
        return NAULA_REFUSED;
    }
    if (!naula_provider_offers_checks(provider)) {
        return NAULA_OK;
    }
    naula_status status = provider->describe(provider->context, &supported, &anonymous);
    *tells = status == NAULA_OK && (supported & NAULA_OP_READ_CHECKS) != 0;
    return status;
}

naula_status passed_commit_branch(const cli_context *context, const naula_resolution *resolution, size_t home,
                                  const char **branch, naula_refusal *refusal) {
    const naula_history *history = cli_history_reader(context->history);
    const char *fallback = resolution->repositories[home].default_branch;
    naula_commit tip;
    memset(&tip, 0, sizeof tip);
    tip.size = sizeof tip;
    *branch = "development";
    naula_status status = history->commit(history->context, &resolution->homes[home], *branch, &tip, refusal);
    if (status == NAULA_REFUSED && strcmp(refusal->code, "missing_commit_or_ref") == 0 && fallback != NULL) {
        *branch = fallback;
        return NAULA_OK;
    }
    return status;
}

/** Whether custody could not hear the home, which may then know more of a commit. One that is gone knows nothing. */
static int is_unheard(const naula_verdict *verdict) {
    return strcmp(verdict->code, "home-unheard") == 0 || verdict->spent ||
           (verdict->hidden && strcmp(verdict->code, "dead-skipped") != 0);
}

/** Adds the homes custody could not hear as judges that cannot be read, but those whose host offers no checks. */
static naula_status add_unheard_judges(const cli_context *context, const naula_resolution *resolution, judges *found) {
    for (size_t index = 0; index < resolution->verdict_count; index++) {
        const naula_verdict *verdict = &resolution->verdicts[index];
        judge *each = &found->items[found->count];
        naula_refusal ignored = cli_fresh_refusal();
        char told[CLI_TOLD_SIZE];
        int tells = 0;
        if (verdict->home.kind != NAULA_HOME_PROVIDER || !is_unheard(verdict)) {
            continue;
        }
        naula_status status = passed_commit_host_tells(context, &verdict->home, &tells, &ignored);
        if (status == NAULA_OUT_OF_MEMORY) {
            return status;
        }
        if (status == NAULA_OK && !tells) {
            continue;
        }
        each->home = &verdict->home;
        each->branch = NULL;
        each->is_public = verdict->visibility == NAULA_VISIBILITY_PUBLIC;
        each->status = NAULA_UNREACHABLE;
        each->refusal = cli_fresh_refusal();
        naula_refuse(&each->refusal, verdict->spent ? "rate_limited" : verdict->hidden ? "forbidden" : "home-unheard",
                     "give a token that reaches the repository", "%s", cli_verdict_told(verdict, told));
        found->count++;
    }
    return NAULA_OK;
}

/** Every home that serves the true tip or was not heard, but those whose host offers no checks. */
static naula_status find_judges(const cli_context *context, const naula_resolution *resolution, judges *found) {
    found->count = 0;
    found->items =
        naula_memory_allocate((resolution->home_count + resolution->verdict_count + 1) * sizeof *found->items);
    if (found->items == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (size_t index = 0; index < resolution->home_count; index++) {
        judge *each = &found->items[found->count];
        int tells = 0;
        if (resolution->repositories[index].clone_url == NULL || !cli_serves_true_tip(resolution, index)) {
            continue;
        }
        each->home = &resolution->homes[index];
        each->branch = NULL;
        each->is_public = resolution->repositories[index].visibility == NAULA_VISIBILITY_PUBLIC;
        each->refusal = cli_fresh_refusal();
        each->status = passed_commit_host_tells(context, each->home, &tells, &each->refusal);
        if (each->status == NAULA_OK && tells) {
            each->status = passed_commit_branch(context, resolution, index, &each->branch, &each->refusal);
        }
        if (each->status == NAULA_OUT_OF_MEMORY) {
            return each->status;
        }
        found->count += each->status != NAULA_OK || tells ? 1 : 0;
    }
    return add_unheard_judges(context, resolution, found);
}

static void release_answer(answer *given) {
    naula_memory_release(given->url);
    naula_memory_release(given->failed_at);
    memset(given, 0, sizeof *given);
}

static int wants_a_credential(const naula_refusal *refusal) {
    return refusal->fix != NULL &&
           (strcmp(refusal->code, "forbidden") == 0 || strcmp(refusal->code, "token_needed") == 0 ||
            strcmp(refusal->code, "forbidden_or_rate_limited") == 0);
}

static naula_status refuse_unread(const char *commit, const judge *silent, naula_refusal *refusal) {
    char *place = naula_place_text(silent->home);
    if (place == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    int is_credential = wants_a_credential(&silent->refusal);
    naula_refuse(refusal, silent->refusal.code, silent->refusal.fix,
                 "whether %.12s passed CI could not be read: %.80s: %.250s%s%s", commit, place, silent->refusal.detail,
                 is_credential ? "; " : "", is_credential ? silent->refusal.fix : "");
    naula_memory_release(place);
    return silent->status;
}

/** Takes over `url`, and keeps of two answers the one that weighs more, with a failed one's address beside a pass. */
static naula_status weigh_answer(answer *standing, const naula_place *home, commit_verdict said, char *url) {
    if (said == COMMIT_FAILED && standing->failed_at == NULL) {
        standing->failed_at = url == NULL ? naula_place_text(home) : naula_memory_duplicate_text(url);
        if (standing->failed_at == NULL) {
            naula_memory_release(url);
            return NAULA_OUT_OF_MEMORY;
        }
    }
    if (commit_verdict_outweighs(said, standing->verdict)) {
        naula_memory_release(standing->url);
        standing->url = url;
        standing->verdict = said;
    } else {
        naula_memory_release(url);
    }
    return NAULA_OK;
}

/** Asks every home: one that says passed is enough, else the gravest verdict stands, once all of them were heard. */
static naula_status ask(cli_context *context, judges *asked, const char *commit, answer *given, naula_refusal *refusal) {
    const judge *silent = NULL;
    naula_status status = NAULA_OK;
    memset(given, 0, sizeof *given);
    given->verdict = COMMIT_WITHOUT_CI;
    for (size_t index = 0; status == NAULA_OK && index < asked->count; index++) {
        judge *each = &asked->items[index];
        commit_verdict said = COMMIT_UNREAD;
        char *url = NULL;
        if (each->status == NAULA_OK) {
            each->status = commit_verdict_read(context, each->home, commit, each->branch, &said, &url, &each->refusal);
        }
        if (!each->is_public) {
            naula_memory_release(url);
            url = NULL;
        }
        if (each->status == NAULA_OK) {
            status = weigh_answer(given, each->home, said, url);
        } else if (each->status == NAULA_OUT_OF_MEMORY) {
            status = each->status;
        } else {
            silent = silent == NULL ? each : silent;
        }
    }
    if (status == NAULA_OK && given->verdict != COMMIT_PASSED && silent != NULL) {
        status = refuse_unread(commit, silent, refusal);
    }
    if (status != NAULA_OK) {
        release_answer(given);
    }
    return status;
}

/** Whether the tip, without CI itself, may be taken: not where the pin had CI, as then nothing says that it works. */
static naula_status may_go_without(cli_context *context, judges *asked, const char *pinned, int *may,
                                   naula_refusal *refusal) {
    answer given;
    naula_status status = ask(context, asked, pinned, &given, refusal);
    *may = status == NAULA_OK && given.verdict == COMMIT_WITHOUT_CI;
    release_answer(&given);
    return status;
}

static void take(passed_commit *found, const char *commit, size_t count, answer *given) {
    memcpy(found->id, commit, sizeof found->id);
    found->count = count;
    found->failed_at = given->failed_at;
    given->failed_at = NULL;
}

static naula_status walk(cli_context *context, judges *asked, char (*line)[65], size_t count, const char *pinned,
                         passed_commit *found, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    found->is_cut = count > PASSED_COMMIT_LIMIT;
    size_t looked_at = found->is_cut ? PASSED_COMMIT_LIMIT : count;
    for (size_t index = 0; status == NAULA_OK && found->id[0] == '\0' && index < looked_at; index++) {
        answer given;
        status = ask(context, asked, line[index], &given, refusal);
        int is_taken = status == NAULA_OK && given.verdict == COMMIT_PASSED;
        if (status == NAULA_OK && index == 0) {
            found->newest = given.verdict;
            found->newest_url = given.url;
            given.url = NULL;
        }
        if (status == NAULA_OK && index == 0 && given.verdict == COMMIT_WITHOUT_CI) {
            status = may_go_without(context, asked, pinned, &is_taken, refusal);
        }
        if (is_taken) {
            take(found, line[index], count - index, &given);
        } else {
            found->not_passed++;
        }
        release_answer(&given);
    }
    return status;
}

naula_status passed_commit_find(cli_context *context, const naula_resolution *resolution, size_t serving,
                                const char *pinned, passed_commit *found, naula_refusal *refusal) {
    judges asked = {NULL, 0};
    char(*line)[65] = NULL;
    size_t count = 0;
    memset(found, 0, sizeof *found);
    naula_status status = cli_history_line(context->history, &resolution->homes[serving], pinned, resolution->true_tip,
                                           &line, &count, refusal);
    if (status == NAULA_OK) {
        status = find_judges(context, resolution, &asked);
    }
    if (status == NAULA_OK && asked.count == 0) {
        found->is_unheard_of = 1;
        found->count = count;
        memcpy(found->id, resolution->true_tip, sizeof found->id);
    } else if (status == NAULA_OK) {
        status = walk(context, &asked, line, count, pinned, found, refusal);
    }
    naula_memory_release(line);
    naula_memory_release(asked.items);
    if (status != NAULA_OK) {
        passed_commit_release(found);
    }
    return status;
}

char *passed_commit_reason(const passed_commit *found) {
    static const char *const words[] = {
        [COMMIT_UNREAD] = "not read",
        [COMMIT_PASSED] = "passed",
        [COMMIT_RUNNING] = "running",
        [COMMIT_FAILED] = "failed",
        [COMMIT_UNCLAIMED] = "no machine took a job",
        [COMMIT_UNTESTED] = "untested",
        [COMMIT_WITHOUT_CI] = "no CI any more, while the commit pinned now had one",
    };
    int has_url = found->newest_url != NULL && (found->newest == COMMIT_FAILED || found->newest == COMMIT_UNCLAIMED);
    return cli_format("%s%s%s", words[found->newest], has_url ? " " : "", has_url ? found->newest_url : "");
}

void passed_commit_release(passed_commit *found) {
    naula_memory_release(found->newest_url);
    naula_memory_release(found->failed_at);
    memset(found, 0, sizeof *found);
}
