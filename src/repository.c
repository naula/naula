#include "repository_internal.h"

#include <stddef.h>
#include <string.h>

#include "naula/memory.h"
#include "shape.h"

#define SIZE_UP_TO(member) (offsetof(naula_repository, member) + sizeof(((naula_repository *)0)->member))

naula_repository naula_repository_fresh(void) {
    naula_repository repository;
    memset(&repository, 0, sizeof repository);
    repository.size = sizeof repository;
    return repository;
}

int naula_repository_covers_first_shape(const naula_repository *repository) {
    return repository->size >= SIZE_UP_TO(etag);
}

int naula_repository_covers_facts(const naula_repository *repository) {
    return repository->size >= SIZE_UP_TO(absent);
}

static uint32_t visibility_of(const naula_repository *repository) {
    return repository->size >= SIZE_UP_TO(visibility) ? repository->visibility : NAULA_VISIBILITY_UNKNOWN;
}

naula_fact_state naula_repository_fact_state(const naula_repository *repository, naula_repository_fact fact) {
    if (fact == NAULA_FACT_VISIBILITY) {
        return visibility_of(repository) == NAULA_VISIBILITY_UNKNOWN ? NAULA_FACT_UNREAD : NAULA_FACT_STATED;
    }
    if (!naula_repository_covers_facts(repository)) {
        return NAULA_FACT_UNREAD;
    }
    if (repository->stated & (uint32_t)fact) {
        return NAULA_FACT_STATED;
    }
    return repository->absent & (uint32_t)fact ? NAULA_FACT_ABSENT : NAULA_FACT_UNREAD;
}

uint32_t naula_repository_unread(const naula_repository *repository) {
    uint32_t unread = 0;
    for (uint32_t fact = 1; fact <= NAULA_FACTS_ALL; fact <<= 1) {
        unread |= naula_repository_fact_state(repository, (naula_repository_fact)fact) == NAULA_FACT_UNREAD ? fact : 0;
    }
    return unread;
}

static void release_topics(naula_repository *repository) {
    for (size_t index = 0; index < repository->topic_count; index++) {
        naula_memory_release(repository->topics[index]);
    }
    naula_memory_release(repository->topics);
    repository->topics = NULL;
    repository->topic_count = 0;
}

/** Makes the fact unread and leaves nothing of its value. */
static void forget_fact(naula_repository *repository, naula_repository_fact fact) {
    if (fact == NAULA_FACT_DESCRIPTION) {
        naula_memory_release(repository->description);
        repository->description = NULL;
    } else if (fact == NAULA_FACT_LANGUAGE) {
        naula_memory_release(repository->language);
        repository->language = NULL;
    } else if (fact == NAULA_FACT_TOPICS) {
        release_topics(repository);
    } else if (fact == NAULA_FACT_IS_FORK) {
        repository->is_fork = 0;
    } else {
        repository->size_bytes = 0;
    }
    repository->stated &= ~(uint32_t)fact;
    repository->absent &= ~(uint32_t)fact;
}

void naula_repository_release(naula_repository *repository) {
    naula_memory_release(repository->account);
    naula_memory_release(repository->name);
    naula_memory_release(repository->default_branch);
    naula_memory_release(repository->clone_url);
    naula_memory_release(repository->etag);
    if (naula_repository_covers_facts(repository)) {
        naula_memory_release(repository->description);
        naula_memory_release(repository->language);
        release_topics(repository);
    }
    naula_shape_clear(repository, sizeof *repository);
}

void naula_repository_list_release(naula_repository *repositories, size_t count) {
    for (size_t index = 0; index < count; index++) {
        naula_repository_release(&repositories[index]);
    }
    naula_memory_release(repositories);
}

