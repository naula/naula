#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "naula/id.h"
#include "naula/memory.h"
#include "resolve_internal.h"
#include "shape.h"

#define PLACE_TEXT_SIZE 160
#define REFERENCE_FIX "name the dependency by its id and the places `at` holds"
#define GIT_READER_FIX "name the dependency by id and at, or resolve it with the naula command line"
#define NETWORK_FIX "check the network, then try again; the home is not counted as gone"
#define HOME_FIX "check that `at` names the repository's own home, not a copy of it"

static int covers_resolution(const naula_resolution *resolution) {
    return resolution->size >= offsetof(naula_resolution, cache_problem) + sizeof resolution->cache_problem;
}

static int covers_file_bytes(const naula_resolution *resolution) {
    return resolution->size >= offsetof(naula_resolution, file_length) + sizeof resolution->file_length;
}

static void set_trust_start(naula_resolution *resolution, naula_trust_start start) {
    if (resolution->size >= offsetof(naula_resolution, trust_start) + sizeof resolution->trust_start) {
        resolution->trust_start = start;
    }
}

const char *naula_trust_start_text(uint32_t start) {
    switch (start) {
    case NAULA_START_RECORD:
        return "record";
    case NAULA_START_LINEAGE:
        return "lineage";
    case NAULA_START_TRUSTED:
        return "trusted";
    case NAULA_START_FIRST_CONTACT:
        return "first-contact";
    default:
        return "none";
    }
}

static int covers_reference(const naula_reference *reference) {
    return reference->size >= offsetof(naula_reference, at_count) + sizeof reference->at_count;
}

static void start_resolution(naula_resolution *resolution) {
    naula_shape_clear(resolution, sizeof *resolution);
    resolution->file.size = sizeof resolution->file;
}

void naula_resolution_release(naula_resolution *resolution) {
    if (resolution == NULL) {
        return;
    }
    for (size_t index = 0; resolution->homes != NULL && index < resolution->home_count; index++) {
        naula_place_release(&resolution->homes[index]);
    }
    naula_memory_release(resolution->homes);
    for (size_t index = 0; resolution->repositories != NULL && index < resolution->home_count; index++) {
        naula_repository_release(&resolution->repositories[index]);
    }
    naula_memory_release(resolution->repositories);
    naula_repo_file_release(&resolution->file);
    if (covers_file_bytes(resolution)) {
        naula_memory_release(resolution->file_bytes);
    }
    for (size_t index = 0; resolution->verdicts != NULL && index < resolution->verdict_count; index++) {
        naula_place_release(&resolution->verdicts[index].home);
    }
    naula_memory_release(resolution->verdicts);
    start_resolution(resolution);
}

