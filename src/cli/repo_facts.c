#include "repo_facts.h"

#include <string.h>

#include "cli.h"

typedef struct fact_list {
    cli_fact *items;
    size_t count;
} fact_list;

static cli_fact *add(fact_list *list, const char *name, cli_fact_kind kind) {
    cli_fact *fact = &list->items[list->count++];
    memset(fact, 0, sizeof *fact);
    fact->name = name;
    fact->kind = kind;
    return fact;
}

static void add_text(fact_list *list, const char *name, const char *text) {
    add(list, name, CLI_FACT_TEXT)->text = text;
}

static void add_texts(fact_list *list, const char *name, char *const *texts, size_t count) {
    cli_fact *fact = add(list, name, CLI_FACT_LIST);
    fact->list = texts;
    fact->list_count = count;
}

static void add_flag(fact_list *list, const char *name, int flag) {
    add(list, name, CLI_FACT_FLAG)->flag = flag != 0;
}

/** A text the home itself has; NULL is one nobody was told. */
static void add_told_text(fact_list *list, const char *name, const char *text) {
    if (text == NULL) {
        add(list, name, CLI_FACT_UNREAD);
    } else {
        add_text(list, name, text);
    }
}

static void add_stated(fact_list *list, const char *name, const naula_repository *repository, naula_repository_fact fact) {
    switch (fact) {
        case NAULA_FACT_DESCRIPTION:
            add_text(list, name, repository->description);
            break;
        case NAULA_FACT_LANGUAGE:
            add_text(list, name, repository->language);
            break;
        case NAULA_FACT_TOPICS:
            add_texts(list, name, repository->topics, repository->topic_count);
            break;
        case NAULA_FACT_IS_FORK:
            add_flag(list, name, repository->is_fork);
            break;
        case NAULA_FACT_VISIBILITY:
            add_text(list, name, repository->visibility == NAULA_VISIBILITY_PUBLIC ? "public" : "private");
            break;
        case NAULA_FACT_SIZE_BYTES:
            add(list, name, CLI_FACT_NUMBER)->number = repository->size_bytes;
            break;
    }
}

static void add_hosts_fact(fact_list *list, const char *name, const naula_repository *repository,
                           naula_repository_fact fact) {
    naula_fact_state state = repository == NULL ? NAULA_FACT_UNREAD : naula_repository_fact_state(repository, fact);
    if (state == NAULA_FACT_STATED) {
        add_stated(list, name, repository, fact);
    } else if (state == NAULA_FACT_UNREAD) {
        add(list, name, CLI_FACT_UNREAD);
    }
}

static void add_home(fact_list *list, const naula_place *home, const naula_repository *repository) {
    const char *host = home == NULL ? NULL : cli_host_named(home->provider, home->host);
    add_told_text(list, "provider", home == NULL ? NULL : home->provider);
    if (home == NULL || host != NULL) {
        add_told_text(list, "host", host);
    }
    add_told_text(list, "account", repository == NULL ? NULL : repository->account);
}

size_t cli_repo_facts(const cli_fact_source *source, cli_fact facts[CLI_FACT_COUNT]) {
    fact_list list = {facts, 0};
    const naula_repository *repository = source->home == NULL ? NULL : source->repository;
    add_text(&list, "name", source->name);
    add_text(&list, "id", source->id);
    add_home(&list, source->home, repository);
    if (source->org != NULL) {
        add_text(&list, "org", source->org);
        add_texts(&list, "org_projects", source->org_projects, source->org_project_count);
    }
    add_hosts_fact(&list, "description", repository, NAULA_FACT_DESCRIPTION);
    add_hosts_fact(&list, "topics", repository, NAULA_FACT_TOPICS);
    add_hosts_fact(&list, "language", repository, NAULA_FACT_LANGUAGE);
    add_hosts_fact(&list, "is_fork", repository, NAULA_FACT_IS_FORK);
    if (repository == NULL) {
        add(&list, "is_archived", CLI_FACT_UNREAD);
    } else {
        add_flag(&list, "is_archived", repository->archived);
    }
    add_hosts_fact(&list, "visibility", repository, NAULA_FACT_VISIBILITY);
    add_hosts_fact(&list, "size_bytes", repository, NAULA_FACT_SIZE_BYTES);
    return list.count;
}
