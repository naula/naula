#include "folder_rules.h"

#include <ctype.h>
#include <string.h>

typedef enum verdict { VERDICT_NO = 0, VERDICT_YES = 1, VERDICT_UNREAD = 2 } verdict;

/** One condition, `word` as a rule writes it, and the fact it is held against by `text` or, where that is NULL, `flag`. */
typedef struct condition {
    const char *word;
    const char *fact;
    int is_stated;
    const char *text;
    naula_rule_flag flag;
    int (*holds)(const char *wanted, const char *told);
} condition;

static int same_letter(char left, char right) {
    return tolower((unsigned char)left) == tolower((unsigned char)right);
}

static int same_text(const char *wanted, const char *told) {
    while (*wanted != '\0' && same_letter(*wanted, *told)) {
        wanted++;
        told++;
    }
    return *wanted == '\0' && *told == '\0';
}

/** Goes back to the last star, which then takes one character more, wherever the rest does not fit. */
static int fits_pattern(const char *pattern, const char *text) {
    const char *after_star = NULL;
    const char *retry = NULL;
    while (*text != '\0') {
        if (*pattern == '*') {
            after_star = ++pattern;
            retry = text;
        } else if (*pattern != '\0' && same_letter(*pattern, *text)) {
            pattern++;
            text++;
        } else if (after_star != NULL) {
            pattern = after_star;
            text = ++retry;
        } else {
            return 0;
        }
    }
    return pattern[strspn(pattern, "*")] == '\0';
}

static const cli_fact *find_fact(const cli_fact *facts, size_t count, const char *name) {
    for (size_t index = 0; index < count; index++) {
        if (strcmp(facts[index].name, name) == 0) {
            return &facts[index];
        }
    }
    return NULL;
}

static int list_holds(const condition *asked, const cli_fact *fact) {
    for (size_t index = 0; index < fact->list_count; index++) {
        if (asked->holds(asked->text, fact->list[index])) {
            return 1;
        }
    }
    return 0;
}

static verdict judge_text(const condition *asked, const cli_fact *fact) {
    if (fact == NULL) {
        return VERDICT_NO;
    }
    if (fact->kind == CLI_FACT_LIST) {
        return list_holds(asked, fact) ? VERDICT_YES : VERDICT_NO;
    }
    return fact->text != NULL && asked->holds(asked->text, fact->text) ? VERDICT_YES : VERDICT_NO;
}

/** A host without forks states nothing of them, so a fact left out is one that is not so. */
static verdict judge_flag(const condition *asked, const cli_fact *fact) {
    int is_so = fact != NULL && fact->flag;
    return is_so == (asked->flag == NAULA_RULE_YES) ? VERDICT_YES : VERDICT_NO;
}

static verdict judge(const condition *asked, const cli_fact *facts, size_t count) {
    if (!asked->is_stated) {
        return VERDICT_YES;
    }
    const cli_fact *fact = find_fact(facts, count, asked->fact);
    if (fact != NULL && fact->kind == CLI_FACT_UNREAD) {
        return VERDICT_UNREAD;
    }
    return asked->text != NULL ? judge_text(asked, fact) : judge_flag(asked, fact);
}

static verdict judge_repos(const naula_folder_rule *rule, const cli_fact *facts, size_t count) {
    if (rule->repo_count == 0) {
        return VERDICT_YES;
    }
    const cli_fact *id = find_fact(facts, count, "id");
    return id != NULL && folder_rule_find(rule, id->text) < rule->repo_count ? VERDICT_YES : VERDICT_NO;
}

/** One condition that fails settles the rule, whatever else could not be read. */
static verdict judge_rule(const naula_folder_rule *rule, const cli_fact *facts, size_t count, const char **unread) {
    const condition conditions[] = {
        {"org", "org", rule->org != NULL, rule->org, NAULA_RULE_SILENT, same_text},
        {"name", "name", rule->name != NULL, rule->name, NAULA_RULE_SILENT, fits_pattern},
        {"language", "language", rule->language != NULL, rule->language, NAULA_RULE_SILENT, same_text},
        {"topic", "topics", rule->topic != NULL, rule->topic, NAULA_RULE_SILENT, same_text},
        {"fork", "is_fork", rule->fork != NAULA_RULE_SILENT, NULL, rule->fork, NULL},
        {"archived", "is_archived", rule->archived != NAULA_RULE_SILENT, NULL, rule->archived, NULL},
    };
    verdict reached = judge_repos(rule, facts, count);
    for (size_t index = 0; reached != VERDICT_NO && index < sizeof conditions / sizeof conditions[0]; index++) {
        verdict found = judge(&conditions[index], facts, count);
        if (found == VERDICT_UNREAD && reached == VERDICT_YES) {
            *unread = conditions[index].word;
        }
        reached = found == VERDICT_YES ? reached : found;
    }
    return reached;
}

static int answers(const naula_folder_rule *rule, folder_question question) {
    return question == FOLDER_PLACE ? rule->folder != NULL : rule->download != NAULA_RULE_SILENT;
}

folder_answer folder_rules_ask(const naula_folder_rule *rules, size_t count, folder_question question,
                               const cli_fact *facts, size_t fact_count) {
    folder_answer answer = {FOLDER_NO_RULE, NULL};
    for (size_t index = 0; index < count; index++) {
        const char *unread = NULL;
        verdict reached = answers(&rules[index], question) ? judge_rule(&rules[index], facts, fact_count, &unread)
                                                           : VERDICT_NO;
        if (reached != VERDICT_NO) {
            answer.rule = index;
            answer.unread = reached == VERDICT_UNREAD ? unread : NULL;
            return answer;
        }
    }
    return answer;
}

int folder_rule_is_list(const naula_folder_rule *rule) {
    return rule->repo_count > 0 && rule->folder != NULL && rule->download == NAULA_RULE_SILENT && rule->org == NULL &&
           rule->name == NULL && rule->language == NULL && rule->topic == NULL && rule->fork == NAULA_RULE_SILENT &&
           rule->archived == NAULA_RULE_SILENT;
}

size_t folder_rule_find(const naula_folder_rule *rule, const char *id) {
    size_t index = 0;
    while (index < rule->repo_count && strcmp(rule->repo_ids[index], id) != 0) {
        index++;
    }
    return index;
}
