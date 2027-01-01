#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "forge_common.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "download/fetch.h"
#include "naula/json.h"
#include "naula/memory.h"
#include "repository_internal.h"
#include "shape.h"

#define URL_SIZE 2048
#define DEADLINE_MILLISECONDS 30000u
#define TOKEN_LIMIT 512u
#define AUTHORIZATION_SIZE (TOKEN_LIMIT + 16u)
#define COMMIT_HEX_MINIMUM 7u
#define COMMIT_HEX_MAXIMUM 64u
#define JSON_CONTENT_TYPE "application/json"
#define REFUSAL_TEXT_LIMIT 2048u

void naula_forge_reply_release(forge_reply *reply) {
    naula_memory_release(reply->body);
    naula_memory_release(reply->etag);
    naula_memory_release(reply->scopes);
    memset(reply, 0, sizeof *reply);
}

static int is_token_text(const char *token) {
    size_t length = strlen(token);
    if (length == 0 || length > TOKEN_LIMIT) {
        return 0;
    }
    for (size_t index = 0; index < length; index++) {
        unsigned char character = (unsigned char)token[index];
        if (character <= 0x20 || character >= 0x7F) {
            return 0;
        }
    }
    return 1;
}

int naula_forge_is_host_text(const char *host) {
    size_t length = strlen(host);
    if (length == 0 || length > 255) {
        return 0;
    }
    for (size_t index = 0; index < length; index++) {
        char character = host[index];
        int allowed = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
                      (character >= '0' && character <= '9') || character == '.' || character == '-' ||
                      character == ':';
        if (!allowed) {
            return 0;
        }
    }
    return 1;
}

static int is_name_character(char character) {
    return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
           (character >= '0' && character <= '9') || character == '.' || character == '_' || character == '-';
}

int naula_forge_is_name_segment(const char *text) {
    size_t length = strlen(text);
    if (length == 0 || strcmp(text, ".") == 0 || strcmp(text, "..") == 0) {
        return 0;
    }
    for (size_t index = 0; index < length; index++) {
        if (!is_name_character(text[index])) {
            return 0;
        }
    }
    return 1;
}

int naula_forge_is_commit_text(const char *text) {
    size_t length = strlen(text);
    if (length < COMMIT_HEX_MINIMUM || length > COMMIT_HEX_MAXIMUM) {
        return 0;
    }
    for (size_t index = 0; index < length; index++) {
        char character = text[index];
        if (!((character >= '0' && character <= '9') || (character >= 'a' && character <= 'f'))) {
            return 0;
        }
    }
    return 1;
}

int naula_forge_is_whole_commit(const char *text) {
    size_t length = text == NULL ? 0 : strlen(text);
    return (length == 40 || length == 64) && strspn(text, "0123456789abcdef") == length;
}

int naula_forge_equals_ignoring_case(const char *left, const char *right) {
    for (; *left != '\0' && *right != '\0'; left++, right++) {
        if (*left != *right && !(((*left | 0x20) == (*right | 0x20)) && ((*left | 0x20) >= 'a' && (*left | 0x20) <= 'z'))) {
            return 0;
        }
    }
    return *left == *right;
}

size_t naula_forge_encode_text(const char *text, int keep_slash, char *out, size_t capacity) {
    static const char hex[] = "0123456789ABCDEF";
    size_t length = 0;
    for (const unsigned char *at = (const unsigned char *)text; *at != '\0'; at++) {
        int plain = (*at >= 'a' && *at <= 'z') || (*at >= 'A' && *at <= 'Z') || (*at >= '0' && *at <= '9') ||
                    *at == '-' || *at == '.' || *at == '_' || *at == '~' || (keep_slash && *at == '/');
        if (length + 3 >= capacity) {
            return 0;
        }
        if (plain) {
            out[length++] = (char)*at;
        } else {
            out[length++] = '%';
            out[length++] = hex[*at >> 4];
            out[length++] = hex[*at & 0x0F];
        }
    }
    out[length] = '\0';
    return length + 1;
}

