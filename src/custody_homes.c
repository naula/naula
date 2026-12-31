#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "naula/json.h"
#include "naula/memory.h"
#include "resolve_internal.h"

#define LINEAGE_NUMBER_LIMIT 16u
#define CANDIDATE_LIMIT 64u
#define WORKING_BRANCH "development"

naula_refusal naula_resolver_fresh_refusal(void) {
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    return refusal;
}

void naula_candidate_settle(candidate *subject, const char *code, const char *format, ...) {
    va_list arguments;
    snprintf(subject->code, sizeof subject->code, "%s", code);
    va_start(arguments, format);
    vsnprintf(subject->detail, sizeof subject->detail, format, arguments);
    va_end(arguments);
    subject->cause[0] = '\0';
}

void naula_candidate_settle_refused(candidate *subject, const char *code, const char *before,
                                    const naula_refusal *refusal) {
    naula_candidate_settle(subject, code, "%s%s: %s", before, refusal->code, refusal->detail);
    snprintf(subject->cause, sizeof subject->cause, "%s", refusal->code);
}

int naula_resolver_equals_ignoring_case(const char *left, const char *right) {
    if (left == NULL || right == NULL) {
        return left == right;
    }
    for (; *left != '\0' && *right != '\0'; left++, right++) {
        char lower_left = (*left >= 'A' && *left <= 'Z') ? (char)(*left + ('a' - 'A')) : *left;
        char lower_right = (*right >= 'A' && *right <= 'Z') ? (char)(*right + ('a' - 'A')) : *right;
        if (lower_left != lower_right) {
            return 0;
        }
    }
    return *left == *right;
}

/** GitHub's own host may be written or left out; any other provider's home always names its host. */
static const char *normal_host(const char *word, const char *host) {
    if (host != NULL && strcmp(word, "github") == 0 && naula_resolver_equals_ignoring_case(host, "github.com")) {
        return NULL;
    }
    return host;
}

int naula_resolver_same_host(const char *word, const char *left, const char *right) {
    return naula_resolver_equals_ignoring_case(normal_host(word, left), normal_host(word, right));
}

int naula_resolver_same_place(const naula_place *left, const char *left_account, const naula_place *right,
                              const char *right_account) {
    if (left->kind != right->kind) {
        return 0;
    }
    if (left->kind == NAULA_HOME_WEB) {
        return naula_resolver_equals_ignoring_case(left->domain, right->domain);
    }
    if (left->kind == NAULA_HOME_URL) {
        return strcmp(left->url, right->url) == 0;
    }
    return strcmp(left->provider, right->provider) == 0 &&
           naula_resolver_same_host(left->provider, left->host, right->host) && left->number == right->number &&
           (left->number != 0 || naula_resolver_equals_ignoring_case(left_account, right_account));
}

void naula_candidate_text(const candidate *subject, char *out, size_t size) {
    const naula_place *place = &subject->place;
    if (place->kind == NAULA_HOME_WEB) {
        snprintf(out, size, "web:%s", place->domain);
    } else if (place->kind == NAULA_HOME_URL) {
        snprintf(out, size, "%s", place->url);
    } else if (place->number == 0) {
        snprintf(out, size, "%s%s%s account %s", place->provider, place->host == NULL ? "" : "@",
                 place->host == NULL ? "" : place->host, subject->account == NULL ? "" : subject->account);
    } else {
        snprintf(out, size, "%s%s%s:%llu", place->provider, place->host == NULL ? "" : "@",
                 place->host == NULL ? "" : place->host, (unsigned long long)place->number);
    }
}

/** The account a provider answered for the home, else the one it was reached by. */
const char *naula_candidate_account(const candidate *subject) {
    return subject->repository.account != NULL ? subject->repository.account : subject->account;
}

int naula_home_names(const naula_home *home, const candidate *subject) {
    if (subject->place.kind == NAULA_HOME_WEB) {
        return home->kind == NAULA_HOME_WEB && naula_resolver_equals_ignoring_case(home->domain, subject->place.domain);
    }
    const char *account = naula_candidate_account(subject);
    if (subject->place.kind != NAULA_HOME_PROVIDER || account == NULL) {
        return 0;
    }
    return home->kind == NAULA_HOME_PROVIDER && strcmp(home->provider, subject->place.provider) == 0 &&
           naula_resolver_same_host(home->provider, home->host, subject->place.host) &&
           naula_resolver_equals_ignoring_case(home->account, account);
}

