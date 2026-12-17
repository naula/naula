#include "chain_report.h"

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "naula/memory.h"

#define SHORT_COMMIT 7

/** What an end is called, for a person and for a program, in chain_end's order. */
static const char *const end_words[] = {"",           "landed",      "current",    "failed",
                                        "unanswered", "not reached", "would fail", "left out"};
static const char *const end_keys[] = {"",           "landed",      "current",    "failed",
                                       "unanswered", "not_reached", "would_fail", "left_out"};
static const char *const event_names[] = {"prepared", "taken_up", "waiting", "rerun",   "silent",
                                          "refused",  "again",    "landed",  "current", "stopped",
                                          "left_out"};

void chain_report_flush(chain_report *report) {
    if (fflush(stdout) != 0 || ferror(stdout)) {
        report->is_closed = 1;
    }
}

static const char *text_of(const char *text) {
    return text == NULL ? "" : text;
}

/** What is said of the event for a person, NULL when memory ran out. */
static char *word_event(const chain_landing *landing, chain_event event, const char *reason, const char *url) {
    const chain_update *update = &landing->update;
    const char *why = text_of(reason);
    const char *link = text_of(url);
    const char *before_link = url == NULL ? "" : ": ";
    switch (event) {
        case CHAIN_EVENT_PREPARED:
            return cli_format("prepared %.*s on %s: %s", SHORT_COMMIT, update->commit, update->branch, link);
        case CHAIN_EVENT_TAKEN_UP:
            return cli_format("took up %.*s, which is there already, on %s: %s", SHORT_COMMIT, update->commit,
                              update->branch, link);
        case CHAIN_EVENT_WAITING:
            return cli_format("waits for the CI of %.*s", SHORT_COMMIT, landing->commit);
        case CHAIN_EVENT_RERUN:
            return cli_format("runs again, as %s%s%s", why, before_link, link);
        case CHAIN_EVENT_SILENT:
            return cli_format("no answer, so it is asked again until its time is over: %s", why);
        case CHAIN_EVENT_REFUSED:
            return cli_format("the %s was not taken: %s", landing->is_waiting ? "landing" : "push of its update", why);
        case CHAIN_EVENT_AGAIN:
            return cli_format("is started on again, as %s", why);
        case CHAIN_EVENT_LANDED:
            return cli_format("landed, %s %.*s to %.*s", update->working_branch, SHORT_COMMIT, update->start, SHORT_COMMIT,
                              landing->commit);
        case CHAIN_EVENT_CURRENT:
            return cli_format("holds every pin already at %.*s", SHORT_COMMIT, landing->commit);
        case CHAIN_EVENT_LEFT_OUT:
            return cli_format("left out: %s%s%s", why, before_link, link);
        default:
            return cli_format("stopped, %s: %s%s%s", end_words[landing->end], why, before_link, link);
    }
}

/** Adds the text, or nothing for one that is not there. */
static int add_text(cJSON *object, const char *name, const char *text) {
    return text == NULL || text[0] == '\0' || cJSON_AddStringToObject(object, name, text) != NULL;
}

static int add_repo(cJSON *object, const chain_repo *repo) {
    int has_id = naula_id_is_valid(repo->id, strlen(repo->id));
    return add_text(object, "id", has_id ? repo->id : NULL) && add_text(object, "name", repo->name) &&
           add_text(object, "home", repo->home);
}

static int add_commits(cJSON *object, const chain_landing *landing) {
    const chain_update *update = &landing->update;
    return add_text(object, "working_branch", update->working_branch) &&
           add_text(object, "from", landing->end == CHAIN_END_LANDED ? update->start : NULL) &&
           add_text(object, "commit", landing->commit) && add_text(object, "branch", update->branch) &&
           add_text(object, "branch_url", update->branch_url);
}

static cJSON *open_event(const char *name) {
    char now[CLI_TIME_SIZE];
    cJSON *object = cJSON_CreateObject();
    cli_write_time(now);
    if (object != NULL && add_text(object, "event", name) && add_text(object, "time", now)) {
        return object;
    }
    cJSON_Delete(object);
    return NULL;
}