naula_status naula_forge_refuse_input(const forge_flavor *flavor, naula_refusal *refusal, const char *what) {
    naula_refuse(refusal, "invalid_request", "pass a value the provider can address", "%s: %s is not usable",
                 flavor->label, what);
    return NAULA_REFUSED;
}

naula_status naula_forge_refuse_malformed(const forge_flavor *flavor, naula_refusal *refusal, const char *what) {
    naula_refuse(refusal, "malformed_answer", flavor->host_fix, "%s answered %s", flavor->label, what);
    return NAULA_MALFORMED;
}

naula_status naula_forge_refuse_unsupported(const forge_flavor *flavor, naula_refusal *refusal, const char *operation,
                                            const char *fix) {
    naula_refuse(refusal, "unsupported_operation", fix, "the %s provider does not support %s", flavor->label,
                 operation);
    return NAULA_REFUSED;
}

/** The response headers naula reads by name: forge_rate_limit_of takes the first three in this order. */
static const char *const read_header_names[] = {"X-RateLimit-Remaining", "X-RateLimit-Reset", "Retry-After",
                                                "X-OAuth-Scopes", "Link", NULL};
#define SCOPES_HEADER 3u
#define LINK_HEADER 4u

/**
 * What an answer said of the caller's request budget: `remaining`, `reset` (seconds since 1970, UTC) and
 * `retry_after` (seconds), each -1 for a header the answer did not send or that is no whole number.
 */
typedef struct forge_rate_limit {
    int64_t remaining;
    int64_t reset;
    int64_t retry_after;
} forge_rate_limit;

static int64_t whole_number(const char *value) {
    if (value == NULL) {
        return -1;
    }
    size_t length = strlen(value);
    while (length > 0 && (value[0] == ' ' || value[0] == '\t')) {
        value++;
        length--;
    }
    while (length > 0 && (value[length - 1] == ' ' || value[length - 1] == '\t')) {
        length--;
    }
    if (length == 0 || length > 18) {
        return -1;
    }
    int64_t number = 0;
    for (size_t index = 0; index < length; index++) {
        if (value[index] < '0' || value[index] > '9') {
            return -1;
        }
        number = number * 10 + (value[index] - '0');
    }
    return number;
}

static const char *header_value(const download_answer *answer, size_t index) {
    return answer->header_values != NULL && index < answer->header_count ? answer->header_values[index] : NULL;
}

static forge_rate_limit forge_rate_limit_of(const download_answer *answer) {
    forge_rate_limit limit;
    limit.remaining = whole_number(header_value(answer, 0));
    limit.reset = whole_number(header_value(answer, 1));
    limit.retry_after = whole_number(header_value(answer, 2));
    return limit;
}

/** Whether the answer's headers say the caller's request budget is spent, or ask it to wait before asking again. */
static int budget_is_spent(const forge_rate_limit *limit) {
    return limit->remaining == 0 || limit->retry_after >= 0;
}

/**
 * When the host answers again: `reset` as a UTC time, else `retry_after` seconds from now, else unknown. With budget left
 * it is another limit that was met, and `reset` says nothing of that one.
 */
static void describe_reset(const forge_rate_limit *limit, char *out, size_t capacity) {
    time_t reset = limit->reset >= 0 && limit->remaining <= 0 ? (time_t)limit->reset : (time_t)-1;
    if (reset == (time_t)-1 && limit->retry_after >= 0) {
        reset = time(NULL) + (time_t)limit->retry_after;
    }
    struct tm parts;
#if defined(_WIN32)
    int known = reset != (time_t)-1 && gmtime_s(&parts, &reset) == 0;
#else
    int known = reset != (time_t)-1 && gmtime_r(&reset, &parts) != NULL;
#endif
    if (!known || strftime(out, capacity, "at %Y-%m-%dT%H:%M:%SZ", &parts) == 0) {
        snprintf(out, capacity, "at a time the host did not say");
    }
}

/** The length of `url` up to its path. The path may name an account, and a budget is the host's as a whole. */
static int host_length(const char *url) {
    const char *name = strstr(url, "://");
    size_t before = name == NULL ? 0 : (size_t)(name - url) + 3;
    return (int)(before + strcspn(url + before, "/"));
}