naula_status naula_repository_state_text(naula_repository *repository, naula_repository_fact fact, const char *text) {
    forget_fact(repository, fact);
    if (text == NULL || text[0] == '\0') {
        repository->absent |= (uint32_t)fact;
        return NAULA_OK;
    }
    char *copy = naula_memory_duplicate_text(text);
    if (copy == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    *(fact == NAULA_FACT_DESCRIPTION ? &repository->description : &repository->language) = copy;
    repository->stated |= (uint32_t)fact;
    return NAULA_OK;
}

naula_status naula_repository_state_topics(naula_repository *repository, char *const *topics, size_t count) {
    forget_fact(repository, NAULA_FACT_TOPICS);
    repository->topics = count == 0 ? NULL : naula_memory_allocate(count * sizeof *repository->topics);
    if (count > 0 && repository->topics == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (size_t index = 0; index < count; index++) {
        repository->topics[index] = naula_memory_duplicate_text(topics[index]);
        if (repository->topics[index] == NULL) {
            release_topics(repository);
            return NAULA_OUT_OF_MEMORY;
        }
        repository->topic_count++;
    }
    repository->stated |= NAULA_FACT_TOPICS;
    return NAULA_OK;
}

void naula_repository_state_fork(naula_repository *repository, int is_fork) {
    repository->is_fork = is_fork != 0;
    repository->absent &= ~(uint32_t)NAULA_FACT_IS_FORK;
    repository->stated |= NAULA_FACT_IS_FORK;
}

void naula_repository_state_visibility(naula_repository *repository, naula_visibility visibility) {
    if (repository->size >= SIZE_UP_TO(visibility)) {
        repository->visibility = (uint32_t)visibility;
    }
}

static naula_status take_stated(naula_repository *to, const naula_repository *from, naula_repository_fact fact) {
    switch (fact) {
        case NAULA_FACT_DESCRIPTION:
            return naula_repository_state_text(to, fact, from->description);
        case NAULA_FACT_LANGUAGE:
            return naula_repository_state_text(to, fact, from->language);
        case NAULA_FACT_TOPICS:
            return naula_repository_state_topics(to, from->topics, from->topic_count);
        case NAULA_FACT_IS_FORK:
            naula_repository_state_fork(to, from->is_fork);
            return NAULA_OK;
        case NAULA_FACT_VISIBILITY:
            return NAULA_OK;
        case NAULA_FACT_SIZE_BYTES:
            to->size_bytes = from->size_bytes;
            to->stated |= (uint32_t)fact;
            return NAULA_OK;
    }
    return NAULA_OK;
}

naula_status naula_repository_take_facts(naula_repository *to, const naula_repository *from, uint32_t facts) {
    naula_status status = NAULA_OK;
    if (facts & NAULA_FACT_VISIBILITY) {
        naula_repository_state_visibility(to, (naula_visibility)visibility_of(from));
    }
    if (!naula_repository_covers_facts(to)) {
        return NAULA_OK;
    }
    for (uint32_t fact = 1; fact <= NAULA_FACTS_ALL && status == NAULA_OK; fact <<= 1) {
        if (!(facts & fact) || fact == NAULA_FACT_VISIBILITY) {
            continue;
        }
        naula_fact_state state = naula_repository_fact_state(from, (naula_repository_fact)fact);
        forget_fact(to, (naula_repository_fact)fact);
        if (state == NAULA_FACT_STATED) {
            status = take_stated(to, from, (naula_repository_fact)fact);
        } else if (state == NAULA_FACT_ABSENT) {
            to->absent |= fact;
        }
    }
    return status;
}

static int duplicate(const char *text, char **slot) {
    return text == NULL || (*slot = naula_memory_duplicate_text(text)) != NULL;
}

naula_status naula_repository_copy(const naula_repository *from, naula_repository *to) {
    naula_shape_clear(to, sizeof *to);
    to->number = from->number;
    to->archived = from->archived;
    to->fork_parent = from->fork_parent;
    int is_whole = duplicate(from->account, &to->account) && duplicate(from->name, &to->name) &&
                   duplicate(from->default_branch, &to->default_branch) && duplicate(from->clone_url, &to->clone_url) &&
                   duplicate(from->etag, &to->etag) &&
                   naula_repository_take_facts(to, from, NAULA_FACTS_ALL) == NAULA_OK;
    if (!is_whole) {
        naula_repository_release(to);
        return NAULA_OUT_OF_MEMORY;
    }
    return NAULA_OK;
}

static void release_answered(unsigned char *list, size_t count, size_t stride) {
    for (size_t index = 0; index < count; index++) {
        naula_repository_release((naula_repository *)(list + stride * index));
    }
}

static uint32_t size_at(const unsigned char *list, size_t stride, size_t index) {
    uint32_t size = 0;
    memcpy(&size, list + stride * index, sizeof size);
    return size;
}

static int has_one_size(const unsigned char *list, size_t count, uint32_t size) {
    if (size < SIZE_UP_TO(etag) || size % sizeof(void *) != 0) {
        return 0;
    }
    for (size_t index = 1; index < count; index++) {
        if (size_at(list, size, index) != size) {
            return 0;
        }
    }
    return 1;
}

naula_status naula_repository_list_fit(naula_repository **list, size_t *count, naula_refusal *refusal) {
    unsigned char *answered = (unsigned char *)*list;
    uint32_t size = *count == 0 ? (uint32_t)sizeof **list : size_at(answered, 0, 0);
    if (size == sizeof **list) {
        return NAULA_OK;
    }
    naula_repository *fitting = NULL;
    naula_status status = NAULA_REFUSED;
    if (!has_one_size(answered, *count, size)) {
        naula_refuse(refusal, "invalid_provider", "install a newer version of the provider's plugin",
                     "the provider answered a list whose repositories state no size naula can read");
    } else {
        fitting = naula_memory_allocate(*count * sizeof *fitting);
        status = fitting == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
        if (status != NAULA_OK) {
            release_answered(answered, *count, size);
        }
    }
    for (size_t index = 0; status == NAULA_OK && index < *count; index++) {
        memset(&fitting[index], 0, sizeof fitting[index]);
        memcpy(&fitting[index], answered + (size_t)size * index, size < sizeof *fitting ? size : sizeof *fitting);
        fitting[index].size = sizeof fitting[index];
    }
    naula_memory_release(*list);
    *list = fitting;
    *count = status == NAULA_OK ? *count : 0;
    return status;
}