/** Prints the object on a line of its own, unless it `is_made` in part, and releases it. */
static naula_status print_object(cJSON *object, int is_made) {
    char *line = is_made ? cJSON_PrintUnformatted(object) : NULL;
    cJSON_Delete(object);
    if (line == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    cli_print_json_line(stdout, line);
    cJSON_free(line);
    return NAULA_OK;
}

static naula_status print_event_json(const chain_report *report, size_t repo, chain_event event, const char *reason,
                                     const char *url) {
    const chain_landing *landing = &report->landings[repo];
    cJSON *object = open_event(event_names[event]);
    int is_made = object != NULL && add_repo(object, &report->chain->repos[repo]) && add_commits(object, landing) &&
                  add_text(object, "end", event >= CHAIN_EVENT_STOPPED ? end_keys[landing->end] : NULL) &&
                  add_text(object, "reason", reason) && add_text(object, "url", url);
    return print_object(object, is_made);
}

static naula_status print_event_text(const chain_report *report, size_t repo, chain_event event, const char *reason,
                                     const char *url) {
    char now[CLI_TIME_SIZE];
    char *words = word_event(&report->landings[repo], event, reason, url);
    if (words == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    cli_write_time(now);
    cli_print_plain_format(stdout, "%s  %s  %s", now, report->chain->repos[repo].name, words);
    putchar('\n');
    naula_memory_release(words);
    return NAULA_OK;
}

naula_status chain_report_event(chain_report *report, size_t repo, chain_event event, const char *reason, const char *url) {
    if (report->is_closed) {
        return NAULA_OK;
    }
    naula_status status = report->as_json ? print_event_json(report, repo, event, reason, url)
                                          : print_event_text(report, repo, event, reason, url);
    chain_report_flush(report);
    return status;
}

/** What a workflow of the working branch alone says of a landed commit. */
static const char *const run_words[] = {
    [COMMIT_UNREAD] = "could not be read there",
    [COMMIT_PASSED] = "passed there",
    [COMMIT_RUNNING] = "still runs there",
    [COMMIT_FAILED] = "failed there",
    [COMMIT_UNCLAIMED] = "found no machine there",
    [COMMIT_UNTESTED] = "has no run there yet",
    [COMMIT_WITHOUT_CI] = "has no run there yet",
};
static const char *const verdict_keys[] = {
    [COMMIT_UNREAD] = "unread",
    [COMMIT_PASSED] = "passed",
    [COMMIT_RUNNING] = "running",
    [COMMIT_FAILED] = "failed",
    [COMMIT_UNCLAIMED] = "unclaimed",
    [COMMIT_UNTESTED] = "untested",
    [COMMIT_WITHOUT_CI] = "without_ci",
};

/** What was heard of the workflow at `index`, an unread answer where nobody came to ask. */
static const workflow_answer *later_run(const chain_landing *landing, size_t index) {
    static const workflow_answer unread = {COMMIT_UNREAD, NULL};
    return landing->later_runs == NULL ? &unread : &landing->later_runs[index];
}

static void print_later_runs(const chain_repo *repo, const chain_landing *landing) {
    for (size_t index = 0; landing->end == CHAIN_END_LANDED && index < repo->later_count; index++) {
        const workflow_answer *answer = later_run(landing, index);
        cli_print_plain_format(stdout, "    %s %s%s%s", repo->later[index], run_words[answer->verdict],
                               answer->url == NULL ? "" : ": ", text_of(answer->url));
        putchar('\n');
    }
}

/** What is to say of a landed commit's runs on the working branch, NULL where they passed or there are none to wait for. */
static const char *word_later(const chain_landing *landing) {
    switch (landing->later.verdict) {
        case COMMIT_UNREAD:
            return "what its CI says there could not be read";
        case COMMIT_PASSED:
        case COMMIT_WITHOUT_CI:
            return NULL;
        case COMMIT_FAILED:
            return "its CI failed there";
        case COMMIT_RUNNING:
            return "its CI still goes on there";
        case COMMIT_UNCLAIMED:
            return "no machine took a job of its CI there";
        default:
            return "its CI has not answered there yet";
    }
}

static char *word_landed(const chain_landing *landing) {
    const chain_update *update = &landing->update;
    const char *later = word_later(landing);
    const char *url = later == NULL ? NULL : landing->later.url;
    return cli_format("%s %.*s to %.*s%s%s%s%s", update->working_branch, SHORT_COMMIT, update->start, SHORT_COMMIT,
                      landing->commit, later == NULL ? "" : "; ", text_of(later), url == NULL ? "" : ": ", text_of(url));
}

static char *word_end(const chain_landing *landing) {
    if (landing->end == CHAIN_END_LANDED) {
        return word_landed(landing);
    }
    int is_stopped = landing->end == CHAIN_END_FAILED || landing->end == CHAIN_END_UNANSWERED;
    const chain_update *update = &landing->update;
    if (!is_stopped || update->branch == NULL) {
        return cli_format("%s%s%s", text_of(landing->reason), landing->url == NULL ? "" : ": ", text_of(landing->url));
    }
    return cli_format("%s%s%s; its update is on %s: %s", text_of(landing->reason), landing->url == NULL ? "" : ": ",
                      text_of(landing->url), update->branch, text_of(update->branch_url));
}

static size_t count_end(const chain_report *report, chain_end end) {
    size_t count = 0;
    for (size_t index = 0; index < report->chain->repo_count; index++) {
        count += report->landings[index].end == end;
    }
    return count;
}

static int width_of(const chain_report *report, chain_end end) {
    size_t width = 0;
    for (size_t index = 0; index < report->chain->repo_count; index++) {
        size_t length = report->landings[index].end == end ? strlen(report->chain->repos[index].name) : 0;
        width = length > width ? length : width;
    }
    return (int)width;
}

static naula_status print_end(const chain_report *report, chain_end end) {
    int width = width_of(report, end);
    if (count_end(report, end) > 0) {
        puts(end_words[end]);
    }
    for (size_t index = 0; index < report->chain->repo_count; index++) {
        char *words = report->landings[index].end == end ? word_end(&report->landings[index]) : NULL;
        if (words == NULL && report->landings[index].end == end) {
            return NAULA_OUT_OF_MEMORY;
        }
        if (words != NULL && words[0] == '\0') {
            cli_print_plain_format(stdout, "  %s", report->chain->repos[index].name);
            putchar('\n');
        } else if (words != NULL) {
            cli_print_plain_format(stdout, "  %-*s  %s", width, report->chain->repos[index].name, words);
            putchar('\n');
        }
        if (words != NULL) {
            print_later_runs(&report->chain->repos[index], &report->landings[index]);
        }
        naula_memory_release(words);
    }
    return NAULA_OK;
}

static size_t count_planned(const chain_report *report, chain_end end) {
    size_t count = 0;
    for (size_t index = 0; index < report->chain->repo_count; index++) {
        count += report->chain->repos[index].step > 0 && report->landings[index].end == end;
    }
    return count;
}

/** How many of the repos planned landed, and how many needed no landing or turned out to get none. */
static void print_count(const chain_report *report) {
    size_t there = count_planned(report, CHAIN_END_CURRENT);
    size_t left_out = count_planned(report, CHAIN_END_LEFT_OUT);
    printf("%zu of %zu landed", count_planned(report, CHAIN_END_LANDED), report->chain->landing_count);
    if (there > 0) {
        printf(", %zu there already", there);
    }
    if (left_out > 0) {
        printf(", %zu left out", left_out);
    }
    putchar('\n');
}

static void print_unread(const chain *chain) {
    if (chain->unread_count > 0) {
        puts("not read");
    }
    for (size_t index = 0; index < chain->unread_count; index++) {
        cli_print_plain_format(stdout, "  %s", chain->unread[index]);
        putchar('\n');
    }
}

static naula_status print_summary_text(const chain_report *report) {
    naula_status status = NAULA_OK;
    for (int end = CHAIN_END_LANDED; status == NAULA_OK && end <= CHAIN_END_LEFT_OUT; end++) {
        status = print_end(report, (chain_end)end);
    }
    if (status == NAULA_OK) {
        print_unread(report->chain);
        print_count(report);
    }
    return status;
}

static int add_later_runs(cJSON *object, const chain_repo *repo, const chain_landing *landing) {
    cJSON *list = landing->end == CHAIN_END_LANDED ? cJSON_AddArrayToObject(object, "later_runs") : NULL;
    int is_made = landing->end != CHAIN_END_LANDED || list != NULL;
    for (size_t index = 0; list != NULL && is_made && index < repo->later_count; index++) {
        const workflow_answer *answer = later_run(landing, index);
        cJSON *item = cJSON_CreateObject();
        is_made = item != NULL && add_text(item, "workflow", repo->later[index]) &&
                  add_text(item, "state", verdict_keys[answer->verdict]) && add_text(item, "url", answer->url) && cJSON_AddItemToArray(list, item);
        if (!is_made) {
            cJSON_Delete(item);
        }
    }
    return is_made;
}

static cJSON *end_json(const chain_report *report, size_t index) {
    const chain_landing *landing = &report->landings[index];
    int is_landed = landing->end == CHAIN_END_LANDED;
    cJSON *object = cJSON_CreateObject();
    if (object != NULL && add_repo(object, &report->chain->repos[index]) && add_commits(object, landing) &&
        add_text(object, "reason", landing->reason) && add_text(object, "url", landing->url) &&
        add_text(object, "later", is_landed ? verdict_keys[landing->later.verdict] : NULL) &&
        add_text(object, "later_url", is_landed ? landing->later.url : NULL) &&
        add_later_runs(object, &report->chain->repos[index], landing)) {
        return object;
    }
    cJSON_Delete(object);
    return NULL;
}

static int add_end(const chain_report *report, cJSON *summary, chain_end end) {
    cJSON *list = cJSON_AddArrayToObject(summary, end_keys[end]);
    int is_made = list != NULL;
    for (size_t index = 0; is_made && index < report->chain->repo_count; index++) {
        if (report->landings[index].end != end) {
            continue;
        }
        cJSON *item = end_json(report, index);
        is_made = item != NULL && cJSON_AddItemToArray(list, item);
        if (!is_made) {
            cJSON_Delete(item);
        }
    }
    return is_made;
}

static int add_unread(cJSON *summary, const chain *chain) {
    cJSON *list = cJSON_AddArrayToObject(summary, "unread");
    int is_made = list != NULL && cJSON_AddBoolToObject(summary, "complete", !chain->is_incomplete) != NULL;
    for (size_t index = 0; is_made && index < chain->unread_count; index++) {
        cJSON *text = cJSON_CreateString(chain->unread[index]);
        is_made = text != NULL && cJSON_AddItemToArray(list, text);
        if (!is_made) {
            cJSON_Delete(text);
        }
    }
    return is_made;
}

static naula_status print_summary_json(const chain_report *report, int is_whole) {
    cJSON *summary = open_event("summary");
    int is_made = summary != NULL;
    for (int end = CHAIN_END_LANDED; is_made && end <= CHAIN_END_LEFT_OUT; end++) {
        is_made = add_end(report, summary, (chain_end)end);
    }
    is_made = is_made && add_unread(summary, report->chain) && cJSON_AddBoolToObject(summary, "whole", is_whole) != NULL;
    return print_object(summary, is_made);
}

naula_status chain_report_summary(chain_report *report, int is_whole) {
    if (report->is_closed) {
        return NAULA_OK;
    }
    naula_status status = report->as_json ? print_summary_json(report, is_whole) : print_summary_text(report);
    chain_report_flush(report);
    return status;
}

void chain_report_without_memory(chain_report *report) {
    if (report->is_closed) {
        return;
    }
    if (report->as_json) {
        puts("{\"event\":\"summary\",\"reason\":\"out-of-memory\",\"complete\":false,\"whole\":false}");
    }
    for (int end = CHAIN_END_NONE; !report->as_json && end <= CHAIN_END_LEFT_OUT; end++) {
        int is_first = 1;
        for (size_t index = 0; index < report->chain->repo_count; index++) {
            const chain_repo *repo = &report->chain->repos[index];
            if ((int)report->landings[index].end != end || (end == CHAIN_END_NONE && repo->step == 0)) {
                continue;
            }
            if (is_first) {
                puts(end == CHAIN_END_NONE ? "not finished" : end_words[end]);
                is_first = 0;
            }
            fputs("  ", stdout);
            cli_print_plain(stdout, repo->name, strlen(repo->name));
            putchar('\n');
        }
    }
    chain_report_flush(report);
}