static naula_status refuse_rate_limited(const forge_flavor *flavor, const forge_rate_limit *limit, const char *url,
                                        naula_refusal *refusal) {
    char reset[64];
    describe_reset(limit, reset, sizeof reset);
    naula_refuse(refusal, "rate_limited", "wait for the host's rate limit to reset, then try again",
                 "%s is rate limiting this caller at %.*s; its request budget resets %s", flavor->label, host_length(url),
                 url, reset);
    return NAULA_REFUSED;
}

/**
 * What arrived of an answer: the whole body of a success, or what a 403 says first, since only its text tells GitHub's
 * secondary limit from a refused token where neither the budget nor `Retry-After` does. No other status is read.
 */
typedef struct forge_body {
    uint8_t *bytes;
    size_t length;
    size_t capacity;
    long status;
    int out_of_memory;
} forge_body;

static int is_success(long status) {
    return status >= 200 && status <= 299;
}

static download_verdict take_head(void *context, long status, const char *const *header_values, size_t header_count) {
    forge_body *body = context;
    (void)header_values;
    (void)header_count;
    body->status = status;
    return is_success(status) || status == 403 || status == 304 ? DOWNLOAD_CONTINUE : DOWNLOAD_STOP;
}

/** The status decides, whatever kept the rest of the answer from being read. */
static int is_refused(long status) {
    return status != 0 && status != 304 && !is_success(status);
}

static int make_room(forge_body *body, size_t length) {
    if (length > (size_t)-1 - body->length) {
        return 0;
    }
    size_t wanted = body->length + length;
    size_t capacity = body->capacity == 0 ? 4096 : body->capacity;
    while (capacity < wanted) {
        capacity = capacity > (size_t)-1 / 2 ? wanted : capacity * 2;
    }
    if (body->bytes != NULL && capacity == body->capacity) {
        return 1;
    }
    uint8_t *grown = naula_memory_reallocate(body->bytes, capacity);
    if (grown == NULL) {
        return 0;
    }
    body->bytes = grown;
    body->capacity = capacity;
    return 1;
}

static download_verdict take_bytes(void *context, const uint8_t *bytes, size_t length) {
    forge_body *body = context;
    size_t room = is_success(body->status) ? length : REFUSAL_TEXT_LIMIT - body->length;
    size_t taken = length < room ? length : room;
    if (!make_room(body, taken)) {
        body->out_of_memory = 1;
        return DOWNLOAD_STOP;
    }
    memcpy(body->bytes + body->length, bytes, taken);
    body->length += taken;
    return is_success(body->status) || body->length < REFUSAL_TEXT_LIMIT ? DOWNLOAD_CONTINUE : DOWNLOAD_STOP;
}

static int body_says(const forge_body *body, const char *words) {
    size_t length = strlen(words);
    for (size_t start = 0; start + length <= body->length; start++) {
        size_t index = 0;
        while (index < length && (body->bytes[start + index] | 0x20) == (uint8_t)(words[index] | 0x20)) {
            index++;
        }
        if (index == length) {
            return 1;
        }
    }
    return 0;
}

/** @implNote GitHub's wording, the second from before it called these limits secondary. */
static int names_a_secondary_limit(const forge_body *body) {
    return body_says(body, "secondary rate limit") || body_says(body, "abuse detection");
}

