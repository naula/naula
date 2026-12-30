#include "sync_decide.h"

#include <stdio.h>
#include <string.h>

#include "decide_run.h"
#include "disk.h"
#include "download/sha256.h"
#include "layout_internal.h"
#include "naula/memory.h"
#include "repo_facts.h"
#include "repository_internal.h"

#define SCRIPT_FOLDER ".naula"

/** One of the root's lists: which answers it takes, and where a candidate wants and keeps them. */
typedef enum decision { DECISION_CATEGORY = 0, DECISION_DOWNLOAD = 1, DECISION_COUNT = 2 } decision;

static const char *const decision_names[DECISION_COUNT] = {"category", "download"};

typedef struct decision_script {
    const naula_decision_script *stated;
    uint8_t *bytes;
    size_t length;
} decision_script;

typedef struct decision_list {
    decision_script *scripts;
    size_t count;
} decision_list;

/** One repo to ask about. `facts` point into `told`, the model and the declaration of the org. */
typedef struct candidate {
    sync_repo *repo;
    const naula_org_declaration *org;
    char id[80];
    char *place;
    char *label;
    sync_facts told;
    decide_fact facts[CLI_FACT_COUNT];
    size_t fact_count;
    int is_open[DECISION_COUNT];
    char *category;
    int not_downloaded;
} candidate;

typedef struct candidates {
    candidate *items;
    size_t count;
} candidates;

void sync_answers_release(sync_answers *answers) {
    for (size_t index = 0; index < answers->count; index++) {
        naula_memory_release(answers->items[index].id);
        naula_memory_release(answers->items[index].place);
        naula_memory_release(answers->items[index].category);
    }
    naula_memory_release(answers->items);
    memset(answers, 0, sizeof *answers);
}

static void release_lists(decision_list lists[DECISION_COUNT]) {
    for (size_t kind = 0; kind < DECISION_COUNT; kind++) {
        for (size_t index = 0; index < lists[kind].count; index++) {
            naula_memory_release(lists[kind].scripts[index].bytes);
        }
        naula_memory_release(lists[kind].scripts);
    }
}

static void release_candidate(candidate *asked) {
    naula_memory_release(asked->place);
    naula_memory_release(asked->label);
    naula_memory_release(asked->category);
    sync_facts_release(&asked->told);
}

static void release_candidates(candidates *all) {
    for (size_t index = 0; index < all->count; index++) {
        release_candidate(&all->items[index]);
    }
    naula_memory_release(all->items);
}

static naula_status check_sum(const decision_script *script, const char *path, naula_refusal *refusal) {
    download_sha256 hash;
    char hex[DOWNLOAD_SHA256_HEX_SIZE];
    download_sha256_start(&hash);
    download_sha256_add(&hash, script->bytes, script->length);
    download_sha256_hex(&hash, hex);
    if (strcmp(hex, script->stated->sha256) == 0) {
        return NAULA_OK;
    }
    naula_refuse(refusal, "script-changed",
                 "read the script, and only if it should run as it is now, write this sha256 in .naula.json; nothing was "
                 "changed",
                 "%s has the sha256 %s and .naula.json states %s", path, hex, script->stated->sha256);
    return NAULA_REFUSED;
}

static naula_status read_script(const char *root, decision_script *script, naula_refusal *refusal) {
    char *path = cli_format("%s/" SCRIPT_FOLDER "/%s.lua", root, script->stated->script);
    if (path == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    unsigned long error = 0;
    naula_status status = disk_file_read(path, &script->bytes, &script->length, &error);
    if (status == NAULA_NOT_FOUND) {
        naula_refuse(refusal, "script-missing", "put the script back, or take it out of the decisions in .naula.json",
                     "there is no %s, which the decisions of this root name", path);
        status = NAULA_REFUSED;
    } else if (status == NAULA_REFUSED) {
        char why[256];
        disk_error_text(error, why, sizeof why);
        naula_refuse(refusal, "script-unreadable", "make it a regular file naula can read", "cannot read %s: %s", path, why);
    } else if (status == NAULA_OK) {
        status = check_sum(script, path, refusal);
    }
    naula_memory_release(path);
    return status;
}

static naula_status read_list(const char *root, const naula_decision_script *stated, size_t count, decision_list *list,
                              naula_refusal *refusal) {
    list->scripts = count == 0 ? NULL : naula_memory_allocate(count * sizeof *list->scripts);
    if (count > 0 && list->scripts == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        decision_script *script = &list->scripts[list->count++];
        memset(script, 0, sizeof *script);
        script->stated = &stated[index];
        status = read_script(root, script, refusal);
    }
    return status;
}

static naula_status read_lists(const sync_request *request, decision_list lists[DECISION_COUNT], naula_refusal *refusal) {
    const naula_root_file *file = &request->root_file;
    naula_status status =
        read_list(request->root, file->category, file->category_count, &lists[DECISION_CATEGORY], refusal);
    return status == NAULA_OK
               ? read_list(request->root, file->download, file->download_count, &lists[DECISION_DOWNLOAD], refusal)
               : status;
}

static naula_status take_answer(candidate *asked, decision kind, const char *script, decide_answer *answer,
                                naula_refusal *refusal) {
    int is_text = answer->kind == DECIDE_TEXT;
    if (answer->kind == DECIDE_NOTHING) {
        return NAULA_OK;
    }
    if (is_text != (kind == DECISION_CATEGORY)) {
        naula_refuse(refusal, "script-answer-invalid",
                     "correct the script or take it out of the decisions; nothing was changed",
                     "the script %s answered %s about %s, and %s", script, is_text ? "a text" : "true or false",
                     asked->label,
                     kind == DECISION_CATEGORY ? "a category is a text" : "whether to download is true or false");
        return NAULA_REFUSED;
    }
    asked->is_open[kind] = 0;
    if (is_text) {
        asked->category = answer->text;
        answer->text = NULL;
    } else {
        asked->not_downloaded = answer->kind == DECIDE_NO;
    }
    return NAULA_OK;
}

/** Runs one script over every repo still open, `open` and `subjects` holding room for all of them. */
static naula_status ask_script(const decision_script *script, decision kind, candidates *all, candidate **open,
                               decide_subject *subjects, naula_refusal *refusal) {
    size_t count = 0;
    for (size_t index = 0; index < all->count; index++) {
        candidate *asked = &all->items[index];
        if (asked->is_open[kind]) {
            decide_subject subject = {asked->label, asked->facts, asked->fact_count};
            subjects[count] = subject;
            open[count++] = asked;
        }
    }
    decide_answer *answers = NULL;
    const naula_decision_script *stated = script->stated;
    naula_status status = decide_run(stated->script, script->bytes, script->length, stated->settings, subjects, count,
                                     &answers, refusal);
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        status = take_answer(open[index], kind, stated->script, &answers[index], refusal);
    }
    decide_answers_release(answers, answers == NULL ? 0 : count);
    return status;
}

