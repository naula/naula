#include "facts_form.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "facts.h"

#define DAY_LENGTH 10

void facts_form_add(cJSON *holder, const char *name, cJSON *value, int *out_of_memory) {
    if (value == NULL || !cJSON_AddItemToObject(holder, name, value)) {
        cJSON_Delete(value);
        *out_of_memory = 1;
    }
}

void facts_form_append(cJSON *list, cJSON *value, int *out_of_memory) {
    if (value == NULL || !cJSON_AddItemToArray(list, value)) {
        cJSON_Delete(value);
        *out_of_memory = 1;
    }
}

cJSON *facts_form_unread(const char *reason) {
    int out_of_memory = 0;
    cJSON *unread = cJSON_CreateObject();
    facts_form_add(unread, "unread", cJSON_CreateString(reason), &out_of_memory);
    if (out_of_memory) {
        cJSON_Delete(unread);
        return NULL;
    }
    return unread;
}

static cJSON *text_or_unread(int is_stated, const char *text) {
    if (!is_stated) {
        return facts_form_unread(FACTS_NOT_STATED);
    }
    return text == NULL ? cJSON_CreateNull() : cJSON_CreateString(text);
}

cJSON *facts_form_account(const naula_public_account *account, int *out_of_memory) {
    cJSON *form = cJSON_CreateObject();
    int is_person = account->kind == NAULA_ACCOUNT_PERSON;
    facts_form_add(form, "name", cJSON_CreateString(account->name), out_of_memory);
    facts_form_add(form, "kind", cJSON_CreateString(is_person ? "person" : "organization"), out_of_memory);
    facts_form_add(form, "address", cJSON_CreateString(account->address), out_of_memory);
    facts_form_add(form, "title", text_or_unread(account->stated & NAULA_PUBLIC_TITLE, account->title), out_of_memory);
    facts_form_add(form, "description",
                   text_or_unread(account->stated & NAULA_PUBLIC_DESCRIPTION, account->description), out_of_memory);
    return form;
}

static int compare_names(const void *left, const void *right) {
    return strcmp(*(char *const *)left, *(char *const *)right);
}

static int compare_repositories(const void *left, const void *right) {
    const naula_public_repository *first = left;
    const naula_public_repository *second = right;
    return strcmp(first->repository.name, second->repository.name);
}

void facts_form_order_repositories(naula_public_repository *repositories, size_t count) {
    if (count > 1) {
        qsort(repositories, count, sizeof *repositories, compare_repositories);
    }
}

cJSON *facts_form_names(char **names, size_t count) {
    int out_of_memory = 0;
    cJSON *list = cJSON_CreateArray();
    if (count > 1) {
        qsort(names, count, sizeof *names, compare_names);
    }
    for (size_t index = 0; index < count && !out_of_memory; index++) {
        if (index == 0 || strcmp(names[index - 1], names[index]) != 0) {
            facts_form_append(list, cJSON_CreateString(names[index]), &out_of_memory);
        }
    }
    if (out_of_memory) {
        cJSON_Delete(list);
        return NULL;
    }
    return list;
}

/** @implNote cJSON writes a number of 16 digits rounded to 15. */
cJSON *facts_form_count(uint64_t count) {
    char digits[24];
    snprintf(digits, sizeof digits, "%llu", (unsigned long long)count);
    return cJSON_CreateRaw(digits);
}

cJSON *facts_form_repository(const naula_public_repository *repository, int *out_of_memory) {
    cJSON *form = cJSON_CreateObject();
    int has_topics = (repository->stated & NAULA_PUBLIC_TOPICS) != 0;
    int has_stars = (repository->stated & NAULA_PUBLIC_STARS) != 0;
    facts_form_add(form, "name", cJSON_CreateString(repository->repository.name), out_of_memory);
    facts_form_add(form, "address", cJSON_CreateString(repository->address), out_of_memory);
    facts_form_add(form, "visibility", cJSON_CreateString("public"), out_of_memory);
    facts_form_add(form, "archived", cJSON_CreateBool(repository->repository.archived), out_of_memory);
    facts_form_add(form, "fork", cJSON_CreateBool(repository->is_fork), out_of_memory);
    facts_form_add(form, "topics",
                   has_topics ? facts_form_names(repository->topics, repository->topic_count)
                              : facts_form_unread(FACTS_NOT_STATED),
                   out_of_memory);
    facts_form_add(form, "description",
                   text_or_unread(repository->stated & NAULA_PUBLIC_DESCRIPTION, repository->description), out_of_memory);
    facts_form_add(form, "stars",
                   has_stars ? facts_form_count(repository->stars) : facts_form_unread(FACTS_NOT_STATED),
                   out_of_memory);
    return form;
}

static int compare_releases(const void *left, const void *right) {
    const naula_public_release *first = left;
    const naula_public_release *second = right;
    int order = strcmp(second->published, first->published);
    return order != 0 ? order : strcmp(second->version, first->version);
}

static cJSON *release_form(const naula_public_release *release, int *out_of_memory) {
    char day[DAY_LENGTH + 1] = "";
    cJSON *form = cJSON_CreateObject();
    memcpy(day, release->published, DAY_LENGTH);
    facts_form_add(form, "version", cJSON_CreateString(release->version), out_of_memory);
    facts_form_add(form, "day", cJSON_CreateString(day), out_of_memory);
    facts_form_add(form, "early", cJSON_CreateBool(release->early), out_of_memory);
    facts_form_add(form, "address", cJSON_CreateString(release->address), out_of_memory);
    return form;
}

cJSON *facts_form_releases(naula_public_releases *releases, int *out_of_memory) {
    cJSON *list = cJSON_CreateArray();
    if (releases->count > 1) {
        qsort(releases->items, releases->count, sizeof *releases->items, compare_releases);
    }
    for (size_t index = 0; index < releases->count; index++) {
        facts_form_append(list, release_form(&releases->items[index], out_of_memory), out_of_memory);
    }
    return list;
}