static char *copy_text(const char *text) {
    return text == NULL ? NULL : naula_memory_duplicate_text(text);
}

naula_status naula_resolver_copy_place(const naula_place *from, naula_place *to) {
    memset(to, 0, sizeof *to);
    to->size = sizeof *to;
    to->kind = from->kind;
    to->number = from->number;
    to->provider = copy_text(from->provider);
    to->host = copy_text(from->host);
    to->domain = copy_text(from->domain);
    to->url = copy_text(from->url);
    if ((from->provider != NULL && to->provider == NULL) || (from->host != NULL && to->host == NULL) ||
        (from->domain != NULL && to->domain == NULL) || (from->url != NULL && to->url == NULL)) {
        naula_place_release(to);
        return NAULA_OUT_OF_MEMORY;
    }
    return NAULA_OK;
}

static void release_candidate(candidate *subject) {
    naula_place_release(&subject->place);
    naula_memory_release(subject->account);
    naula_repository_release(&subject->repository);
    naula_memory_release(subject->branch);
    for (size_t index = 0; index < subject->document_home_count; index++) {
        naula_home_release(&subject->document_homes[index]);
    }
    naula_memory_release(subject->document_homes);
    naula_memory_release(subject->pending_account);
    naula_memory_release(subject->walked);
    naula_memory_release(subject);
}

