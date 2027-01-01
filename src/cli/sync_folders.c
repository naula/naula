#include "sync_folders.h"

#include <stdio.h>
#include <string.h>

#include "layout_internal.h"
#include "naula/memory.h"
#include "repository_internal.h"

static const folder_answer NOT_ASKED = {FOLDER_NO_RULE, NULL};

void sync_subjects_release(sync_subject *subjects, size_t count) {
    for (size_t index = 0; subjects != NULL && index < count; index++) {
        sync_facts_release(&subjects[index].told);
        naula_memory_release(subjects[index].org_folder);
        naula_memory_release(subjects[index].org_shown);
    }
    naula_memory_release(subjects);
}

static void read_facts(sync_subject *subject) {
    cli_fact_source source = {subject->name,
                              subject->id,
                              subject->org->name,
                              subject->org->project_names,
                              subject->org->project_count,
                              subject->told.home,
                              &subject->told.repository};
    subject->fact_count = cli_repo_facts(&source, subject->facts);
}

static naula_status describe(const sync_model *model, const sync_repo *repo, const layout_holding *holding,
                             sync_subject *subject) {
    subject->org_folder = holding->folder;
    subject->org_shown = holding->shown;
    subject->name = repo->layout.name;
    if (repo->layout.id.kind != NAULA_ID_GIT) {
        return NAULA_OK;
    }
    snprintf(subject->id, sizeof subject->id, "git:%s", repo->layout.id.commit);
    if (holding->org == NULL) {
        return NAULA_OK;
    }
    subject->serves_the_org = holding->serves_the_org;
    naula_status status = sync_facts_of(model, repo, &subject->told);
    if (status == NAULA_OK) {
        subject->org = holding->org;
        read_facts(subject);
    }
    return status;
}

static sync_subject *allocate_subjects(size_t count) {
    sync_subject *subjects = naula_memory_allocate((count + 1) * sizeof *subjects);
    for (size_t index = 0; subjects != NULL && index < count; index++) {
        memset(&subjects[index], 0, sizeof subjects[index]);
        subjects[index].told.repository = naula_repository_fresh();
    }
    return subjects;
}

naula_status sync_subjects_gather(const sync_request *request, sync_model *model, sync_subject **subjects,
                                  naula_refusal *refusal) {
    naula_layout_input input;
    layout_holding *holdings = naula_memory_allocate((model->repo_count + 1) * sizeof *holdings);
    sync_subject *all = allocate_subjects(model->repo_count);
    naula_status status = holdings == NULL || all == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    if (status == NAULA_OK) {
        status = sync_input(request, model, &input);
    }
    if (status == NAULA_OK) {
        status = layout_holdings_of(&input, holdings, refusal);
    }
    int is_held = status == NAULA_OK;
    for (size_t index = 0; is_held && index < model->repo_count; index++) {
        naula_status described = describe(model, &model->repos[index], &holdings[index], &all[index]);
        status = status == NAULA_OK ? described : status;
    }
    naula_memory_release(holdings);
    if (status != NAULA_OK) {
        sync_subjects_release(all, model->repo_count);
        all = NULL;
    }
    *subjects = all;
    return status;
}

const char *sync_subject_org(const sync_subject *subject) {
    return subject->org == NULL || subject->org->name == NULL ? "" : subject->org->name;
}

static folder_answer ask(const sync_request *request, folder_question question, const sync_subject *subject) {
    const naula_root_file *file = &request->root_file;
    return folder_rules_ask(file->folders, file->folder_count, question, subject->facts, subject->fact_count);
}

naula_status sync_ask_rules(cli_context *context, const sync_request *request, folder_question question,
                            sync_subject *subject, folder_answer *answer) {
    *answer = ask(request, question, subject);
    if (answer->unread == NULL) {
        return NAULA_OK;
    }
    naula_status status = sync_complete_facts(context, &subject->told);
    if (status == NAULA_OK) {
        read_facts(subject);
        *answer = ask(request, question, subject);
    }
    return status;
}

const char *sync_folder_of(const sync_request *request, const folder_answer *answer) {
    const char *folder = answer->rule == FOLDER_NO_RULE ? NULL : request->root_file.folders[answer->rule].folder;
    return folder == NULL || strcmp(folder, ".") == 0 ? NULL : folder;
}

static int is_named(const sync_request *request, const char *id) {
    return request->clone != NULL && request->clone->id != NULL && strcmp(request->clone->id, id) == 0;
}

static naula_status leave_unread(sync_repo *repo, const folder_answer *stopped) {
    return sync_leave(repo, "facts-unread",
                      cli_format("rule %zu of folders in .naula.json asks for its %s, which its host did not tell, so it "
                                 "stays as it is",
                                 stopped->rule + 1, stopped->unread));
}

static naula_status give(const sync_request *request, sync_repo *repo, const folder_answer *folder,
                         const folder_answer *download) {
    if (folder->unread != NULL || download->unread != NULL) {
        return leave_unread(repo, folder->unread != NULL ? folder : download);
    }
    repo->layout.category = sync_folder_of(request, folder);
    repo->layout.not_downloaded =
        download->rule != FOLDER_NO_RULE && request->root_file.folders[download->rule].download == NAULA_RULE_NO;
    return NAULA_OK;
}

static naula_status place_repo(cli_context *context, const sync_request *request, sync_repo *repo,
                               sync_subject *subject) {
    folder_answer folder = NOT_ASKED;
    folder_answer download = NOT_ASKED;
    naula_status status = NAULA_OK;
    if (!repo->layout.archived) {
        status = sync_ask_rules(context, request, FOLDER_PLACE, subject, &folder);
    }
    if (status == NAULA_OK && repo->layout.current_path == NULL && !subject->serves_the_org &&
        !is_named(request, subject->id)) {
        status = sync_ask_rules(context, request, FOLDER_DOWNLOAD, subject, &download);
    }
    return status == NAULA_OK ? give(request, repo, &folder, &download) : status;
}

naula_status sync_place_by_rules(cli_context *context, const sync_request *request, sync_model *model,
                                 naula_refusal *refusal) {
    if (request->root_file.folder_count == 0) {
        return NAULA_OK;
    }
    sync_subject *subjects = NULL;
    naula_status status = sync_subjects_gather(request, model, &subjects, refusal);
    for (size_t index = 0; status == NAULA_OK && index < model->repo_count; index++) {
        if (subjects[index].org != NULL && model->repos[index].layout.left_code == NULL) {
            status = place_repo(context, request, &model->repos[index], &subjects[index]);
        }
    }
    sync_subjects_release(subjects, model->repo_count);
    return status;
}
