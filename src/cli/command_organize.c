#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "folder_lists.h"
#include "layout_internal.h"
#include "naula/memory.h"
#include "sync_ask.h"
#include "sync_folders.h"

static const char NO_LINK[] = "naula keeps its checkout and no link leads there";
static const char SEVERAL_LINKS[] = "several links lead to it";
static const char OUTSIDE_ITS_ORG[] = "it does not lie in the folder of its org";
static const char NO_FOLDER[] = "a rule can name no folder like that";
static const char AMONG_ARCHIVED[] = "it is live and lies among the archived";

/** Where a repo lies: `folder` below that of its org, as a rule writes it, or NULL and `why` it has none. */
typedef struct found_place {
    const sync_repo *repo;
    sync_subject *subject;
    char *folder;
    const char *why;
} found_place;

typedef struct found_places {
    found_place *items;
    size_t count;
} found_places;

static void release_places(found_places *places) {
    for (size_t index = 0; places->items != NULL && index < places->count; index++) {
        naula_memory_release(places->items[index].folder);
    }
    naula_memory_release(places->items);
}

/** The link to the checkout, one naula made before any other; NULL and `why` where there is none or more than one. */
static const char *only_link_to(const naula_layout_links *links, const char *checkout, const char **why) {
    const char *found[2] = {NULL, NULL};
    size_t counts[2] = {0, 0};
    for (size_t index = 0; index < links->count; index++) {
        const naula_layout_link *link = &links->links[index];
        if (layout_path_equal(link->target, checkout)) {
            int is_ours = link->made_by_naula != 0;
            found[is_ours] = link->path;
            counts[is_ours]++;
        }
    }
    int is_ours = counts[1] > 0;
    if (counts[is_ours] == 1) {
        return found[is_ours];
    }
    *why = counts[is_ours] == 0 ? NO_LINK : SEVERAL_LINKS;
    return NULL;
}

/** Where a person finds the repo: its link where naula keeps the checkout, else the checkout itself. */
static const char *visible_path(const sync_model *model, const naula_layout_repo *repo, const char **why) {
    return sync_is_checkout_of(repo->current_path, &repo->id) ? only_link_to(&model->links, repo->current_path, why)
                                                               : repo->current_path;
}

static int is_org_folder(const found_places *places, const char *path) {
    for (size_t index = 0; index < places->count; index++) {
        const char *folder = places->items[index].subject->org_shown;
        if (folder != NULL && layout_path_equal(folder, path)) {
            return 1;
        }
    }
    return 0;
}

/** Whether every folder from that of the org down to `path` is one the layout would make for a link. */
static int is_folder_of_links(const found_places *places, const char *org_folder, char *path) {
    int fits = 1;
    size_t start = strlen(org_folder) + 1;
    while (fits && strlen(path) >= start) {
        char *slash = strrchr(path, '/');
        fits = slash != NULL && layout_is_folder_of_links(slash + 1) && !is_org_folder(places, path);
        if (slash != NULL) {
            *slash = '\0';
        }
    }
    return fits;
}

static int is_below_archive(const char *folder) {
    size_t length = strcspn(folder, "/");
    return length == strlen("archive") && strncmp(folder, "archive", length) == 0;
}