static naula_status new_candidate(const naula_place *place, const char *account, candidate **made) {
    candidate *subject = naula_memory_allocate(sizeof *subject);
    *made = NULL;
    if (subject == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    memset(subject, 0, sizeof *subject);
    subject->repository.size = sizeof subject->repository;
    subject->holds_id = -1;
    if (naula_resolver_copy_place(place, &subject->place) != NAULA_OK) {
        naula_memory_release(subject);
        return NAULA_OUT_OF_MEMORY;
    }
    if (place->kind == NAULA_HOME_PROVIDER && place->number == 0) {
        subject->account = copy_text(account);
        if (subject->account == NULL) {
            release_candidate(subject);
            return NAULA_OUT_OF_MEMORY;
        }
    }
    *made = subject;
    return NAULA_OK;
}

naula_status naula_resolver_add(resolver *subject, const naula_place *place, const char *account, size_t *index) {
    for (size_t existing = 0; existing < subject->count; existing++) {
        const candidate *other = subject->candidates[existing];
        if (naula_resolver_same_place(&other->place, other->account, place, account)) {
            *index = existing;
            return NAULA_OK;
        }
    }
    if (subject->count >= CANDIDATE_LIMIT) {
        return NAULA_REFUSED;
    }
    if (subject->count == subject->capacity) {
        size_t capacity = subject->capacity == 0 ? 8 : subject->capacity * 2;
        candidate **grown = naula_memory_reallocate(subject->candidates, capacity * sizeof *grown);
        if (grown == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        subject->candidates = grown;
        subject->capacity = capacity;
    }
    candidate *made = NULL;
    naula_status status = new_candidate(place, account, &made);
    if (status != NAULA_OK) {
        return status;
    }
    subject->candidates[subject->count] = made;
    *index = subject->count++;
    return NAULA_OK;
}

void naula_resolver_release_candidates(resolver *subject) {
    for (size_t index = 0; index < subject->count; index++) {
        release_candidate(subject->candidates[index]);
    }
    naula_memory_release(subject->candidates);
    subject->candidates = NULL;
    subject->count = 0;
    subject->capacity = 0;
}

static int refused_as(const naula_refusal *refusal, const char *code) {
    return strcmp(refusal->code, code) == 0;
}

/** @implNote A host answers not found for a private repo the credential cannot read, as it does for one that is gone. */
static int hides_the_home(naula_status status, const naula_refusal *refusal) {
    return status == NAULA_NOT_FOUND ||
           (status == NAULA_REFUSED && (refused_as(refusal, "token_needed") || refused_as(refusal, "forbidden") ||
                                        refused_as(refusal, "forbidden_or_rate_limited")));
}

/**
 * Settles a failed read: gone is dead, a timeout or an unreachable host is unheard and never dead, and a refused read
 * keeps the reader's own fix.
 */
static naula_status settle_failure(candidate *subject, naula_status status, const naula_refusal *refusal) {
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    subject->failure = status;
    subject->hidden = hides_the_home(status, refusal);
    subject->spent = refused_as(refusal, "rate_limited");
    if (status == NAULA_NOT_FOUND) {
        subject->reach = REACH_GONE;
        naula_candidate_settle_refused(subject, "dead-skipped", "", refusal);
    } else if (status == NAULA_TIMED_OUT || status == NAULA_UNREACHABLE) {
        subject->reach = REACH_UNHEARD;
        naula_candidate_settle_refused(subject, "home-unheard", "", refusal);
    } else {
        subject->reach = REACH_REFUSED;
        naula_candidate_settle_refused(subject, "unverifiable", "", refusal);
        subject->fix = refusal->fix;
    }
    return NAULA_OK;
}

/** Whether a reader's failure was only that a branch or commit is missing. */
static int is_missing(naula_status status, const naula_refusal *refusal) {
    return status == NAULA_REFUSED &&
           (refused_as(refusal, "missing_commit_or_ref") || refused_as(refusal, "missing_commit"));
}

/**
 * The tip of the home's working branch: `development`, or the default branch only where there is no development
 * branch, so a stale default branch never speaks for the home.
 */
static naula_status read_tip(resolver *subject, candidate *home) {
    const naula_history *history = &subject->session->history;
    naula_refusal refusal = naula_resolver_fresh_refusal();
    naula_commit found;
    memset(&found, 0, sizeof found);
    found.size = sizeof found;
    const char *branch = WORKING_BRANCH;
    naula_status status = history->commit(history->context, &home->place, branch, &found, &refusal);
    const char *fallback = home->repository.default_branch;
    if (is_missing(status, &refusal) && fallback != NULL && strcmp(fallback, WORKING_BRANCH) != 0) {
        branch = fallback;
        refusal = naula_resolver_fresh_refusal();
        status = history->commit(history->context, &home->place, branch, &found, &refusal);
    }
    if (is_missing(status, &refusal)) {
        home->reach = REACH_REFUSED;
        naula_candidate_settle(home, "not-in-history", "it has no working branch to serve");
        return NAULA_OK;
    }
    if (status != NAULA_OK) {
        return settle_failure(home, status, &refusal);
    }
    home->branch = copy_text(branch);
    if (home->branch == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    snprintf(home->tip, sizeof home->tip, "%s", found.id);
    home->reach = REACH_HEARD;
    return NAULA_OK;
}

static naula_status read_provider_home(resolver *subject, candidate *home) {
    naula_refusal refusal = naula_resolver_fresh_refusal();
    const naula_provider *provider = naula_providers_find(subject->session->providers, home->place.provider, &refusal);
    if (provider == NULL) {
        home->reach = REACH_GONE;
        naula_candidate_settle(home, "dead-skipped", "no provider is installed for %s", home->place.provider);
        home->fix = NAULA_UNKNOWN_PROVIDER_FIX;
        return NAULA_OK;
    }
    const char *token = naula_session_token(subject->session, home->place.provider, home->place.host);
    naula_status status = provider->lookup(provider->context, home->place.host, home->place.number, token,
                                           &home->repository, &refusal);
    if (status != NAULA_OK) {
        return settle_failure(home, status, &refusal);
    }
    if (home->repository.number != home->place.number) {
        home->reach = REACH_REFUSED;
        naula_candidate_settle(home, "number-changed", "its provider answered repository %llu",
                               (unsigned long long)home->repository.number);
        return NAULA_OK;
    }
    return read_tip(subject, home);
}

static naula_status read_document_homes(candidate *home, const cJSON *list) {
    int count = cJSON_GetArraySize(list);
    home->document_homes = count > 0 ? naula_memory_allocate((size_t)count * sizeof *home->document_homes) : NULL;
    if (count > 0 && home->document_homes == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    for (const cJSON *item = list->child; item != NULL; item = item->next) {
        naula_home *next = &home->document_homes[home->document_home_count];
        memset(next, 0, sizeof *next);
        next->size = sizeof *next;
        naula_refusal refusal = naula_resolver_fresh_refusal();
        naula_status status = cJSON_IsObject(item) ? naula_home_from_json(item, next, &refusal) : NAULA_REFUSED;
        if (status == NAULA_OUT_OF_MEMORY) {
            return status;
        }
        if (status == NAULA_OK) {
            home->document_home_count++;
        }
    }
    return NAULA_OK;
}

/** A web home serves no commits: what it serves is the identity document, whose homes are read as it states them. */
static naula_status read_web_home(resolver *subject, candidate *home) {
    naula_refusal refusal = naula_resolver_fresh_refusal();
    uint8_t *bytes = NULL;
    size_t length = 0;
    naula_status status = naula_web_document(home->place.domain, subject->hex, &bytes, &length, &refusal);
    if (status == NAULA_MALFORMED || (status == NAULA_REFUSED && refused_as(&refusal, "document_for_another_id"))) {
        home->reach = REACH_REFUSED;
        naula_candidate_settle(home, "unverifiable", "the domain serves no identity document for this id: %s",
                               refusal.detail);
        return NAULA_OK;
    }
    if (status != NAULA_OK) {
        return settle_failure(home, status, &refusal);
    }
    cJSON *json = NULL;
    const char *reason = NULL;
    status = naula_json_parse(bytes, length, &json, &reason);
    naula_memory_release(bytes);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    const cJSON *list = json == NULL ? NULL : cJSON_GetObjectItemCaseSensitive(json, "homes");
    int listed = cJSON_IsArray(list);
    status = listed ? read_document_homes(home, list) : NAULA_OK;
    cJSON_Delete(json);
    if (status != NAULA_OK) {
        return status;
    }
    if (!listed) {
        home->reach = REACH_REFUSED;
        naula_candidate_settle(home, "unverifiable", "the domain's identity document lists no homes");
        return NAULA_OK;
    }
    home->reach = REACH_HEARD;
    home->holds_id = 1;
    return NAULA_OK;
}

naula_status naula_resolver_read_home(resolver *subject, size_t index) {
    candidate *home = subject->candidates[index];
    if (home->reach != REACH_UNREAD) {
        return NAULA_OK;
    }
    if (home->place.kind == NAULA_HOME_WEB) {
        return read_web_home(subject, home);
    }
    if (home->place.kind == NAULA_HOME_PROVIDER && home->place.number != 0) {
        return read_provider_home(subject, home);
    }
    home->reach = REACH_REFUSED;
    if (home->place.kind == NAULA_HOME_URL) {
        naula_candidate_settle(home, "unverifiable", "a %s home cannot be read without git",
                               strncmp(home->place.url, "ssh://", 6) == 0 ? "ssh" : "url");
    } else if (home->code[0] == '\0') {
        naula_candidate_settle(home, "unverifiable", "no number was ever learned for %s account %s",
                               home->place.provider, home->account == NULL ? "" : home->account);
    }
    return NAULA_OK;
}

naula_status naula_resolver_holds_id(resolver *subject, size_t index, int *holds) {
    candidate *home = subject->candidates[index];
    *holds = 0;
    if (home->holds_id >= 0 || home->reach != REACH_HEARD) {
        *holds = home->holds_id > 0;
        return NAULA_OK;
    }
    const naula_history *history = &subject->session->history;
    naula_refusal refusal = naula_resolver_fresh_refusal();
    int contained = 0;
    naula_status status =
        history->contains(history->context, &home->place, home->tip, subject->hex, &contained, &refusal);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    home->holds_id = status == NAULA_OK && contained;
    *holds = home->holds_id;
    return NAULA_OK;
}

static int guards_account(const cache_home *cached, const naula_home *home) {
    return cached->place.kind == NAULA_HOME_PROVIDER && strcmp(cached->place.provider, home->provider) == 0 &&
           naula_resolver_same_host(home->provider, cached->place.host, home->host) &&
           naula_resolver_equals_ignoring_case(cached->account, home->account);
}

/** The entries of `record` for a stated account: 0 none, 1 all one `number`, 2 more than one number. */
static int record_number(const identity_cache *record, const naula_home *home, uint64_t *number) {
    int found = 0;
    for (size_t index = 0; index < record->count; index++) {
        const cache_home *cached = &record->homes[index];
        if (!guards_account(cached, home)) {
            continue;
        }
        if (found && cached->place.number != *number) {
            return 2;
        }
        *number = cached->place.number;
        found = 1;
    }
    return found;
}

size_t naula_resolver_lineage_numbers(const resolver *subject, const naula_home *home, uint64_t *numbers,
                                      size_t capacity) {
    size_t count = 0;
    for (size_t index = 0; index < subject->lineage_count; index++) {
        const identity_cache *record = &subject->lineage[index];
        for (size_t entry = 0; entry < record->count; entry++) {
            const cache_home *cached = &record->homes[entry];
            if (!guards_account(cached, home)) {
                continue;
            }
            size_t seen = 0;
            while (seen < count && seen < capacity && numbers[seen] != cached->place.number) {
                seen++;
            }
            if (seen < count) {
                continue;
            }
            if (count == capacity) {
                return capacity + 1;
            }
            numbers[count++] = cached->place.number;
        }
    }
    return count;
}

/**
 * The number a stated account was admitted at: this anchor's own record's, its admitted home before its guards,
 * or with none, the one number its lineage holds. The lineage is fixed before any home is weighed, and its numbers
 * refuse a different number for the whole run. `disagree` is set when the record's guards or the lineage's records
 * hold more than one number for the account, which only the session can settle.
 */
static int cache_number(const resolver *subject, const naula_home *home, uint64_t *number, int *disagree) {
    *disagree = 0;
    if (subject->cache.present) {
        for (size_t index = 0; index < subject->cache.count; index++) {
            const cache_home *cached = &subject->cache.homes[index];
            if (guards_account(cached, home) && cached->state == CACHE_ADMITTED) {
                *number = cached->place.number;
                return 1;
            }
        }
        int holds = record_number(&subject->cache, home, number);
        *disagree = holds == 2;
        return holds != 0;
    }
    uint64_t numbers[LINEAGE_NUMBER_LIMIT];
    size_t count = naula_resolver_lineage_numbers(subject, home, numbers, LINEAGE_NUMBER_LIMIT);
    if (count == 1) {
        *number = numbers[0];
    }
    *disagree = count > 1;
    return count != 0;
}

/** A home already heard whose provider answers the stated account for it, and that holds the id. */
static naula_status heard_number(resolver *subject, const naula_home *home, uint64_t *number) {
    *number = 0;
    for (size_t index = 0; index < subject->count && *number == 0; index++) {
        const candidate *other = subject->candidates[index];
        if (other->reach != REACH_HEARD || other->place.kind != NAULA_HOME_PROVIDER || !naula_home_names(home, other)) {
            continue;
        }
        int holds = 0;
        naula_status status = naula_resolver_holds_id(subject, index, &holds);
        if (status != NAULA_OK) {
            return status;
        }
        *number = holds ? other->place.number : 0;
    }
    return NAULA_OK;
}

static naula_place home_place(const naula_home *home, uint64_t number) {
    naula_place place;
    memset(&place, 0, sizeof place);
    place.size = sizeof place;
    place.kind = home->kind;
    place.provider = home->provider;
    place.host = home->host;
    place.number = number;
    place.domain = home->domain;
    place.url = home->url;
    return place;
}

/**
 * The candidate a stated home names, made known. `index` is NAULA_NO_CANDIDATE past the candidate limit. A home
 * settled here (`code` set) is not read again.
 */
static naula_status note_home(resolver *subject, const naula_home *home, uint64_t number, const char *code,
                              const char *detail, size_t *index) {
    naula_place place = home_place(home, number);
    naula_status status = naula_resolver_add(subject, &place, home->account, index);
    if (status == NAULA_REFUSED) {
        *index = NAULA_NO_CANDIDATE;
        return NAULA_OK;
    }
    if (status != NAULA_OK) {
        return status;
    }
    candidate *noted = subject->candidates[*index];
    noted->known = 1;
    if (code != NULL && noted->reach == REACH_UNREAD) {
        noted->reach = REACH_REFUSED;
        naula_candidate_settle(noted, code, "%s", detail);
    }
    return NAULA_OK;
}

/**
 * Asks the session to take `found` for an account the lineage holds other numbers for, once per lineage number that
 * differs from it and once per run, however many versions state the account; `accepted` only when every one was
 * accepted. Only a lineage of a new `at` is asked: a number that differs from this anchor's own record is the
 * re-registration itself, and is refused without asking.
 */
static naula_status ask_for_the_number(resolver *subject, const naula_home *home, uint64_t found, int *accepted) {
    uint64_t numbers[LINEAGE_NUMBER_LIMIT];
    const naula_session *session = subject->session;
    *accepted = 0;
    if (subject->cache.present || found == 0 || session->accept_number == NULL) {
        return NAULA_OK;
    }
    for (size_t index = 0; index < subject->answer_count; index++) {
        const number_answer *answer = &subject->answers[index];
        const char *host = answer->host[0] == '\0' ? NULL : answer->host;
        if (answer->found == found && strcmp(answer->provider, home->provider) == 0 &&
            naula_resolver_same_host(home->provider, host, home->host) &&
            naula_resolver_equals_ignoring_case(answer->account, home->account)) {
            *accepted = answer->accepted;
            return NAULA_OK;
        }
    }
    size_t count = naula_resolver_lineage_numbers(subject, home, numbers, LINEAGE_NUMBER_LIMIT);
    if (count > LINEAGE_NUMBER_LIMIT || subject->answer_count == NAULA_NUMBER_ANSWER_LIMIT) {
        return NAULA_OK;
    }
    int every = 1;
    for (size_t index = 0; index < count; index++) {
        if (numbers[index] != found &&
            !session->accept_number(session->context, subject->id_text, home, numbers[index], found)) {
            every = 0;
        }
    }
    number_answer *remembered = &subject->answers[subject->answer_count++];
    snprintf(remembered->provider, sizeof remembered->provider, "%s", home->provider);
    snprintf(remembered->host, sizeof remembered->host, "%s", home->host == NULL ? "" : home->host);
    snprintf(remembered->account, sizeof remembered->account, "%s", home->account);
    remembered->found = found;
    remembered->accepted = every;
    *accepted = every;
    return NAULA_OK;
}

static naula_status find_number(resolver *subject, const naula_provider *provider, const naula_home *home,
                                const char *name, uint64_t *found, naula_refusal *refusal) {
    *found = 0;
    if (name == NULL) {
        naula_refuse(refusal, "name-unknown", "state the repo's name", "the version states no name to find it by");
        return NAULA_REFUSED;
    }
    naula_status status = provider->find(provider->context, home->host, home->account, name,
                                         naula_session_token(subject->session, home->provider, home->host), found,
                                         refusal);
    if (status != NAULA_OK) {
        *found = 0;
    }
    return status;
}

static naula_status settle_disputed(resolver *subject, const naula_home *home, const char *name, uint64_t found,
                                    size_t *index) {
    char detail[NAULA_RESOLVE_DETAIL_SIZE];
    size_t noted = 0;
    if (found != 0) {
        snprintf(detail, sizeof detail, "the records %s/%s was admitted in before hold different numbers",
                 home->account, name);
        naula_status status = note_home(subject, home, found, "number-changed", detail, &noted);
        if (status != NAULA_OK) {
            return status;
        }
    }
    snprintf(detail, sizeof detail,
             "the records this at grew from hold different numbers for %s account %s, and none was accepted",
             home->provider, home->account);
    naula_status status = note_home(subject, home, 0, "number-disputed", detail, index);
    if (status == NAULA_OK && *index != NAULA_NO_CANDIDATE) {
        subject->candidates[*index]->fix = NAULA_NUMBER_FIX;
    }
    return status;
}

/**
 * The candidate of a provider home a version states by account, named `name` there: the number this anchor's record
 * holds for the account, confirmed or kept as a guard, else the number of a home already heard under that account,
 * else the one its provider finds. A number found that differs from the recorded one is refused as `number-changed`,
 * so a re-registered account never stands in for the home it replaced. `missing` is set when the provider finds no
 * repository there, which a pending move explains (spec 7.2); the candidate answered then has number 0.
 */
static naula_status stated_provider_home(resolver *subject, const naula_home *home, const char *name, size_t *index,
                                         int *missing) {
    char detail[NAULA_RESOLVE_DETAIL_SIZE];
    *missing = 0;
    const naula_provider *provider = naula_providers_find(subject->session->providers, home->provider, NULL);
    if (provider == NULL) {
        snprintf(detail, sizeof detail, "no provider is installed for %s", home->provider);
        naula_status status = note_home(subject, home, 0, "dead-skipped", detail, index);
        if (status == NAULA_OK && *index != NAULA_NO_CANDIDATE) {
            subject->candidates[*index]->fix = NAULA_UNKNOWN_PROVIDER_FIX;
        }
        return status;
    }
    uint64_t cached = 0;
    uint64_t number = 0;
    int disagree = 0;
    int known = cache_number(subject, home, &cached, &disagree);
    naula_status status = known ? NAULA_OK : heard_number(subject, home, &number);
    if (status != NAULA_OK || number != 0) {
        return status == NAULA_OK ? note_home(subject, home, number, NULL, NULL, index) : status;
    }
    uint64_t found = 0;
    naula_refusal refusal = naula_resolver_fresh_refusal();
    status = find_number(subject, provider, home, name, &found, &refusal);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (status != NAULA_OK && !known) {
        snprintf(detail, sizeof detail, "%s account %s could not be searched: %.120s", home->provider, home->account,
                 refusal.detail);
        int unheard = status == NAULA_TIMED_OUT || status == NAULA_UNREACHABLE;
        return note_home(subject, home, 0, unheard ? "home-unheard" : "unverifiable", detail, index);
    }
    if (known && disagree) {
        int accepted = 0;
        status = ask_for_the_number(subject, home, found, &accepted);
        if (status != NAULA_OK) {
            return status;
        }
        return accepted ? note_home(subject, home, found, NULL, NULL, index)
                        : settle_disputed(subject, home, name, found, index);
    }
    if (known) {
        if (found != 0 && found != cached) {
            size_t refused = 0;
            snprintf(detail, sizeof detail, "%s/%s is repository %llu now, not %llu as admitted before", home->account,
                     name, (unsigned long long)found, (unsigned long long)cached);
            status = note_home(subject, home, found, "number-changed", detail, &refused);
            if (status != NAULA_OK) {
                return status;
            }
        }
        return note_home(subject, home, cached, NULL, NULL, index);
    }
    if (found == 0) {
        *missing = 1;
        snprintf(detail, sizeof detail, "no repository %s is under %s, and none was admitted there before", name,
                 home->account);
        return note_home(subject, home, 0, "unverifiable", detail, index);
    }
    return note_home(subject, home, found, NULL, NULL, index);
}

naula_status naula_resolver_stated_home(resolver *subject, const naula_home *home, const char *name, size_t *index,
                                        int *missing) {
    *missing = 0;
    *index = NAULA_NO_CANDIDATE;
    if (home->kind == NAULA_HOME_PROVIDER) {
        return stated_provider_home(subject, home, name, index, missing);
    }
    return note_home(subject, home, 0, NULL, NULL, index);
}

naula_status naula_resolver_check_fork(resolver *subject, size_t index, int *copy) {
    candidate *home = subject->candidates[index];
    *copy = 0;
    if (home->place.kind != NAULA_HOME_PROVIDER || home->repository.fork_parent == 0) {
        return NAULA_OK;
    }
    naula_place parent = home->place;
    parent.number = home->repository.fork_parent;
    size_t parent_index = 0;
    naula_status status = naula_resolver_add(subject, &parent, NULL, &parent_index);
    if (status == NAULA_REFUSED) {
        return NAULA_OK;
    }
    if (status == NAULA_OK) {
        status = naula_resolver_read_home(subject, parent_index);
    }
    int holds = 0;
    if (status == NAULA_OK) {
        status = naula_resolver_holds_id(subject, parent_index, &holds);
    }
    if (status == NAULA_OK && holds) {
        char text[160];
        naula_candidate_text(subject->candidates[parent_index], text, sizeof text);
        *copy = 1;
        home->reach = REACH_REFUSED;
        naula_candidate_settle(home, "copy-of", "it is a fork of %s, which serves this id", text);
    }
    return status;
}

naula_status naula_resolver_account_is_empty(resolver *subject, const naula_home *home, const char *name, int *empty) {
    *empty = 0;
    uint64_t cached = 0;
    int disagree = 0;
    const naula_provider *provider = naula_providers_find(subject->session->providers, home->provider, NULL);
    if (provider == NULL || name == NULL || cache_number(subject, home, &cached, &disagree)) {
        return NAULA_OK;
    }
    uint64_t found = 0;
    naula_refusal refusal = naula_resolver_fresh_refusal();
    naula_status status = find_number(subject, provider, home, name, &found, &refusal);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    *empty = status == NAULA_OK && found == 0;
    return NAULA_OK;
}