static naula_status collect_verdicts(const resolver *subject, naula_resolution *resolution) {
    size_t count = 0;
    for (size_t index = 0; index < subject->count; index++) {
        count += subject->candidates[index]->known ? 1u : 0u;
    }
    if (count == 0) {
        return NAULA_OK;
    }
    resolution->verdicts = naula_memory_allocate(count * sizeof *resolution->verdicts);
    if (resolution->verdicts == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(resolution->verdicts, 0, count * sizeof *resolution->verdicts);
    for (size_t index = 0; index < subject->count; index++) {
        const candidate *home = subject->candidates[index];
        if (!home->known) {
            continue;
        }
        naula_verdict *verdict = &resolution->verdicts[resolution->verdict_count];
        verdict->size = sizeof *verdict;
        if (naula_resolver_copy_place(&home->place, &verdict->home) != NAULA_OK) {
            return NAULA_OUT_OF_MEMORY;
        }
        resolution->verdict_count++;
        verdict->admitted = home->admitted;
        verdict->hidden = home->hidden;
        verdict->spent = home->spent;
        snprintf(verdict->code, sizeof verdict->code, "%s", home->code);
        snprintf(verdict->detail, sizeof verdict->detail, "%s", home->detail);
        snprintf(verdict->cause, sizeof verdict->cause, "%s", home->cause);
        verdict->visibility = (int)home->repository.visibility;
        if (strcmp(home->code, "number-changed") == 0 && home->expects[0] != '\0') {
            snprintf(verdict->expects, sizeof verdict->expects, "%s", home->expects);
            snprintf(verdict->answers, sizeof verdict->answers, "%s", home->repository.account);
            snprintf(verdict->branch, sizeof verdict->branch, "%s", home->branch == NULL ? "" : home->branch);
        }
        if (strcmp(home->code, "move-pending") == 0 && home->pending_account != NULL) {
            snprintf(verdict->moves_to, sizeof verdict->moves_to, "%s", home->pending_account);
        }
    }
    return NAULA_OK;
}

static naula_status read_id(const char *text, resolver *subject, naula_refusal *refusal) {
    naula_id id;
    memset(&id, 0, sizeof id);
    id.size = sizeof id;
    naula_refusal parsed = naula_resolver_fresh_refusal();
    naula_status status = naula_id_parse(text, strlen(text), &id, &parsed);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (status != NAULA_OK) {
        naula_refuse(refusal, "invalid_reference", REFERENCE_FIX, "the id %s cannot be read: %s", text, parsed.detail);
        return NAULA_REFUSED;
    }
    if (id.kind != NAULA_ID_GIT) {
        naula_id_release(&id);
        naula_refuse(refusal, "unresolvable", "depend on a repo that has a home",
                     "%s names a repo with no home, which is never a dependency's target", text);
        return NAULA_REFUSED;
    }
    snprintf(subject->hex, sizeof subject->hex, "%s", id.commit);
    snprintf(subject->id_text, sizeof subject->id_text, "git:%s", id.commit);
    naula_id_release(&id);
    return NAULA_OK;
}

static naula_status copy_repository(const naula_repository *from, naula_repository *to) {
    memset(to, 0, sizeof *to);
    to->size = sizeof *to;
    to->number = from->number;
    to->archived = from->archived;
    to->fork_parent = from->fork_parent;
    to->visibility = from->visibility;
    const char *texts[5] = {from->account, from->name, from->default_branch, from->clone_url, from->etag};
    char **copies[5] = {&to->account, &to->name, &to->default_branch, &to->clone_url, &to->etag};
    for (size_t index = 0; index < 5; index++) {
        if (texts[index] != NULL && (*copies[index] = naula_memory_duplicate_text(texts[index])) == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
    }
    return NAULA_OK;
}

static naula_status fill_homes(const resolver *subject, naula_resolution *resolution) {
    size_t count = 0;
    for (size_t index = 0; index < subject->count; index++) {
        count += subject->candidates[index]->admitted ? 1u : 0u;
    }
    if (count == 0) {
        return NAULA_OK;
    }
    resolution->homes = naula_memory_allocate(count * sizeof *resolution->homes);
    resolution->repositories = naula_memory_allocate(count * sizeof *resolution->repositories);
    if (resolution->homes == NULL || resolution->repositories == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(resolution->repositories, 0, count * sizeof *resolution->repositories);
    for (size_t index = 0; index < subject->count; index++) {
        const candidate *home = subject->candidates[index];
        if (!home->admitted) {
            continue;
        }
        size_t slot = resolution->home_count;
        resolution->repositories[slot].size = sizeof resolution->repositories[slot];
        if (naula_resolver_copy_place(&home->place, &resolution->homes[slot]) != NAULA_OK) {
            return NAULA_OUT_OF_MEMORY;
        }
        resolution->home_count++;
        if (copy_repository(&home->repository, &resolution->repositories[slot]) != NAULA_OK) {
            return NAULA_OUT_OF_MEMORY;
        }
    }
    return NAULA_OK;
}

/** The repo.json at the true tip, moved out of the run's reads into the answer. */
static void take_file(resolver *subject, naula_resolution *resolution) {
    for (size_t index = 0; index < subject->version_count; index++) {
        version_read *read = subject->versions[index];
        if (read->parsed && strcmp(read->commit, subject->true_tip) == 0) {
            resolution->file = read->file;
            memset(&read->file, 0, sizeof read->file);
            read->file.size = sizeof read->file;
            read->parsed = 0;
            if (covers_file_bytes(resolution)) {
                resolution->file_bytes = read->bytes;
                resolution->file_length = read->length;
                read->bytes = NULL;
            }
            return;
        }
    }
}

static naula_status cache_entry(const candidate *home, int64_t now, cache_home *entry) {
    memset(entry, 0, sizeof *entry);
    entry->state = CACHE_ADMITTED;
    entry->seen = now;
    if (naula_resolver_copy_place(&home->place, &entry->place) != NAULA_OK) {
        return NAULA_OUT_OF_MEMORY;
    }
    if (home->place.kind == NAULA_HOME_PROVIDER) {
        entry->account = naula_memory_duplicate_text(naula_candidate_account(home));
        if (entry->account == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
    }
    if (home->repository.etag != NULL) {
        entry->etag = naula_memory_duplicate_text(home->repository.etag);
        if (entry->etag == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
    }
    return NAULA_OK;
}

static naula_status copy_cache_entry(const cache_home *from, cache_state state, cache_home *entry) {
    memset(entry, 0, sizeof *entry);
    entry->state = state;
    entry->seen = from->seen;
    if (naula_resolver_copy_place(&from->place, &entry->place) != NAULA_OK) {
        return NAULA_OUT_OF_MEMORY;
    }
    if (from->account != NULL && (entry->account = naula_memory_duplicate_text(from->account)) == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    if (from->etag != NULL && (entry->etag = naula_memory_duplicate_text(from->etag)) == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    return NAULA_OK;
}

/** Whether `next` already holds a home for the account `entry` names, whatever its number. */
static int holds_account(const identity_cache *next, const cache_home *entry) {
    for (size_t index = 0; index < next->count; index++) {
        const cache_home *held = &next->homes[index];
        if (held->place.kind == NAULA_HOME_PROVIDER && entry->place.kind == NAULA_HOME_PROVIDER &&
            strcmp(held->place.provider, entry->place.provider) == 0 &&
            naula_resolver_same_host(held->place.provider, held->place.host, entry->place.host) &&
            naula_resolver_equals_ignoring_case(held->account, entry->account)) {
            return 1;
        }
    }
    return 0;
}

static int holds_place(const identity_cache *next, const cache_home *entry) {
    for (size_t index = 0; index < next->count; index++) {
        if (naula_resolver_same_place(&next->homes[index].place, next->homes[index].account, &entry->place,
                                      entry->account)) {
            return 1;
        }
    }
    return 0;
}

static naula_home account_of(const cache_home *entry) {
    naula_home home;
    memset(&home, 0, sizeof home);
    home.size = sizeof home;
    home.kind = NAULA_HOME_PROVIDER;
    home.provider = entry->place.provider;
    home.host = entry->place.host;
    home.account = entry->account;
    return home;
}

/**
 * A first record for an `at` keeps, as guards, the one number its lineage holds for each account, so the protection
 * the lineage gave this run is not lost the moment the record exists and the lineage is no longer read. An account the
 * lineage holds more than one number for is left out, so a record never holds two numbers for one account.
 */
static naula_status inherit_lineage(const resolver *subject, identity_cache *next) {
    for (size_t index = 0; index < subject->lineage_count; index++) {
        const identity_cache *record = &subject->lineage[index];
        for (size_t entry = 0; entry < record->count; entry++) {
            const cache_home *home = &record->homes[entry];
            if (home->place.kind != NAULA_HOME_PROVIDER || home->account == NULL || holds_account(next, home)) {
                continue;
            }
            naula_home account = account_of(home);
            uint64_t numbers[2];
            if (naula_resolver_lineage_numbers(subject, &account, numbers, 1) != 1) {
                continue;
            }
            naula_status status = copy_cache_entry(home, CACHE_GUARD, &next->homes[next->count++]);
            if (status != NAULA_OK) {
                return status;
            }
        }
    }
    return NAULA_OK;
}

/** An admitted home this run did not hear keeps the entry the record held for it, so its number is never lost. */
static naula_status admitted_entry(const resolver *subject, const candidate *home, int64_t now, cache_home *entry,
                                   int *made) {
    *made = 0;
    if (home->place.kind != NAULA_HOME_PROVIDER || home->repository.account != NULL) {
        *made = 1;
        return cache_entry(home, now, entry);
    }
    for (size_t index = 0; index < subject->cache.count; index++) {
        const cache_home *cached = &subject->cache.homes[index];
        if (naula_resolver_same_place(&cached->place, cached->account, &home->place, home->account)) {
            *made = 1;
            return copy_cache_entry(cached, CACHE_ADMITTED, entry);
        }
    }
    return NAULA_OK;
}

static naula_status build_cache(const resolver *subject, identity_cache *next) {
    int64_t now = (int64_t)time(NULL);
    size_t capacity = subject->count + subject->cache.count + 1;
    for (size_t index = 0; index < subject->lineage_count; index++) {
        capacity += subject->lineage[index].count;
    }
    memset(next, 0, sizeof *next);
    snprintf(next->tip, sizeof next->tip, "%s", subject->true_tip);
    snprintf(next->stated, sizeof next->stated, "%s", subject->stated);
    next->stated_known = 1;
    snprintf(next->line, sizeof next->line, "%s", subject->line);
    snprintf(next->root, sizeof next->root, "%s", subject->first_root);
    next->homes = naula_memory_allocate(capacity * sizeof *next->homes);
    next->at = naula_memory_allocate((subject->at_text_count + 1) * sizeof *next->at);
    if (next->homes == NULL || next->at == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (size_t index = 0; index < subject->at_text_count; index++) {
        next->at[index] = naula_memory_duplicate_text(subject->at_texts[index]);
        if (next->at[index] == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        next->at_count++;
    }
    for (size_t index = 0; index < subject->count; index++) {
        if (!subject->candidates[index]->admitted) {
            continue;
        }
        int made = 0;
        naula_status status = admitted_entry(subject, subject->candidates[index], now, &next->homes[next->count], &made);
        next->count += made ? 1u : 0u;
        if (status != NAULA_OK) {
            return status;
        }
    }
    for (size_t entry = 0; entry < subject->cache.count; entry++) {
        const cache_home *kept = &subject->cache.homes[entry];
        if (holds_place(next, kept) || holds_account(next, kept)) {
            continue;
        }
        naula_status status = copy_cache_entry(kept, CACHE_GUARD, &next->homes[next->count++]);
        if (status != NAULA_OK) {
            return status;
        }
    }
    return inherit_lineage(subject, next);
}

/**
 * Whether a first record would drop an account its lineage holds more than one number for: the record holds no number
 * for it, and once it existed the lineage would no longer be read, so the dispute would be forgotten rather than asked.
 */
static int leaves_a_dispute_open(const resolver *subject, const identity_cache *next) {
    if (subject->cache.present) {
        return 0;
    }
    for (size_t index = 0; index < subject->lineage_count; index++) {
        const identity_cache *record = &subject->lineage[index];
        for (size_t entry = 0; entry < record->count; entry++) {
            const cache_home *home = &record->homes[entry];
            if (home->place.kind != NAULA_HOME_PROVIDER || home->account == NULL || holds_account(next, home)) {
                continue;
            }
            naula_home account = account_of(home);
            uint64_t numbers[2];
            if (naula_resolver_lineage_numbers(subject, &account, numbers, 1) > 1) {
                return 1;
            }
        }
    }
    return 0;
}

static int admits_any(const resolver *subject) {
    for (size_t index = 0; index < subject->count; index++) {
        if (subject->candidates[index]->admitted) {
            return 1;
        }
    }
    return 0;
}

static naula_status write_cache(const resolver *subject, naula_resolution *resolution) {
    if (subject->session->cache_directory == NULL || !admits_any(subject)) {
        return NAULA_OK;
    }
    identity_cache next;
    naula_status status = build_cache(subject, &next);
    if (status == NAULA_OK && leaves_a_dispute_open(subject, &next)) {
        snprintf(resolution->cache_problem, sizeof resolution->cache_problem,
                 "the records this at grew from hold different numbers for an account no home here settled, so no "
                 "record of %s is written until a number is accepted",
                 subject->id_text);
        naula_cache_release(&next);
        return NAULA_OK;
    }
    if (status == NAULA_OK && !subject->cache.foreign) {
        status = naula_cache_write(subject->session->cache_directory, subject->hex, subject->anchor, &next,
                                   resolution->cache_problem);
    }
    naula_cache_release(&next);
    return status;
}

/** The cache's own answer: its true tip and the homes admitted at it, none of which this run heard refuse. */
static naula_status answer_stale(const resolver *subject, naula_resolution *resolution) {
    const identity_cache *cache = &subject->cache;
    size_t count = 0;
    for (size_t index = 0; index < cache->count; index++) {
        count += cache->homes[index].state == CACHE_ADMITTED ? 1u : 0u;
    }
    resolution->homes = naula_memory_allocate((count + 1) * sizeof *resolution->homes);
    resolution->repositories = naula_memory_allocate((count + 1) * sizeof *resolution->repositories);
    if (resolution->homes == NULL || resolution->repositories == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(resolution->repositories, 0, (count + 1) * sizeof *resolution->repositories);
    for (size_t index = 0; index < cache->count; index++) {
        if (cache->homes[index].state != CACHE_ADMITTED) {
            continue;
        }
        size_t slot = resolution->home_count;
        resolution->repositories[slot].size = sizeof resolution->repositories[slot];
        if (naula_resolver_copy_place(&cache->homes[index].place, &resolution->homes[slot]) != NAULA_OK) {
            return NAULA_OUT_OF_MEMORY;
        }
        resolution->home_count++;
    }
    snprintf(resolution->true_tip, sizeof resolution->true_tip, "%s", cache->tip);
    resolution->state = NAULA_STALE;
    set_trust_start(resolution, NAULA_START_RECORD);
    return collect_verdicts(subject, resolution);
}

/** The first place of `at` a host can be asked for: an address alone is asked nothing, so it hides no other's answer. */
static const candidate *decisive_home(const resolver *subject) {
    for (size_t index = 0; index < subject->at_count; index++) {
        if (subject->candidates[index]->place.kind != NAULA_HOME_URL) {
            return subject->candidates[index];
        }
    }
    return subject->at_count > 0 ? subject->candidates[0] : NULL;
}

static int is_every_home_gone(const resolver *subject) {
    size_t gone_count = 0;
    for (size_t index = 0; index < subject->at_count; index++) {
        const candidate *home = subject->candidates[index];
        if (home->place.kind != NAULA_HOME_URL && home->reach != REACH_GONE) {
            return 0;
        }
        gone_count += home->reach == REACH_GONE;
    }
    return gone_count > 0;
}

static naula_status status_for(const resolver *subject, const candidate *decisive) {
    if (is_every_home_gone(subject)) {
        return NAULA_NOT_FOUND;
    }
    if (decisive->reach == REACH_UNHEARD) {
        return decisive->failure;
    }
    return NAULA_REFUSED;
}

/** Nothing to start from: decisive_home gives the refusal. */
static naula_status answer_unstarted(const resolver *subject, naula_resolution *resolution, naula_refusal *refusal) {
    naula_status status = collect_verdicts(subject, resolution);
    if (status != NAULA_OK) {
        return status;
    }
    const candidate *decisive = decisive_home(subject);
    if (decisive == NULL || decisive->code[0] == '\0') {
        naula_refuse(refusal, "unresolvable", REFERENCE_FIX, "no home of `at` serves %s", subject->id_text);
        return NAULA_REFUSED;
    }
    char text[PLACE_TEXT_SIZE];
    naula_candidate_text(decisive, text, sizeof text);
    status = status_for(subject, decisive);
    const char *fix = decisive->fix != NULL ? decisive->fix
                                            : (decisive->reach == REACH_UNHEARD ? NETWORK_FIX : HOME_FIX);
    naula_refuse(refusal, decisive->code, fix, "%s: %s", text, decisive->detail);
    return status;
}

/** Two repos of one account serve the id: nothing is admitted on that ground, so the answer is refused. */
static naula_status answer_contested(const resolver *subject, naula_resolution *resolution, naula_refusal *refusal) {
    naula_status status = collect_verdicts(subject, resolution);
    if (status != NAULA_OK) {
        return status;
    }
    for (size_t index = 0; index < subject->count; index++) {
        const candidate *home = subject->candidates[index];
        if (home->known && strcmp(home->code, "id-contested") == 0) {
            char text[PLACE_TEXT_SIZE];
            naula_candidate_text(home, text, sizeof text);
            naula_refuse(refusal, "id-contested", home->fix, "%s: %s", text, home->detail);
            break;
        }
    }
    return NAULA_REFUSED;
}

static naula_status answer(resolver *subject, naula_resolution *resolution, naula_refusal *refusal) {
    if (subject->contested) {
        return answer_contested(subject, resolution, refusal);
    }
    if (subject->true_tip[0] == '\0') {
        if (subject->cache.present) {
            return answer_stale(subject, resolution);
        }
        return answer_unstarted(subject, resolution, refusal);
    }
    naula_status status = naula_custody_walk(subject, refusal);
    if (status == NAULA_REFUSED) {
        naula_status collected = collect_verdicts(subject, resolution);
        return collected == NAULA_OK ? status : collected;
    }
    const naula_repo_file *file = NULL;
    if (status == NAULA_OK && subject->holder != NAULA_NO_CANDIDATE) {
        naula_refusal ignored = naula_resolver_fresh_refusal();
        status = naula_custody_version(subject, subject->holder, subject->true_tip, &file, &ignored);
        status = status == NAULA_OUT_OF_MEMORY ? status : NAULA_OK;
    }
    if (status == NAULA_OK && !subject->contested) {
        status = naula_custody_find_named_sibling(subject, file);
    }
    if (status == NAULA_OK && subject->contested) {
        return answer_contested(subject, resolution, refusal);
    }
    if (status == NAULA_OK) {
        status = naula_custody_classify(subject, file);
    }
    if (status == NAULA_OK && subject->holder == NAULA_NO_CANDIDATE) {
        return subject->cache.present ? answer_stale(subject, resolution)
                                      : answer_unstarted(subject, resolution, refusal);
    }
    if (status == NAULA_OK) {
        status = write_cache(subject, resolution);
    }
    if (status == NAULA_OK) {
        status = collect_verdicts(subject, resolution);
    }
    if (status == NAULA_OK) {
        status = fill_homes(subject, resolution);
    }
    if (status == NAULA_OK) {
        take_file(subject, resolution);
        snprintf(resolution->true_tip, sizeof resolution->true_tip, "%s", subject->true_tip);
        resolution->state = NAULA_CURRENT;
        set_trust_start(resolution, subject->start);
    }
    return status;
}

/** Makes every place of `at` and every home the record admitted known, `at` first and in its order. */
static naula_status know_starting_homes(resolver *subject, const naula_reference *reference) {
    for (size_t place = 0; place < reference->at_count; place++) {
        size_t index = 0;
        naula_status status = naula_resolver_add(subject, &reference->at[place], NULL, &index);
        if (status != NAULA_OK) {
            return status;
        }
        subject->candidates[index]->known = 1;
        subject->candidates[index]->from_at = 1;
    }
    subject->at_count = subject->count;
    for (size_t entry = 0; entry < subject->cache.count; entry++) {
        const cache_home *cached = &subject->cache.homes[entry];
        size_t index = 0;
        if (cached->state != CACHE_ADMITTED) {
            continue;
        }
        naula_status status = naula_resolver_add(subject, &cached->place, cached->account, &index);
        if (status == NAULA_OUT_OF_MEMORY) {
            return status;
        }
        if (status == NAULA_OK) {
            subject->candidates[index]->known = 1;
        }
    }
    return NAULA_OK;
}

static naula_status resolve_online(resolver *subject, const naula_reference *reference, const char *trusted,
                                   naula_resolution *resolution, naula_refusal *refusal) {
    naula_status status = know_starting_homes(subject, reference);
    if (status == NAULA_REFUSED) {
        naula_refuse(refusal, "unverifiable", REFERENCE_FIX, "%s names more places than are weighed", subject->id_text);
        return status;
    }
    if (status == NAULA_OK) {
        status = naula_custody_start(subject, trusted);
    }
    return status == NAULA_OK ? answer(subject, resolution, refusal) : status;
}

static int holds_text(char *const *texts, size_t count, const char *text) {
    for (size_t index = 0; index < count; index++) {
        if (strcmp(texts[index], text) == 0) {
            return 1;
        }
    }
    return 0;
}

/** Whether `other` admitted a place its own `at` holds and this `at` also names. */
static naula_status is_lineage(const resolver *subject, const identity_cache *other, int *lineage) {
    *lineage = 0;
    for (size_t entry = 0; entry < other->count && !*lineage; entry++) {
        if (other->homes[entry].state != CACHE_ADMITTED) {
            continue;
        }
        char *text = naula_place_text(&other->homes[entry].place);
        if (text == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        *lineage = holds_text(other->at, other->at_count, text) &&
                   holds_text(subject->at_texts, subject->at_text_count, text);
        naula_memory_release(text);
    }
    return NAULA_OK;
}

static naula_status keep_lineage(resolver *subject, identity_cache *other) {
    if (subject->lineage_count == subject->lineage_capacity) {
        size_t capacity = subject->lineage_capacity == 0 ? 4 : subject->lineage_capacity * 2;
        identity_cache *grown = naula_memory_reallocate(subject->lineage, capacity * sizeof *grown);
        if (grown == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        subject->lineage = grown;
        subject->lineage_capacity = capacity;
    }
    subject->lineage[subject->lineage_count++] = *other;
    memset(other, 0, sizeof *other);
    return NAULA_OK;
}

/**
 * With no record of this anchor's own, its lineage: the id's records whose stored `at` holds a place that record
 * admitted and that this `at` also names. Nothing else any other consumer wrote is read.
 */
static naula_status read_lineage(resolver *subject) {
    const char *directory = subject->session->cache_directory;
    char **anchors = NULL;
    size_t count = 0;
    if (directory == NULL || subject->cache.present) {
        return NAULA_OK;
    }
    naula_status status = naula_cache_other_anchors(directory, subject->hex, subject->anchor, &anchors, &count);
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        identity_cache other;
        char ignored[NAULA_CACHE_PROBLEM_SIZE] = "";
        int lineage = 0;
        status = naula_cache_read(directory, subject->hex, anchors[index], NULL, 0, &other, ignored);
        if (status == NAULA_OK && other.present) {
            status = is_lineage(subject, &other, &lineage);
        }
        if (status == NAULA_OK && lineage) {
            status = keep_lineage(subject, &other);
        }
        naula_cache_release(&other);
    }
    naula_cache_release_texts(anchors, count);
    return status;
}

static naula_status read_cache(resolver *subject, const naula_reference *reference, naula_resolution *resolution) {
    const char *directory = subject->session->cache_directory;
    naula_status status =
        naula_cache_normal_at(reference->at, reference->at_count, &subject->at_texts, &subject->at_text_count);
    if (status == NAULA_OK) {
        status = naula_cache_anchor(reference->at, reference->at_count, subject->anchor);
    }
    if (status == NAULA_OK) {
        status = naula_cache_read(directory, subject->hex, subject->anchor, subject->at_texts, subject->at_text_count,
                                  &subject->cache, resolution->cache_problem);
    }
    if (status == NAULA_OK) {
        status = read_lineage(subject);
    }
    return status;
}

static naula_status resolve_with(resolver *subject, const naula_reference *reference, const char *trusted,
                                 naula_resolution *resolution, naula_refusal *refusal) {
    naula_status status = read_id(reference->id, subject, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (reference->at_count == 0) {
        naula_refuse(refusal, "invalid_reference", REFERENCE_FIX, "%s names no place to start from",
                     subject->id_text);
        return NAULA_REFUSED;
    }
    status = read_cache(subject, reference, resolution);
    if (status != NAULA_OK) {
        return status;
    }
    if (!subject->session->offline) {
        return resolve_online(subject, reference, trusted, resolution, refusal);
    }
    if (subject->cache.present) {
        return answer_stale(subject, resolution);
    }
    naula_refuse(refusal, "unresolvable", "resolve it once while online", "offline, and no true tip of %s is cached",
                 subject->id_text);
    return NAULA_UNREACHABLE;
}

static void release_resolver(resolver *subject) {
    naula_resolver_release_candidates(subject);
    naula_cache_release(&subject->cache);
    for (size_t index = 0; index < subject->lineage_count; index++) {
        naula_cache_release(&subject->lineage[index]);
    }
    naula_memory_release(subject->lineage);
    naula_cache_release_texts(subject->at_texts, subject->at_text_count);
    for (size_t index = 0; index < subject->version_count; index++) {
        naula_repo_file_release(&subject->versions[index]->file);
        naula_memory_release(subject->versions[index]->bytes);
        naula_memory_release(subject->versions[index]);
    }
    naula_memory_release(subject->versions);
    naula_custody_release_set(&subject->admitted);
    naula_memory_release(subject->verified);
}

naula_status naula_resolve(naula_session *session, const naula_reference *reference, const char *trusted,
                           naula_resolution *resolution, naula_refusal *refusal) {
    if (session == NULL || reference == NULL || resolution == NULL || !covers_resolution(resolution) ||
        !covers_reference(reference)) {
        naula_refuse(refusal, "invalid_reference", REFERENCE_FIX,
                     "a struct is missing or smaller than its first shape");
        return NAULA_REFUSED;
    }
    start_resolution(resolution);
    if (reference->url != NULL || reference->id == NULL) {
        naula_refuse(refusal, reference->url != NULL ? "unverifiable" : "invalid_reference", GIT_READER_FIX,
                     reference->url != NULL ? "a reference by url (%s) is followed only by a reader of git"
                                            : "the reference names no id%s",
                     reference->url != NULL ? reference->url : "");
        return NAULA_REFUSED;
    }
    resolver subject;
    memset(&subject, 0, sizeof subject);
    subject.session = session;
    subject.holder = NAULA_NO_CANDIDATE;
    naula_status status = resolve_with(&subject, reference, trusted, resolution, refusal);
    release_resolver(&subject);
    if (status == NAULA_OUT_OF_MEMORY) {
        naula_resolution_release(resolution);
    }
    return status;
}
