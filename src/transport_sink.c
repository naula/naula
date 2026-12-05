#include "naula/transport.h"
#include "naula/memory.h"
#include "transport_internal.h"

#include <ctype.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

void naula_fetch_sink_start(naula_fetch_sink *sink, FILE *file, int limited, uint64_t limit) {
    sink->file = file;
    sink->memory = NULL;
    naula_sha256_start(&sink->hash);
    sink->bytes = 0;
    sink->limit = limit;
    sink->limited = limited;
    sink->exceeded = 0;
    sink->unwritable = 0;
}

void naula_fetch_sink_start_memory(naula_fetch_sink *sink, uint8_t *buffer, size_t capacity) {
    naula_fetch_sink_start(sink, NULL, 1, capacity);
    sink->memory = buffer;
}

static int store_bytes(naula_fetch_sink *sink, const uint8_t *bytes, size_t length) {
    if (sink->memory != NULL) {
        memcpy(sink->memory + sink->bytes, bytes, length);
        return 1;
    }
    return fwrite(bytes, 1, length, sink->file) == length;
}

int naula_fetch_sink_take(naula_fetch_sink *sink, const uint8_t *bytes, size_t length) {
    if (sink->exceeded || sink->unwritable) {
        return 0;
    }
    if (sink->limited && length > sink->limit - sink->bytes) {
        sink->exceeded = 1;
        return 0;
    }
    if (length > 0 && !store_bytes(sink, bytes, length)) {
        sink->unwritable = 1;
        return 0;
    }
    naula_sha256_add(&sink->hash, bytes, length);
    sink->bytes += length;
    return 1;
}

int naula_fetch_sink_admits(naula_fetch_sink *sink, uint64_t declared) {
    if (sink->limited && declared > sink->limit) {
        sink->exceeded = 1;
    }
    return !sink->exceeded;
}

void naula_fetch_refuse(naula_fetch_answer *answer, const char *fix, const char *format, ...) {
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(answer->detail, sizeof answer->detail, format, arguments);
    va_end(arguments);
    answer->outcome = NAULA_FETCH_REFUSED;
    answer->fix = fix;
}

void naula_fetch_mark_host_unresolved(naula_fetch_answer *answer) {
    if (answer->size >= offsetof(naula_fetch_answer, host_unresolved) + sizeof answer->host_unresolved) {
        answer->host_unresolved = 1;
    }
}

static int covers_limits(const naula_fetch_answer *answer) {
    return answer->size >= offsetof(naula_fetch_answer, retry_after) + sizeof answer->retry_after;
}

void naula_fetch_limits_start(naula_fetch_answer *answer) {
    if (covers_limits(answer)) {
        answer->rate_remaining = -1;
        answer->rate_reset = -1;
        answer->retry_after = -1;
    }
}

static int names(const char *name, size_t length, const char *wanted) {
    if (length != strlen(wanted)) {
        return 0;
    }
    for (size_t index = 0; index < length; index++) {
        if (tolower((unsigned char)name[index]) != wanted[index]) {
            return 0;
        }
    }
    return 1;
}

/** The whole number `value` holds, blanks around it allowed; -1 for anything else or one past 18 digits. */
static int64_t whole_number(const char *value, size_t length) {
    while (length > 0 && (value[0] == ' ' || value[0] == '\t')) {
        value++;
        length--;
    }
    while (length > 0 && (value[length - 1] == ' ' || value[length - 1] == '\t' || value[length - 1] == '\r' ||
                          value[length - 1] == '\n')) {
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

void naula_fetch_take_limit(naula_fetch_answer *answer, const char *name, size_t name_length, const char *value,
                            size_t value_length) {
    if (!covers_limits(answer)) {
        return;
    }
    if (names(name, name_length, "x-ratelimit-remaining")) {
        answer->rate_remaining = whole_number(value, value_length);
    } else if (names(name, name_length, "x-ratelimit-reset")) {
        answer->rate_reset = whole_number(value, value_length);
    } else if (names(name, name_length, "retry-after")) {
        answer->retry_after = whole_number(value, value_length);
    }
}

void naula_fetch_out_of_memory(naula_fetch_answer *answer) {
    naula_memory_release(answer->etag);
    naula_memory_release(answer->last_modified);
    answer->etag = NULL;
    answer->last_modified = NULL;
    answer->detail[0] = '\0';
    answer->outcome = NAULA_FETCH_OUT_OF_MEMORY;
    answer->fix = NULL;
}

void naula_fetch_deadline_passed(naula_fetch_answer *answer, const naula_fetch_request *request) {
    naula_fetch_refuse(answer, NAULA_FETCH_NETWORK_FIX, "%s did not finish within %u ms", request->url,
                       request->deadline_milliseconds);
    answer->outcome = NAULA_FETCH_CUT_OFF;
    answer->declared = 0;
}