/** @implNote A root that was never laid out holds its clones in plain folders, an org's called by its name. */
static naula_status find_folder(const found_places *places, const char *path, found_place *found) {
    const sync_subject *subject = found->subject;
    const char *org_folder =
        layout_path_strictly_encloses(subject->org_folder, path) && !layout_path_strictly_encloses(subject->org_shown, path)
            ? subject->org_folder
            : subject->org_shown;
    if (!layout_path_strictly_encloses(org_folder, path)) {
        found->why = OUTSIDE_ITS_ORG;
        return NAULA_OK;
    }
    size_t length = (size_t)(strrchr(path, '/') - path);
    if (length <= strlen(org_folder)) {
        found->folder = naula_memory_duplicate_text(".");
        return found->folder == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    char *parent = cli_format("%.*s", (int)length, path);
    char *folder = parent == NULL ? NULL : naula_memory_duplicate_text(parent + strlen(org_folder) + 1);
    if (folder != NULL && !is_folder_of_links(places, org_folder, parent)) {
        found->why = is_below_archive(folder) ? AMONG_ARCHIVED : NO_FOLDER;
    }
    found->folder = folder;
    naula_memory_release(parent);
    return folder == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status find_place(const sync_model *model, const found_places *places, found_place *found) {
    const naula_layout_repo *repo = &found->repo->layout;
    if (repo->left_code != NULL) {
        found->why = repo->left_why == NULL ? repo->left_code : repo->left_why;
        return NAULA_OK;
    }
    if (found->subject->org == NULL || repo->current_path == NULL) {
        return NAULA_OK;
    }
    const char *path = visible_path(model, repo, &found->why);
    return path == NULL ? NAULA_OK : find_folder(places, path, found);
}

static int shares_folder(const found_place *left, const found_place *right) {
    return left->folder != NULL && right->folder != NULL && strcmp(left->folder, ".") != 0 &&
           strcmp(left->folder, right->folder) == 0 &&
           layout_path_equal(left->subject->org_folder, right->subject->org_folder);
}

/** A folder where more archived than live repos lie is one for the archived, whatever it is called. */
static void mark_among_archived(found_places *places) {
    for (size_t index = 0; index < places->count; index++) {
        found_place *found = &places->items[index];
        size_t archived = 0;
        size_t live = 0;
        for (size_t other = 0; other < places->count; other++) {
            if (shares_folder(found, &places->items[other])) {
                archived += places->items[other].repo->layout.archived != 0;
                live += places->items[other].repo->layout.archived == 0;
            }
        }
        if (archived > live) {
            found->why = AMONG_ARCHIVED;
        }
    }
}

static int by_folder_and_name(const void *left, const void *right) {
    const found_place *first = left;
    const found_place *second = right;
    int order = strcmp(first->folder == NULL ? "" : first->folder, second->folder == NULL ? "" : second->folder);
    return order != 0 ? order : strcmp(first->subject->name, second->subject->name);
}

static naula_status find_places(const sync_model *model, sync_subject *subjects, found_places *places) {
    places->items = naula_memory_allocate((model->repo_count + 1) * sizeof *places->items);
    if (places->items == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (size_t index = 0; index < model->repo_count; index++) {
        found_place found = {&model->repos[index], &subjects[index], NULL, NULL};
        places->items[places->count++] = found;
    }
    naula_status status = NAULA_OK;
    for (size_t index = 0; status == NAULA_OK && index < places->count; index++) {
        status = find_place(model, places, &places->items[index]);
    }
    if (status == NAULA_OK) {
        mark_among_archived(places);
        qsort(places->items, places->count, sizeof *places->items, by_folder_and_name);
    }
    return status;
}

static void say_not_listed(const found_place *found, const char *why) {
    const char *org = sync_subject_org(found->subject);
    cli_print_plain_lines_format(stdout, "not listed %s%s%s: %s\n", org, org[0] == '\0' ? "" : "/", found->subject->name,
                                 why);
}

static naula_status list_place(cli_context *context, sync_request *request, const found_place *found) {
    folder_answer answer;
    naula_status status = sync_ask_rules(context, request, FOLDER_PLACE, found->subject, &answer);
    folder_entry entry = {found->subject->id, found->subject->name, found->folder, found->subject->facts,
                          found->subject->fact_count};
    folder_outcome outcome = FOLDER_KEPT;
    if (status == NAULA_OK) {
        status = folder_lists_put(&request->root_file, &entry, &outcome);
    }
    if (status == NAULA_OK && outcome == FOLDER_LISTED) {
        cli_print_plain_lines_format(stdout, "list %s/%s in %s\n", sync_subject_org(found->subject),
                                     found->subject->name,
                                     strcmp(found->folder, ".") == 0 ? "the folder of its org" : found->folder);
        request->changes++;
    }
    if (status == NAULA_OK && outcome == FOLDER_UNREAD) {
        char why[128];
        snprintf(why, sizeof why, "rule %zu asks for its %s, which its host did not tell", answer.rule + 1,
                 answer.unread);
        say_not_listed(found, why);
    }
    return status;
}

static naula_status list_places(cli_context *context, sync_request *request, sync_model *model, naula_refusal *refusal) {
    sync_subject *subjects = NULL;
    found_places places = {NULL, 0};
    naula_status status = sync_subjects_gather(request, model, &subjects, refusal);
    if (status == NAULA_OK) {
        status = find_places(model, subjects, &places);
    }
    for (size_t index = 0; status == NAULA_OK && index < places.count; index++) {
        const found_place *found = &places.items[index];
        if (found->repo->layout.archived) {
            continue;
        }
        if (found->why != NULL) {
            say_not_listed(found, found->why);
        } else if (found->folder != NULL) {
            status = list_place(context, request, found);
        }
    }
    release_places(&places);
    sync_subjects_release(subjects, model->repo_count);
    return status;
}

static naula_status write_lists(const cli_arguments *arguments, const sync_request *request, naula_refusal *refusal) {
    if (request->changes == 0) {
        cli_print_plain_lines(stdout, "nothing to list: the rules put every other repo where it lies\n");
        return NAULA_OK;
    }
    if (arguments->dry_run) {
        return NAULA_OK;
    }
    naula_status status = sync_confirm(arguments, request, refusal);
    if (status == NAULA_OK) {
        status = naula_root_file_write(request->root, &request->root_file, refusal);
    }
    if (status == NAULA_OK) {
        cli_print_plain_lines_format(stdout, "wrote %zu repo%s into the folders of %s/.naula.json\n", request->changes,
                                     request->changes == 1 ? "" : "s", request->root);
    }
    return status;
}

/** The root's lock is held from the reading to the writing, so the rules shown are the rules written. */
static naula_status organize(const cli_arguments *arguments, cli_context *context, sync_request *request,
                             naula_refusal *refusal) {
    naula_status status = arguments->dry_run ? NAULA_OK : naula_root_hold(request->root, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    request->root_held = !arguments->dry_run;
    request->dry_run = 1;
    request->look = list_places;
    status = sync_run(context, request, refusal);
    if (status == NAULA_OK) {
        status = write_lists(arguments, request, refusal);
    }
    if (request->root_held) {
        naula_root_unhold();
    }
    return status;
}

int cli_command_organize(int count, char **values) {
    cli_arguments arguments;
    if (!cli_parse_arguments("organize", count, values, CLI_ALLOW_ROOT | CLI_ALLOW_DRY_RUN | CLI_ALLOW_YES, 0, 0,
                             &arguments)) {
        return CLI_USAGE;
    }
    cli_context context;
    sync_request request;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = sync_can_ask(&arguments, &refusal);
    if (status == NAULA_OK) {
        status = sync_open_root(&arguments, &context, &request, &refusal);
    }
    if (status != NAULA_OK) {
        return cli_refused(status, &refusal);
    }
    status = organize(&arguments, &context, &request, &refusal);
    sync_request_release(&request);
    cli_context_close(&context);
    return status == NAULA_OK ? CLI_DONE : cli_refused(status, &refusal);
}