static naula_status refuse_answer(const forge_flavor *flavor, const download_answer *answer, const forge_body *body,
                                  const char *url, naula_refusal *refusal) {
    forge_rate_limit limit = forge_rate_limit_of(answer);
    if (answer->status >= 300 && answer->status <= 399) {
        naula_refuse(refusal, "redirected",
                     "check that the home names the repository's current host; naula never repeats a write elsewhere",
                     "%s answered %s with a redirect naula does not follow (%ld)", flavor->label, url,
                     answer->status);
        return NAULA_REFUSED;
    }
    if (answer->status == 404) {
        naula_refuse(refusal, "not_found", "check the number or the name, and that the repository is public or the token reaches it",
                     "%s answered 404 for %s", flavor->label, url);
        return NAULA_NOT_FOUND;
    }
    if (answer->status == 422) {
        naula_refuse(refusal, "refused_by_validation", flavor->host_fix, "%s refused %s as invalid (422)", flavor->label,
                     url);
        return NAULA_REFUSED;
    }
    if (answer->status == 401) {
        naula_refuse(refusal, "token_needed", "give a token the host accepts", "%s wants a token for %s",
                     flavor->label, url);
        return NAULA_REFUSED;
    }
    if (answer->status == 429 || (answer->status == 403 && (budget_is_spent(&limit) || names_a_secondary_limit(body)))) {
        return refuse_rate_limited(flavor, &limit, url, refusal);
    }
    if (answer->status == 403 && limit.remaining > 0) {
        naula_refuse(refusal, "forbidden", "give a token that reaches the repository",
                     "%s refused this caller at %s, with request budget to spare", flavor->label, url);
        return NAULA_REFUSED;
    }
    if (answer->status == 403) {
        naula_refuse(refusal, "forbidden_or_rate_limited",
                     "give a token that reaches the repository, or wait for the host's rate limit to reset",
                     "%s refused this caller at %s", flavor->label, url);
        return NAULA_REFUSED;
    }
    naula_refuse(refusal, "unexpected_status", flavor->host_fix, "%s answered status %ld at %s", flavor->label,
                 answer->status, url);
    return NAULA_REFUSED;
}

static naula_status settle_answer(const forge_flavor *flavor, const download_answer *answer, const forge_body *body,
                                  const char *url, naula_refusal *refusal) {
    if (body->out_of_memory) {
        return NAULA_OUT_OF_MEMORY;
    }
    if (is_refused(answer->status)) {
        return refuse_answer(flavor, answer, body, url, refusal);
    }
    switch (answer->outcome) {
    case DOWNLOAD_RECEIVED:
        return NAULA_OK;
    case DOWNLOAD_CUT_OFF:
        if (answer->cut != DOWNLOAD_CUT_SHORT) {
            naula_refuse(refusal, "timed_out", answer->fix != NULL ? answer->fix : DOWNLOAD_NETWORK_FIX, "%s",
                         answer->detail);
            return NAULA_TIMED_OUT;
        }
        naula_refuse(refusal, "cut_off", DOWNLOAD_NETWORK_FIX, "%s ended before its whole answer arrived", url);
        return NAULA_UNREACHABLE;
    case DOWNLOAD_TOO_LARGE:
        naula_refuse(refusal, "answer_too_large", flavor->host_fix, "%s answered more than is read", url);
        return NAULA_REFUSED;
    case DOWNLOAD_OUT_OF_MEMORY:
        return NAULA_OUT_OF_MEMORY;
    default:
        naula_refuse(refusal, answer->host_unresolved ? "host_not_resolved" : "unreachable",
                     answer->fix != NULL ? answer->fix : DOWNLOAD_NETWORK_FIX, "%s", answer->detail);
        return NAULA_UNREACHABLE;
    }
}

typedef struct forge_request {
    const char *method;
    const char *url;
    const char *body;
} forge_request;

#if defined(NAULA_TEST_HOOKS)
#include "forge_hooks.h"

static unsigned deadline_override_milliseconds;

void naula_forge_use_deadline(unsigned milliseconds) {
    deadline_override_milliseconds = milliseconds;
}

static unsigned deadline_milliseconds(void) {
    return deadline_override_milliseconds != 0 ? deadline_override_milliseconds : DEADLINE_MILLISECONDS;
}
#else
static unsigned deadline_milliseconds(void) {
    return DEADLINE_MILLISECONDS;
}
#endif

static download_request download_request_of(const forge_flavor *flavor, const forge_request *sent,
                                            const char *authorization, size_t capacity) {
    download_request request;
    memset(&request, 0, sizeof request);
    request.size = sizeof request;
    request.url = sent->url;
    request.method = sent->method;
    request.body = (const uint8_t *)sent->body;
    request.body_length = sent->body == NULL ? 0 : strlen(sent->body);
    request.content_type = sent->body == NULL ? NULL : JSON_CONTENT_TYPE;
    request.header_lines = flavor->request_headers;
    request.authorization = authorization;
    request.deadline_milliseconds = deadline_milliseconds();
    request.limited = 1;
    request.byte_limit = capacity;
    request.response_header_names = read_header_names;
    return request;
}

