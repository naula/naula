#include "passed_commit.h"

#include <string.h>

#include "naula/memory.h"

/** A home that may say whether a commit passed, with its own development branch; `status` is why it cannot, if so. */
typedef struct judge {
    const naula_place *home;
    const char *branch;
    naula_status status;
    naula_refusal refusal;
} judge;

typedef struct judges {
    judge *items;
    size_t count;
} judges;

/** How much a verdict says against the commit, in commit_verdict's order; one that says passed ends the question. */
static const int gravity[] = {0, 3, 5, 4, 2, 1};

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

/** The branch the resolver read the home's tip from: `development`, or the default branch only where there is none. */
static naula_status find_branch(const cli_context *context, const naula_resolution *resolution, size_t home,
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

/** Every home that serves the true tip, but those whose host offers no checks. */
static naula_status find_judges(const cli_context *context, const naula_resolution *resolution, judges *found) {
    found->count = 0;
    found->items = naula_memory_allocate((resolution->home_count + 1) * sizeof *found->items);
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
        each->refusal = cli_fresh_refusal();
        each->status = passed_commit_host_tells(context, each->home, &tells, &each->refusal);
        if (each->status == NAULA_OK && tells) {
            each->status = find_branch(context, resolution, index, &each->branch, &each->refusal);
        }
        if (each->status == NAULA_OUT_OF_MEMORY) {
            return each->status;
        }
        found->count += each->status != NAULA_OK || tells ? 1 : 0;
    }
    return NAULA_OK;
}

static naula_status refuse_unread(const char *commit, const judge *silent, naula_refusal *refusal) {
    naula_refuse(refusal, silent->refusal.code, silent->refusal.fix, "whether %.12s passed CI could not be read: %.400s",
                 commit, silent->refusal.detail);
    return silent->status;
}

/** Asks the homes in turn until one says passed; else the gravest verdict stands, once every home was heard. */
static naula_status ask(cli_context *context, judges *asked, const char *commit, commit_verdict *verdict, char **url,
                        naula_refusal *refusal) {
    const judge *silent = NULL;
    *verdict = COMMIT_WITHOUT_CI;
    *url = NULL;
    for (size_t index = 0; *verdict != COMMIT_PASSED && index < asked->count; index++) {
        judge *each = &asked->items[index];
        commit_verdict said = COMMIT_UNTESTED;
        char *said_url = NULL;
        if (each->status == NAULA_OK) {
            each->status =
                commit_verdict_read(context, each->home, commit, each->branch, &said, &said_url, &each->refusal);
        }
        if (each->status == NAULA_OUT_OF_MEMORY) {
            naula_memory_release(*url);
            *url = NULL;
            return each->status;
        }
        if (each->status != NAULA_OK) {
            silent = silent == NULL ? each : silent;
        } else if (said == COMMIT_PASSED || gravity[said] > gravity[*verdict]) {
            naula_memory_release(*url);
            *url = said_url;
            *verdict = said;
        } else {
            naula_memory_release(said_url);
        }
    }
    if (*verdict == COMMIT_PASSED || silent == NULL) {
        return NAULA_OK;
    }
    naula_memory_release(*url);
    *url = NULL;
    return refuse_unread(commit, silent, refusal);
}

/** Whether the tip, without CI itself, may be taken: not where the pin had CI, as then nothing says that it works. */
static naula_status may_go_without(cli_context *context, judges *asked, const char *pinned, int *may,
                                   naula_refusal *refusal) {
    commit_verdict verdict = COMMIT_UNTESTED;
    char *url = NULL;
    naula_status status = ask(context, asked, pinned, &verdict, &url, refusal);
    naula_memory_release(url);
    *may = status == NAULA_OK && verdict == COMMIT_WITHOUT_CI;
    return status;
}

static naula_status walk(cli_context *context, judges *asked, char (*line)[65], size_t count, const char *pinned,
                         passed_commit *found, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    found->is_cut = count > PASSED_COMMIT_LIMIT;
    size_t looked_at = found->is_cut ? PASSED_COMMIT_LIMIT : count;
    for (size_t index = 0; status == NAULA_OK && found->id[0] == '\0' && index < looked_at; index++) {
        commit_verdict verdict = COMMIT_UNTESTED;
        char *url = NULL;
        status = ask(context, asked, line[index], &verdict, &url, refusal);
        int is_taken = status == NAULA_OK && verdict == COMMIT_PASSED;
        if (index == 0) {
            found->newest = verdict;
            found->newest_url = url;
        } else {
            naula_memory_release(url);
        }
        if (status == NAULA_OK && index == 0 && verdict == COMMIT_WITHOUT_CI) {
            status = may_go_without(context, asked, pinned, &is_taken, refusal);
        }
        if (is_taken) {
            memcpy(found->id, line[index], sizeof found->id);
            found->count = count - index;
        } else {
            found->not_passed++;
        }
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
    static const char *const words[] = {"passed", "running", "failed", "no machine took a job", "untested",
                                        "no CI any more, while the commit pinned now had one"};
    int has_url = found->newest_url != NULL && (found->newest == COMMIT_FAILED || found->newest == COMMIT_UNCLAIMED);
    return cli_format("%s%s%s", words[found->newest], has_url ? " " : "", has_url ? found->newest_url : "");
}

void passed_commit_release(passed_commit *found) {
    naula_memory_release(found->newest_url);
    memset(found, 0, sizeof *found);
}