static naula_status ask_all(const decision_list lists[DECISION_COUNT], candidates *all, naula_refusal *refusal) {
    if (all->count == 0) {
        return NAULA_OK;
    }
    candidate **open = naula_memory_allocate(all->count * sizeof *open);
    decide_subject *subjects = naula_memory_allocate(all->count * sizeof *subjects);
    naula_status status = open == NULL || subjects == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    for (int kind = 0; kind < DECISION_COUNT; kind++) {
        for (size_t index = 0; status == NAULA_OK && index < lists[kind].count; index++) {
            status = ask_script(&lists[kind].scripts[index], (decision)kind, all, open, subjects, refusal);
        }
    }
    naula_memory_release(subjects);
    naula_memory_release(open);
    return status;
}

/** Says what the scripts are told of the candidate, whose facts are already in `told`. */
static naula_status describe(candidate *asked, const char *name) {
    asked->label = cli_format("%s/%s", asked->org->name == NULL ? "" : asked->org->name, name);
    cli_fact_source source = {name,
                              asked->id,
                              asked->org->name,
                              asked->org->project_names,
                              asked->org->project_count,
                              asked->told.home,
                              &asked->told.repository};
    asked->fact_count = cli_repo_facts(&source, asked->facts);
    return asked->label == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/** The answer for this repo at this place, else the only one for its id, whose place a host may just have changed. */
static const sync_answer *answer_for(const sync_answers *answers, const char *id, const char *place) {
    const sync_answer *only = NULL;
    size_t count = 0;
    for (size_t index = 0; index < answers->count; index++) {
        const sync_answer *answer = &answers->items[index];
        if (strcmp(answer->id, id) != 0) {
            continue;
        }
        if (strcmp(answer->place, place) == 0) {
            return answer;
        }
        only = answer;
        count++;
    }
    return count == 1 ? only : NULL;
}

static naula_status keep_answer(sync_answers *answers, const candidate *asked) {
    sync_answer *grown = naula_memory_reallocate(answers->items, (answers->count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    answers->items = grown;
    sync_answer *kept = &grown[answers->count++];
    kept->id = naula_memory_duplicate_text(asked->id);
    kept->place = naula_memory_duplicate_text(asked->place);
    kept->category = asked->category == NULL ? NULL : naula_memory_duplicate_text(asked->category);
    kept->not_downloaded = asked->not_downloaded;
    int is_whole = kept->id != NULL && kept->place != NULL && (asked->category == NULL || kept->category != NULL);
    return is_whole ? NAULA_OK : NAULA_OUT_OF_MEMORY;
}

/** `category` is copied into the repo, which the layout then reads it from. */
static naula_status give(sync_repo *repo, const char *category, int not_downloaded) {
    naula_memory_release(repo->category);
    repo->category = category == NULL ? NULL : naula_memory_duplicate_text(category);
    repo->layout.category = repo->category;
    repo->layout.not_downloaded = not_downloaded;
    return category != NULL && repo->category == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static int is_named(const sync_request *request, const char *id) {
    return request->clone != NULL && request->clone->id != NULL && strcmp(request->clone->id, id) == 0;
}

static void open_decisions(const sync_request *request, const layout_holding *holding, candidate *asked) {
    const naula_layout_repo *repo = &asked->repo->layout;
    const naula_root_file *file = &request->root_file;
    asked->is_open[DECISION_CATEGORY] = file->category_count > 0 && !repo->archived;
    asked->is_open[DECISION_DOWNLOAD] = file->download_count > 0 && repo->current_path == NULL &&
                                        !holding->serves_the_org && !is_named(request, asked->id);
}

/** Adds the repo to those to ask about, unless nothing is left to ask or the preview was answered for it. */
static naula_status add_candidate(cli_context *context, const sync_request *request, const sync_model *model,
                                  sync_repo *repo, const layout_holding *holding, candidates *all) {
    candidate *asked = &all->items[all->count];
    memset(asked, 0, sizeof *asked);
    asked->told.repository = naula_repository_fresh();
    if (holding->org == NULL || repo->layout.id.kind != NAULA_ID_GIT) {
        return NAULA_OK;
    }
    asked->repo = repo;
    asked->org = holding->org;
    snprintf(asked->id, sizeof asked->id, "git:%s", repo->layout.id.commit);
    open_decisions(request, holding, asked);
    if (!asked->is_open[DECISION_CATEGORY] && !asked->is_open[DECISION_DOWNLOAD]) {
        return NAULA_OK;
    }
    asked->place = repo->place.kind == 0 ? naula_memory_duplicate_text("") : naula_place_text(&repo->place);
    all->count++;
    if (asked->place == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    const sync_answer *known = answer_for(&request->answers, asked->id, asked->place);
    if (known != NULL) {
        naula_status status = give(repo, asked->is_open[DECISION_CATEGORY] ? known->category : NULL,
                                   asked->is_open[DECISION_DOWNLOAD] && known->not_downloaded);
        release_candidate(asked);
        all->count--;
        return status;
    }
    naula_status status = sync_facts_of(model, repo, &asked->told);
    if (status == NAULA_OK) {
        status = sync_complete_facts(context, &asked->told);
    }
    return status == NAULA_OK ? describe(asked, repo->layout.name) : status;
}

static naula_status gather_candidates(cli_context *context, const sync_request *request, sync_model *model,
                                      candidates *all, naula_refusal *refusal) {
    naula_layout_input input;
    layout_holding *holdings = naula_memory_allocate(model->repo_count * sizeof *holdings);
    all->items = naula_memory_allocate(model->repo_count * sizeof *all->items);
    naula_status status = holdings == NULL || all->items == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    if (status == NAULA_OK) {
        status = sync_input(request, model, &input);
    }
    if (status == NAULA_OK) {
        status = layout_holdings_of(&input, holdings, refusal);
    }
    for (size_t index = 0; status == NAULA_OK && index < model->repo_count; index++) {
        status = add_candidate(context, request, model, &model->repos[index], &holdings[index], all);
    }
    naula_memory_release(holdings);
    return status;
}

int sync_has_scripts(const sync_request *request) {
    return request->root_file.category_count + request->root_file.download_count > 0;
}

naula_status sync_decide(cli_context *context, sync_request *request, sync_model *model, naula_refusal *refusal) {
    if (!sync_has_scripts(request) || model->repo_count == 0) {
        return NAULA_OK;
    }
    decision_list lists[DECISION_COUNT];
    candidates all = {NULL, 0};
    memset(lists, 0, sizeof lists);
    naula_status status = read_lists(request, lists, refusal);
    if (status == NAULA_OK) {
        status = gather_candidates(context, request, model, &all, refusal);
    }
    if (status == NAULA_OK) {
        status = ask_all(lists, &all, refusal);
    }
    for (size_t index = 0; status == NAULA_OK && index < all.count; index++) {
        const candidate *asked = &all.items[index];
        status = give(asked->repo, asked->category, asked->not_downloaded);
        if (status == NAULA_OK) {
            status = keep_answer(&request->answers, asked);
        }
    }
    release_candidates(&all);
    release_lists(lists);
    return status;
}

naula_status sync_decide_new(sync_request *request, const sync_new_repo *repo, naula_refusal *refusal) {
    decision_list lists[DECISION_COUNT];
    candidate asked;
    memset(lists, 0, sizeof lists);
    memset(&asked, 0, sizeof asked);
    asked.told.repository = naula_repository_fresh();
    asked.told.home = repo->home;
    asked.org = repo->org;
    asked.is_open[DECISION_CATEGORY] = 1;
    snprintf(asked.id, sizeof asked.id, "%s", repo->id);
    naula_status status = read_lists(request, lists, refusal);
    if (status == NAULA_OK) {
        asked.place = naula_memory_duplicate_text("");
        status = asked.place == NULL ? NAULA_OUT_OF_MEMORY : naula_repository_copy(repo->repository, &asked.told.repository);
    }
    if (status == NAULA_OK) {
        status = describe(&asked, repo->name);
    }
    candidates all = {&asked, 1};
    if (status == NAULA_OK) {
        status = ask_all(lists, &all, refusal);
    }
    if (status == NAULA_OK && request->root_file.category_count > 0) {
        status = keep_answer(&request->answers, &asked);
    }
    release_candidate(&asked);
    release_lists(lists);
    return status;
}