/** Gives the reply the body, and naula's own copy of what else the answer carries, all released with its allocator. */
static naula_status keep_reply(const download_answer *answer, forge_body *body, forge_reply *reply) {
    const char *scopes = header_value(answer, SCOPES_HEADER);
    const char *link = header_value(answer, LINK_HEADER);
    reply->has_next = link != NULL && strstr(link, "rel=\"next\"") != NULL;
    reply->body = body->bytes != NULL ? body->bytes : naula_memory_allocate(1);
    reply->length = body->length;
    body->bytes = NULL;
    reply->etag = answer->etag == NULL ? NULL : naula_memory_allocate(strlen(answer->etag) + 1);
    reply->scopes = scopes == NULL ? NULL : naula_memory_duplicate_text(scopes);
    if (reply->body == NULL || (answer->etag != NULL && reply->etag == NULL) ||
        (scopes != NULL && reply->scopes == NULL)) {
        naula_forge_reply_release(reply);
        return NAULA_OUT_OF_MEMORY;
    }
    if (answer->etag != NULL) {
        memcpy(reply->etag, answer->etag, strlen(answer->etag) + 1);
    }
    return NAULA_OK;
}

static download_stream stream_into(forge_body *body) {
    download_stream stream;
    memset(&stream, 0, sizeof stream);
    stream.size = sizeof stream;
    stream.context = body;
    stream.head = take_head;
    stream.bytes = take_bytes;
    return stream;
}

static naula_status fetch_with_authorization(const forge_flavor *flavor, const forge_request *sent, const char *token,
                                             size_t capacity, forge_reply *reply, naula_refusal *refusal) {
    char authorization[AUTHORIZATION_SIZE];
    if (token != NULL) {
        snprintf(authorization, sizeof authorization, "token %s", token);
    }
    download_answer answer;
    memset(&answer, 0, sizeof answer);
    answer.size = sizeof answer;
    download_request request = download_request_of(flavor, sent, token == NULL ? NULL : authorization, capacity);
    forge_body body;
    memset(&body, 0, sizeof body);
    const download_stream stream = stream_into(&body);
    download_fetch_streamed(&request, &stream, &answer);
    naula_overwrite(authorization, sizeof authorization);
    naula_status status = settle_answer(flavor, &answer, &body, sent->url, refusal);
    if (status == NAULA_OK) {
        status = keep_reply(&answer, &body, reply);
    } else {
        reply->status = is_refused(answer.status) ? answer.status : 0;
    }
    naula_memory_release(body.bytes);
    download_answer_release(&answer);
    return status;
}

static forge_patience asked_patience;

void naula_forge_use_patience(forge_patience patience) {
    asked_patience = patience;
}

static int is_read(const forge_request *sent) {
    return sent->body == NULL && (sent->method == NULL || strcmp(sent->method, "GET") == 0);
}

/** @implNote A write is sent once: the host may have carried it out though its answer was lost. */
static naula_status fetch_patiently(const forge_flavor *flavor, const forge_request *sent, const char *token,
                                    size_t capacity, forge_reply *reply, naula_refusal *refusal) {
    const naula_refusal unused = *refusal;
    for (;;) {
        naula_status status = fetch_with_authorization(flavor, sent, token, capacity, reply, refusal);
        int reached = status != NAULA_UNREACHABLE && status != NAULA_TIMED_OUT && status != NAULA_OUT_OF_MEMORY;
        int is_lost = status == NAULA_UNREACHABLE;
        if (asked_patience == NULL || (!reached && !is_lost) || !is_read(sent)) {
            return status;
        }
        if (!asked_patience(sent->url, reached) || !is_lost) {
            return status;
        }
        *refusal = unused;
    }
}

