#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "sync_folders.h"

#define CONDITIONS_SIZE 512

static const char *org_name(const sync_subject *subject) {
    return subject->org == NULL || subject->org->name == NULL ? "" : subject->org->name;
}

static int is_called(const sync_repo *repo, const sync_subject *subject, const char *wanted) {
    const char *slash = strrchr(wanted, '/');
    if (strcmp(subject->id, wanted) == 0) {
        return 1;
    }
    if (slash == NULL) {
        return strcmp(repo->layout.name, wanted) == 0;
    }
    const char *org = org_name(subject);
    return strcmp(repo->layout.name, slash + 1) == 0 && strlen(org) == (size_t)(slash - wanted) &&
           strncmp(org, wanted, strlen(org)) == 0;
}

static naula_status find_repo(const sync_model *model, const sync_subject *subjects, const char *wanted, size_t *found,
                              naula_refusal *refusal) {
    size_t count = 0;
    for (size_t index = 0; index < model->repo_count; index++) {
        if (is_called(&model->repos[index], &subjects[index], wanted)) {
            *found = index;
            count++;
        }
    }
    if (count == 1) {
        return NAULA_OK;
    }
    if (count == 0) {
        naula_refuse(refusal, "repo-not-held", "name it as naula repos does, as org/name or by its git: id",
                     "no org of this root lays out a repo %s", wanted);
    } else {
        naula_refuse(refusal, "repo-ambiguous", "name it as org/name, or by its git: id where that is the same too",
                     "%zu repos of this root are called %s", count, wanted);
    }
    return NAULA_REFUSED;
}

static void add_words(char text[CONDITIONS_SIZE], const char *word, const char *value) {
    size_t length = strlen(text);
    if (value != NULL) {
        snprintf(text + length, CONDITIONS_SIZE - length, "%s%s %s", length == 0 ? "" : ", ", word, value);
    }
}

static const char *flag_word(naula_rule_flag flag) {
    return flag == NAULA_RULE_SILENT ? NULL : flag == NAULA_RULE_YES ? "true" : "false";
}

/** What the rule asks for, of the repos it names this one alone. */
static void describe_rule(const naula_folder_rule *rule, const char *id, char text[CONDITIONS_SIZE]) {
    text[0] = '\0';
    add_words(text, "repo", rule->repo_count > 0 ? id : NULL);
    add_words(text, "org", rule->org);
    add_words(text, "name", rule->name);
    add_words(text, "language", rule->language);
    add_words(text, "topic", rule->topic);
    add_words(text, "fork", flag_word(rule->fork));
    add_words(text, "archived", flag_word(rule->archived));
    if (text[0] == '\0') {
        snprintf(text, CONDITIONS_SIZE, "every repo");
    }
}

static void say_answer(const sync_request *request, const sync_subject *subject, const char *question,
                       const folder_answer *answer, const char *said, const char *without) {
    char conditions[CONDITIONS_SIZE];
    if (answer->rule == FOLDER_NO_RULE) {
        cli_print_plain_lines_format(stdout, "%s %s\n", question, without);
        return;
    }
    describe_rule(&request->root_file.folders[answer->rule], subject->id, conditions);
    if (answer->unread != NULL) {
        cli_print_plain_lines_format(stdout, "%s unknown: rule %zu (%s) asks for its %s, which its host did not tell\n",
                                     question, answer->rule + 1, conditions, answer->unread);
        return;
    }
    cli_print_plain_lines_format(stdout, "%s %s: rule %zu (%s)\n", question, said, answer->rule + 1, conditions);
}

static naula_status say_folder(cli_context *context, const sync_request *request, const sync_repo *repo,
                               sync_subject *subject) {
    if (repo->layout.archived) {
        cli_print_plain_lines(stdout, "folder archive: an archived repo lies there whatever a rule says\n");
        return NAULA_OK;
    }
    folder_answer answer;
    naula_status status = sync_ask_rules(context, request, FOLDER_PLACE, subject, &answer);
    if (status == NAULA_OK) {
        const char *folder = sync_folder_of(request, &answer);
        say_answer(request, subject, "folder", &answer, folder == NULL ? "of its org" : folder,
                   "of its org: no rule gives it one");
    }
    return status;
}