static naula_status send_text(const forge_flavor *flavor, const forge_request *sent, const char *token,
                              size_t capacity, forge_reply *reply, naula_refusal *refusal) {
    memset(reply, 0, sizeof *reply);
    if (token != NULL && !is_token_text(token)) {
        naula_refuse(refusal, "invalid_token", "pass the token itself, on one line with no spaces",
                     "the token is not usable");
        return NAULA_REFUSED;
    }
    return fetch_patiently(flavor, sent, token, capacity, reply, refusal);
}

naula_status naula_forge_fetch(const forge_flavor *flavor, const char *url, const char *token, size_t capacity,
                               forge_reply *reply, naula_refusal *refusal) {
    forge_request sent = {NULL, url, NULL};
    return send_text(flavor, &sent, token, capacity, reply, refusal);
}

naula_status naula_forge_send(const forge_flavor *flavor, const char *method, const char *url, const char *token,
                              const cJSON *body, size_t capacity, forge_reply *reply, naula_refusal *refusal) {
    memset(reply, 0, sizeof *reply);
    char *text = body == NULL ? NULL : cJSON_PrintUnformatted(body);
    if (body != NULL && text == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    forge_request sent = {method, url, text};
    naula_status status = send_text(flavor, &sent, token, capacity, reply, refusal);
    cJSON_free(text);
    return status;
}

typedef naula_status (*json_parser)(const uint8_t *bytes, size_t length, cJSON **root, const char **reason);

static cJSON *parse_reply_with(json_parser parse, const forge_flavor *flavor, const forge_reply *reply,
                               naula_status *status, naula_refusal *refusal) {
    cJSON *json = NULL;
    const char *reason = NULL;
    naula_status parsed = parse(reply->body, reply->length, &json, &reason);
    if (parsed == NAULA_MALFORMED) {
        *status = naula_forge_refuse_malformed(flavor, refusal, "something that is not JSON");
    } else if (parsed != NAULA_OK) {
        *status = parsed;
    }
    return json;
}

cJSON *naula_forge_parse_reply(const forge_flavor *flavor, const forge_reply *reply, naula_status *status,
                               naula_refusal *refusal) {
    return parse_reply_with(naula_json_parse, flavor, reply, status, refusal);
}

cJSON *naula_forge_parse_release(const forge_flavor *flavor, const forge_reply *reply, naula_status *status,
                                 naula_refusal *refusal) {
    return parse_reply_with(naula_json_parse_keeping_last_value, flavor, reply, status, refusal);
}

int naula_forge_read_exact_number(const cJSON *object, const char *member, uint64_t *number) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, member);
    if (!cJSON_IsNumber(item) || item->valuedouble < 1 || item->valuedouble > FORGE_LARGEST_EXACT_INTEGER ||
        floor(item->valuedouble) != item->valuedouble) {
        return 0;
    }
    *number = (uint64_t)item->valuedouble;
    return 1;
}

const char *naula_forge_text_member(const cJSON *object, const char *member) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, member);
    return cJSON_IsString(item) ? item->valuestring : NULL;
}

static char *copy_text(const char *text) {
    return text == NULL ? NULL : naula_memory_duplicate_text(text);
}

static int covers_release_index(const naula_release_index *index) {
    return index != NULL && index->size >= offsetof(naula_release_index, url) + sizeof index->url;
}

void naula_release_index_release(naula_release_index *index) {
    if (!covers_release_index(index)) {
        return;
    }
    naula_memory_release(index->bytes);
    naula_memory_release(index->url);
    naula_forge_empty_release_index(index);
}

int naula_forge_empty_release_index(naula_release_index *out) {
    if (!covers_release_index(out)) {
        return 0;
    }
    uint32_t size = out->size;
    memset(out, 0, offsetof(naula_release_index, url) + sizeof out->url);
    out->size = size;
    return 1;
}

naula_status naula_forge_check_release_request(const forge_flavor *flavor, uint64_t number, const char *tag,
                                               const char *asset, naula_release_index *out, naula_refusal *refusal) {
    if (!naula_forge_empty_release_index(out) || number == 0) {
        return naula_forge_refuse_input(flavor, refusal, "the repository number or the result struct");
    }
    if (asset == NULL || asset[0] == '\0') {
        return naula_forge_refuse_input(flavor, refusal, "the asset name");
    }
    if (tag != NULL && (tag[0] == '\0' || tag[0] == '-')) {
        return naula_forge_refuse_input(flavor, refusal, "the tag");
    }
    return NAULA_OK;
}

int naula_forge_release_route(const char *tag, char *route, size_t capacity) {
    char encoded[FORGE_ROUTE_SIZE / 2];
    if (tag == NULL) {
        return snprintf(route, capacity, "releases/latest") < (int)capacity;
    }
    return naula_forge_encode_text(tag, 0, encoded, sizeof encoded) != 0 &&
           snprintf(route, capacity, "releases/tags/%s", encoded) < (int)capacity;
}

const cJSON *naula_forge_release_asset(const forge_flavor *flavor, const cJSON *release, const char *asset,
                                       naula_status *status, naula_refusal *refusal) {
    const cJSON *assets = cJSON_GetObjectItemCaseSensitive(release, "assets");
    const cJSON *each = NULL;
    if (!cJSON_IsArray(assets)) {
        *status = naula_forge_refuse_malformed(flavor, refusal, "a release with no assets list");
        return NULL;
    }
    cJSON_ArrayForEach(each, assets) {
        const char *name = naula_forge_text_member(each, "name");
        const char *url = naula_forge_text_member(each, "browser_download_url");
        if (name != NULL && strcmp(name, asset) == 0 && url != NULL && url[0] != '\0') {
            return each;
        }
    }
    naula_refuse(refusal, "no_index_asset", "ask the owner to publish the index with each release",
                 "the release has no asset named %s", asset);
    *status = NAULA_REFUSED;
    return NULL;
}

naula_status naula_forge_keep_release_index(const forge_flavor *flavor, forge_reply *reply, const cJSON *asset,
                                            naula_release_index *out, naula_refusal *refusal) {
    const char *url = naula_forge_text_member(asset, "browser_download_url");
    if (url == NULL || url[0] == '\0') {
        return naula_forge_refuse_malformed(flavor, refusal, "an asset with no download address");
    }
    uint8_t *bytes = naula_memory_reallocate(reply->body, reply->length == 0 ? 1 : reply->length);
    if (bytes == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    reply->body = NULL;
    out->bytes = bytes;
    out->length = reply->length;
    out->url = copy_text(url);
    if (out->url == NULL) {
        naula_release_index_release(out);
        return NAULA_OUT_OF_MEMORY;
    }
    return NAULA_OK;
}

naula_status naula_forge_fill_repository(const forge_flavor *flavor, const cJSON *json, const forge_silence *silence,
                                         naula_repository *out, naula_refusal *refusal) {
    const cJSON *owner = cJSON_GetObjectItemCaseSensitive(json, "owner");
    const char *account = cJSON_IsObject(owner) ? naula_forge_text_member(owner, "login") : NULL;
    const char *name = naula_forge_text_member(json, "name");
    const char *default_branch = naula_forge_text_member(json, "default_branch");
    const char *clone_url = naula_forge_text_member(json, "clone_url");
    const cJSON *parent = cJSON_GetObjectItemCaseSensitive(json, "parent");
    naula_shape_clear(out, sizeof *out);
    if (!naula_forge_read_exact_number(json, "id", &out->number) || account == NULL || name == NULL) {
        return naula_forge_refuse_malformed(flavor, refusal, "a repository with no readable number, owner or name");
    }
    if (cJSON_IsObject(parent) && !naula_forge_read_exact_number(parent, "id", &out->fork_parent)) {
        return naula_forge_refuse_malformed(flavor, refusal, "a fork whose parent has no readable number");
    }
    out->archived = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json, "archived")) ? 1 : 0;
    out->account = copy_text(account);
    out->name = copy_text(name);
    out->default_branch = copy_text(default_branch);
    out->clone_url = copy_text(clone_url);
    if (out->account == NULL || out->name == NULL || (default_branch != NULL && out->default_branch == NULL) ||
        (clone_url != NULL && out->clone_url == NULL) || naula_forge_fill_facts(flavor, json, silence, out) != NAULA_OK) {
        naula_repository_release(out);
        return NAULA_OUT_OF_MEMORY;
    }
    return NAULA_OK;
}