static naula_status say_download(cli_context *context, const sync_request *request, const sync_repo *repo,
                                 sync_subject *subject) {
    if (subject->serves_the_org) {
        cli_print_plain_lines(stdout, "download yes: it declares its org or holds its rules\n");
        return NAULA_OK;
    }
    folder_answer answer;
    naula_status status = sync_ask_rules(context, request, FOLDER_DOWNLOAD, subject, &answer);
    if (status != NAULA_OK) {
        return status;
    }
    int is_refused = answer.rule != FOLDER_NO_RULE && answer.unread == NULL &&
                     request->root_file.folders[answer.rule].download == NAULA_RULE_NO;
    const char *kept = repo->layout.current_path == NULL ? "no" : "no, and it stays, since it is on disk";
    say_answer(request, subject, "download", &answer, is_refused ? kept : "yes", "yes: no rule says otherwise");
    return NAULA_OK;
}

static void say_place(const sync_model *model, const sync_repo *repo, const sync_subject *subject) {
    const char *checkout = repo->layout.current_path;
    cli_print_plain_lines_format(stdout, "%s/%s %s\n", org_name(subject), repo->layout.name, subject->id);
    cli_print_plain_lines_format(stdout, "checkout %s\n", checkout == NULL ? "none" : checkout);
    for (size_t index = 0; checkout != NULL && index < model->links.count; index++) {
        if (strcmp(model->links.links[index].target, checkout) == 0) {
            cli_print_plain_lines_format(stdout, "link %s\n", model->links.links[index].path);
        }
    }
    if (repo->layout.left_code != NULL) {
        cli_print_plain_lines_format(stdout, "left-alone %s: %s\n", repo->layout.left_code,
                                     repo->layout.left_why == NULL ? "" : repo->layout.left_why);
    } else if (subject->org == NULL) {
        cli_print_plain_lines(stdout, "folder none: no org of this root lays it out\n");
    }
}

static void say_fact(const cli_fact *fact) {
    cli_print_plain_format(stdout, "fact %s", fact->name);
    if (fact->kind == CLI_FACT_TEXT) {
        cli_print_plain_format(stdout, " %s", fact->text == NULL ? "" : fact->text);
    } else if (fact->kind == CLI_FACT_NUMBER) {
        cli_print_plain_format(stdout, " %" PRId64, fact->number);
    } else if (fact->kind == CLI_FACT_FLAG) {
        cli_print_plain_format(stdout, " %s", fact->flag ? "true" : "false");
    } else if (fact->kind == CLI_FACT_UNREAD) {
        cli_print_plain_format(stdout, " unread");
    }
    for (size_t index = 0; fact->kind == CLI_FACT_LIST && index < fact->list_count; index++) {
        cli_print_plain_format(stdout, "%s%s", index == 0 ? " " : ", ", fact->list[index]);
    }
    fputs("\n", stdout);
}

static naula_status say_repo(cli_context *context, const sync_request *request, const sync_model *model,
                             const sync_repo *repo, sync_subject *subject) {
    say_place(model, repo, subject);
    if (subject->org == NULL) {
        return NAULA_OK;
    }
    naula_status status = say_folder(context, request, repo, subject);
    if (status == NAULA_OK) {
        status = say_download(context, request, repo, subject);
    }
    for (size_t index = 0; status == NAULA_OK && index < subject->fact_count; index++) {
        say_fact(&subject->facts[index]);
    }
    return status;
}

static naula_status say_where(cli_context *context, sync_request *request, sync_model *model, naula_refusal *refusal) {
    sync_subject *subjects = NULL;
    size_t found = 0;
    naula_status status = sync_subjects_gather(request, model, &subjects, refusal);
    if (status == NAULA_OK) {
        status = find_repo(model, subjects, context->arguments->positional[0], &found, refusal);
    }
    if (status == NAULA_OK) {
        status = say_repo(context, request, model, &model->repos[found], &subjects[found]);
    }
    sync_subjects_release(subjects, model->repo_count);
    return status;
}

int cli_command_where(int count, char **values) {
    cli_arguments arguments;
    if (!cli_parse_arguments("where", count, values, CLI_ALLOW_ROOT, 1, 1, &arguments)) {
        return CLI_USAGE;
    }
    cli_context context;
    sync_request request;
    naula_refusal refusal = cli_fresh_refusal();
    arguments.dry_run = 1;
    naula_status status = sync_open_root(&arguments, &context, &request, &refusal);
    if (status != NAULA_OK) {
        return cli_refused(status, &refusal);
    }
    request.look = say_where;
    request.dry_run = 1;
    status = sync_run(&context, &request, &refusal);
    sync_request_release(&request);
    cli_context_close(&context);
    return status == NAULA_OK ? CLI_DONE : cli_refused(status, &refusal);
}