int naula_forge_answers_to_the_name(const cJSON *json, const char *account, const char *name) {
    const cJSON *owner = cJSON_GetObjectItemCaseSensitive(json, "owner");
    const char *answered_account = cJSON_IsObject(owner) ? naula_forge_text_member(owner, "login") : NULL;
    const char *answered_name = naula_forge_text_member(json, "name");
    return answered_account != NULL && answered_name != NULL &&
           naula_forge_equals_ignoring_case(answered_account, account) &&
           naula_forge_equals_ignoring_case(answered_name, name);
}

const forge_silence naula_forge_silence_of_a_listing = {NAULA_FACTS_ALL, 0};

void *naula_forge_next_item(forge_growing_list *list) {
    if (list->count == list->capacity) {
        size_t capacity = list->capacity == 0 ? 32 : list->capacity * 2;
        void *grown = naula_memory_reallocate(list->items, capacity * list->size);
        if (grown == NULL) {
            return NULL;
        }
        list->items = grown;
        list->capacity = capacity;
    }
    void *item = (char *)list->items + list->count++ * list->size;
    memset(item, 0, list->size);
    return item;
}

int naula_forge_tells_what_a_lookup_does(const cJSON *json, const naula_repository *listed) {
    int tells_its_parent = !listed->is_fork || listed->fork_parent != 0;
    return cJSON_IsBool(cJSON_GetObjectItemCaseSensitive(json, "archived")) && tells_its_parent &&
           listed->default_branch != NULL && listed->clone_url != NULL && naula_repository_unread(listed) == 0;
}

naula_status naula_forge_append_repository(const forge_flavor *flavor, forge_growing_list *list, const cJSON *json,
                                           naula_refusal *refusal) {
    naula_repository *next = naula_forge_next_item(list);
    if (next == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    next->size = sizeof *next;
    naula_status status = naula_forge_fill_repository(flavor, json, &naula_forge_silence_of_a_listing, next, refusal);
    list->count -= status != NAULA_OK;
    next->is_whole = status == NAULA_OK && naula_forge_tells_what_a_lookup_does(json, next);
    return status;
}

naula_status naula_forge_append_page(const forge_flavor *flavor, forge_growing_list *list, const forge_reply *reply,
                                     size_t *page_count, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    cJSON *json = naula_forge_parse_reply(flavor, reply, &status, refusal);
    if (json == NULL) {
        return status;
    }
    if (!cJSON_IsArray(json)) {
        status = naula_forge_refuse_malformed(flavor, refusal, "a page that is not a list");
    }
    *page_count = status == NAULA_OK ? (size_t)cJSON_GetArraySize(json) : 0;
    for (const cJSON *item = status == NAULA_OK ? json->child : NULL; item != NULL && status == NAULA_OK;
         item = item->next) {
        status = naula_forge_append_repository(flavor, list, item, refusal);
    }
    cJSON_Delete(json);
    return status;
}


naula_status naula_forge_read_commit(const forge_flavor *flavor, const cJSON *json, naula_commit *out,
                                     naula_refusal *refusal) {
    const char *id = naula_forge_text_member(json, "sha");
    const cJSON *parents = cJSON_GetObjectItemCaseSensitive(json, "parents");
    if (id == NULL || !naula_forge_is_commit_text(id) || !cJSON_IsArray(parents)) {
        return naula_forge_refuse_malformed(flavor, refusal, "a commit with no sha or no parents list");
    }
    const cJSON *first = cJSON_GetArrayItem(parents, 0);
    const char *parent = first == NULL ? NULL : naula_forge_text_member(first, "sha");
    if (first != NULL && (parent == NULL || !naula_forge_is_commit_text(parent))) {
        return naula_forge_refuse_malformed(flavor, refusal, "a commit whose first parent has no sha");
    }
    snprintf(out->id, sizeof out->id, "%s", id);
    snprintf(out->first_parent, sizeof out->first_parent, "%s", parent == NULL ? "" : parent);
    out->parent_count = (size_t)cJSON_GetArraySize(parents);
    return NAULA_OK;
}
