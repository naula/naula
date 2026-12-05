#define _POSIX_C_SOURCE 200809L

#include "naula/memory.h"
#include "naula/status.h"
#include "naula/transport.h"
#include "transport_internal.h"

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "memory_error.h"

#ifdef NAULA_TEST_HOOKS
#include "transport_hooks.h"
#endif

#define CONNECT_MILLISECONDS 15000L
#define MAXIMUM_REDIRECTS 5L
#define ERROR_BUFFER_SIZE 256
#define FIRST_SAFE_VERSION 0x073A00u
#define OLD_LIBCURL_FIX "upgrade libcurl to 7.58 or later, or fetch without a token"

/**
 * @implNote The option, info and code numbers below, and the layout of struct curl_slist, are libcurl's public ABI
 * from curl.h, unchanged since 7.16 and kept by curl's compatibility promise, so nothing is needed at build time. CURLOPT_PROTOCOLS is
 * the bitmask form, deprecated in 7.85 in favour of a string form older libraries lack, and still honoured.
 */
enum {
    CURLOPT_WRITEDATA = 10001,
    CURLOPT_URL = 10002,
    CURLOPT_ERRORBUFFER = 10010,
    CURLOPT_USERAGENT = 10018,
    CURLOPT_POSTFIELDS = 10015,
    CURLOPT_HTTPHEADER = 10023,
    CURLOPT_HEADERDATA = 10029,
    CURLOPT_CUSTOMREQUEST = 10036,
    CURLOPT_POSTFIELDSIZE_LARGE = 30120,
    CURLOPT_WRITEFUNCTION = 20011,
    CURLOPT_HEADERFUNCTION = 20079,
    CURLOPT_NOPROGRESS = 43,
    CURLOPT_FOLLOWLOCATION = 52,
    CURLOPT_MAXREDIRS = 68,
    CURLOPT_NOSIGNAL = 99,
    CURLOPT_UNRESTRICTED_AUTH = 105,
    CURLOPT_TIMEOUT_MS = 155,
    CURLOPT_CONNECTTIMEOUT_MS = 156,
    CURLOPT_PROTOCOLS = 181,
    CURLOPT_REDIR_PROTOCOLS = 182
};

typedef struct curl_slist {
    char *data;
    struct curl_slist *next;
} curl_slist;

enum { CURLPROTO_HTTP = 1, CURLPROTO_HTTPS = 2 };
enum {
    CURLE_OK = 0,
    CURLE_UNSUPPORTED_PROTOCOL = 1,
    CURLE_COULDNT_RESOLVE_HOST = 6,
    CURLE_PARTIAL_FILE = 18,
    CURLE_OPERATION_TIMEDOUT = 28,
    CURLE_TOO_MANY_REDIRECTS = 47
};

typedef void curl_handle;
typedef size_t (*curl_data_function)(char *, size_t, size_t, void *);

typedef enum { CURLVERSION_FIRST = 0 } CURLversion;

/**
 * The first members of curl.h's struct, which every age of it starts with.
 *
 * @implNote The struct and enum keep curl.h's names, so the pointer type matches the function's own, which
 * -fsanitize=function checks on every call.
 */
typedef struct curl_version_info_data {
    CURLversion age;
    const char *version;
    unsigned int version_num;
} curl_version_info_data;

typedef struct curl_api {
    void *handle;
    curl_version_info_data *(*version_info)(CURLversion);
    curl_handle *(*easy_init)(void);
    int (*easy_setopt)(curl_handle *, int, ...);
    int (*easy_perform)(curl_handle *);
    void (*easy_cleanup)(curl_handle *);
    const char *(*easy_strerror)(int);
    curl_slist *(*slist_append)(curl_slist *, const char *);
    void (*slist_free_all)(curl_slist *);
} curl_api;

#if defined(__APPLE__)
static const char *const default_library_names[] = {"/usr/lib/libcurl.4.dylib", NULL};
#define MISSING_LIBCURL_FIX "restore /usr/lib/libcurl.4.dylib, which macOS itself ships"
#else
static const char *const default_library_names[] = {"libcurl.so.4", "libcurl.so", NULL};
#define MISSING_LIBCURL_FIX "install the libcurl package (libcurl4 on Debian and Ubuntu)"
#endif

/**
 * libcurl, loaded on first use and kept for the life of the process.
 *
 * @implNote Every access goes through load_api, which holds api_lock, so any thread may fetch. An absent
 * library is remembered too, so a machine without it pays one failed dlopen.
 */
static curl_api loaded_api;
static int load_attempted;
static const char *library_name_override;
static pthread_mutex_t api_lock = PTHREAD_MUTEX_INITIALIZER;

#ifdef NAULA_TEST_HOOKS
void naula_fetch_curl_use_library(const char *library_name) {
    pthread_mutex_lock(&api_lock);
    if (loaded_api.handle != NULL) {
        dlclose(loaded_api.handle);
    }
    memset(&loaded_api, 0, sizeof loaded_api);
    load_attempted = 0;
    library_name_override = library_name;
    pthread_mutex_unlock(&api_lock);
}
#endif

static int resolve(void *handle, const char *symbol, void *slot) {
    void *address = dlsym(handle, symbol);
    memcpy(slot, &address, sizeof address);
    return address != NULL;
}

static int resolve_all(curl_api *api) {
    void *handle = api->handle;
    return resolve(handle, "curl_version_info", &api->version_info) &&
           resolve(handle, "curl_easy_init", &api->easy_init) &&
           resolve(handle, "curl_easy_setopt", &api->easy_setopt) &&
           resolve(handle, "curl_easy_perform", &api->easy_perform) &&
           resolve(handle, "curl_easy_cleanup", &api->easy_cleanup) &&
           resolve(handle, "curl_easy_strerror", &api->easy_strerror) &&
           resolve(handle, "curl_slist_append", &api->slist_append) &&
           resolve(handle, "curl_slist_free_all", &api->slist_free_all);
}

/** dlopen of name, *out_of_memory set when it failed because memory ran out. */
static void *open_named(const char *name, int *out_of_memory) {
    errno = 0;
    void *handle = dlopen(name, RTLD_NOW | RTLD_LOCAL);
    *out_of_memory = *out_of_memory || (handle == NULL && naula_is_memory_errno(errno));
    return handle;
}

static void *open_library(int *out_of_memory) {
    if (library_name_override != NULL) {
        return open_named(library_name_override, out_of_memory);
    }
    void *handle = NULL;
    for (size_t index = 0; handle == NULL && default_library_names[index] != NULL; index++) {
        handle = open_named(default_library_names[index], out_of_memory);
    }
    return handle;
}

/**
 * libcurl's functions, loaded once; NULL when it cannot be loaded, with *out_of_memory set when memory ran out, which
 * leaves the next call to try again.
 */
static const curl_api *load_api(int *out_of_memory) {
    pthread_mutex_lock(&api_lock);
    *out_of_memory = 0;
    if (!load_attempted) {
        loaded_api.handle = open_library(out_of_memory);
        load_attempted = loaded_api.handle != NULL || !*out_of_memory;
        if (loaded_api.handle != NULL && !resolve_all(&loaded_api)) {
            dlclose(loaded_api.handle);
            memset(&loaded_api, 0, sizeof loaded_api);
        }
    }
    const curl_api *api = loaded_api.handle != NULL ? &loaded_api : NULL;
    pthread_mutex_unlock(&api_lock);
    return api;
}

typedef struct transfer {
    naula_fetch_sink *sink;
    naula_fetch_answer *answer;
    long status;
    int declared_known;
    uint64_t declared;
    int refused_status;
    int out_of_memory;
} transfer;

static int is_redirect(long status) {
    return status >= 300 && status <= 399;
}

static int is_success(long status) {
    return status >= 200 && status <= 299;
}

static int name_is(const char *line, size_t length, const char *name) {
    size_t name_length = strlen(name);
    if (length <= name_length || line[name_length] != ':') {
        return 0;
    }
    for (size_t index = 0; index < name_length; index++) {
        if ((line[index] | 0x20) != name[index]) {
            return 0;
        }
    }
    return 1;
}

static char *header_value(const char *line, size_t length, size_t name_length) {
    size_t start = name_length + 1;
    while (start < length && (line[start] == ' ' || line[start] == '\t')) {
        start++;
    }
    size_t end = length;
    while (end > start && (line[end - 1] == '\r' || line[end - 1] == '\n' || line[end - 1] == ' ')) {
        end--;
    }
    char *value = naula_memory_allocate(end - start + 1);
    if (value != NULL) {
        memcpy(value, line + start, end - start);
        value[end - start] = 0;
    }
    return value;
}

static void replace_text(char **slot, char *value) {
    naula_memory_release(*slot);
    *slot = value;
}

static void begin_response(transfer *state, const char *line) {
    const char *space = strchr(line, ' ');
    state->status = space == NULL ? 0 : strtol(space + 1, NULL, 10);
    state->declared_known = 0;
    replace_text(&state->answer->etag, NULL);
    replace_text(&state->answer->last_modified, NULL);
    naula_fetch_limits_start(state->answer);
}

static void take_limit(transfer *state, const char *line, size_t length) {
    const char *colon = memchr(line, ':', length);
    if (colon != NULL) {
        size_t name_length = (size_t)(colon - line);
        naula_fetch_take_limit(state->answer, line, name_length, colon + 1, length - name_length - 1);
    }
}

/** Copies the header's value into *slot, marking the transfer out of memory when it cannot. */
static int take_value(transfer *state, char **slot, const char *line, size_t length, const char *name) {
    char *value = header_value(line, length, strlen(name));
    state->out_of_memory = state->out_of_memory || value == NULL;
    replace_text(slot, value);
    return value != NULL;
}

static int take_declared_length(transfer *state, const char *line, size_t length) {
    char *value = header_value(line, length, strlen("content-length"));
    if (value == NULL) {
        state->out_of_memory = 1;
        return 0;
    }
    int digits = value != NULL && value[0] != 0 && strspn(value, "0123456789") == strlen(value) && strlen(value) < 20;
    state->declared_known = digits;
    state->declared = digits ? strtoull(value, NULL, 10) : 0;
    naula_memory_release(value);
    return 1;
}

static int headers_end(transfer *state) {
    if (!is_success(state->status) || !state->declared_known) {
        return 1;
    }
    return naula_fetch_sink_admits(state->sink, state->declared);
}

static size_t take_header(char *line, size_t size, size_t count, void *context) {
    transfer *state = context;
    size_t length = size * count;
    if (length >= 5 && strncmp(line, "HTTP/", 5) == 0) {
        begin_response(state, line);
    } else if (length <= 2 && (line[0] == '\r' || line[0] == '\n')) {
        return headers_end(state) ? length : 0;
    } else if (name_is(line, length, "etag")) {
        return take_value(state, &state->answer->etag, line, length, "etag") ? length : 0;
    } else if (name_is(line, length, "last-modified")) {
        return take_value(state, &state->answer->last_modified, line, length, "last-modified") ? length : 0;
    } else if (name_is(line, length, "content-length")) {
        return take_declared_length(state, line, length) ? length : 0;
    }
    take_limit(state, line, length);
    return length;
}

static size_t take_body(char *bytes, size_t size, size_t count, void *context) {
    transfer *state = context;
    if (!is_success(state->status)) {
        state->refused_status = 1;
        return 0;
    }
    size_t length = size * count;
    return naula_fetch_sink_take(state->sink, (const uint8_t *)bytes, length) ? length : 0;
}

/** Overwrites the header lines in curl's list; copies libcurl makes of them during a transfer are out of reach. */
static void overwrite_header_lines(curl_slist *headers) {
    for (curl_slist *line = headers; line != NULL; line = line->next) {
        naula_overwrite(line->data, strlen(line->data));
    }
}

/**
 * The request's header lines; *built is 0 when memory ran out, naula's for a line or libcurl's for the list.
 *
 * @implNote A write names its Content-Type, or sends an empty one so libcurl adds no form type of its own.
 */
static curl_slist *request_headers(const curl_api *api, const naula_fetch_request *request, int *built) {
    enum { NAMED_COUNT = 4 };
    curl_slist *headers = NULL;
    *built = 1;
    int is_write = !naula_fetch_request_follows_redirects(request);
    const char *content_type = naula_fetch_request_body(request).content_type;
    const char *names[NAMED_COUNT] = {"If-None-Match: ", "If-Modified-Since: ", "Authorization: ",
                                      content_type != NULL ? "Content-Type: " : "Content-Type:"};
    const char *values[NAMED_COUNT] = {request->etag, request->last_modified, request->authorization,
                                       is_write ? (content_type != NULL ? content_type : "") : NULL};
    const char *const *extra = naula_fetch_request_extra_headers(request);
    size_t extra_count = 0;
    while (extra != NULL && extra[extra_count] != NULL) {
        extra_count++;
    }
    for (size_t index = 0; index < NAMED_COUNT + extra_count && *built; index++) {
        const char *name = index < NAMED_COUNT ? names[index] : "";
        const char *value = index < NAMED_COUNT ? values[index] : extra[index - NAMED_COUNT];
        if (value == NULL) {
            continue;
        }
        size_t size = strlen(name) + strlen(value) + 1;
        char *line = naula_memory_allocate(size);
        if (line != NULL) {
            snprintf(line, size, "%s%s", name, value);
        }
        curl_slist *grown = line == NULL ? NULL : api->slist_append(headers, line);
        if (line != NULL) {
            naula_overwrite(line, size);
        }
        naula_memory_release(line);
        *built = grown != NULL;
        headers = grown != NULL ? grown : headers;
    }
    return headers;
}

/**
 * Sends the request's own method and body. POSTFIELDSIZE_LARGE comes first so libcurl never measures the body as
 * text, and an empty body is still sent as one so the request carries a Content-Length of 0.
 *
 * @implNote curl_off_t is 64 bits wherever naula loads libcurl, so a long long passes through the variadic call as it.
 */
static int configure_write(const curl_api *api, curl_handle *curl, const naula_fetch_request *request) {
    naula_fetch_body body = naula_fetch_request_body(request);
    long long length = (long long)body.length;
    const char *bytes = body.length == 0 ? "" : (const char *)body.bytes;
    return api->easy_setopt(curl, CURLOPT_CUSTOMREQUEST, naula_fetch_request_method(request)) == CURLE_OK &&
           api->easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, length) == CURLE_OK &&
           api->easy_setopt(curl, CURLOPT_POSTFIELDS, bytes) == CURLE_OK;
}

static int configure(const curl_api *api, curl_handle *curl, const naula_fetch_request *request, transfer *state,
                     curl_slist *headers, char *error_buffer) {
    long protocols = naula_fetch_plain_http_is_allowed() ? CURLPROTO_HTTP | CURLPROTO_HTTPS : CURLPROTO_HTTPS;
    long deadline = (long)request->deadline_milliseconds;
    long connect = deadline < CONNECT_MILLISECONDS ? deadline : CONNECT_MILLISECONDS;
    int follows = naula_fetch_request_follows_redirects(request);
    curl_data_function header_function = take_header;
    curl_data_function body_function = take_body;
    return api->easy_setopt(curl, CURLOPT_URL, request->url) == CURLE_OK &&
           api->easy_setopt(curl, CURLOPT_PROTOCOLS, protocols) == CURLE_OK &&
           api->easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, protocols) == CURLE_OK &&
           api->easy_setopt(curl, CURLOPT_FOLLOWLOCATION, follows ? 1L : 0L) == CURLE_OK &&
           (follows || configure_write(api, curl, request)) &&
           api->easy_setopt(curl, CURLOPT_MAXREDIRS, MAXIMUM_REDIRECTS) == CURLE_OK &&
           api->easy_setopt(curl, CURLOPT_UNRESTRICTED_AUTH, 0L) == CURLE_OK &&
           api->easy_setopt(curl, CURLOPT_NOSIGNAL, 1L) == CURLE_OK &&
           api->easy_setopt(curl, CURLOPT_NOPROGRESS, 1L) == CURLE_OK &&
           api->easy_setopt(curl, CURLOPT_TIMEOUT_MS, deadline) == CURLE_OK &&
           api->easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, connect) == CURLE_OK &&
           api->easy_setopt(curl, CURLOPT_USERAGENT, "naula") == CURLE_OK &&
           api->easy_setopt(curl, CURLOPT_ERRORBUFFER, error_buffer) == CURLE_OK &&
           api->easy_setopt(curl, CURLOPT_HEADERFUNCTION, header_function) == CURLE_OK &&
           api->easy_setopt(curl, CURLOPT_HEADERDATA, (void *)state) == CURLE_OK &&
           api->easy_setopt(curl, CURLOPT_WRITEFUNCTION, body_function) == CURLE_OK &&
           api->easy_setopt(curl, CURLOPT_WRITEDATA, (void *)state) == CURLE_OK &&
           (headers == NULL || api->easy_setopt(curl, CURLOPT_HTTPHEADER, headers) == CURLE_OK);
}

static void settle_completed(transfer *state) {
    naula_fetch_answer *answer = state->answer;
    answer->status = state->status;
    if (state->status == 304) {
        answer->outcome = NAULA_FETCH_NOT_MODIFIED;
    } else if (!is_success(state->status)) {
        answer->outcome = NAULA_FETCH_STATUS;
    } else if (state->declared_known && state->sink->bytes != state->declared) {
        answer->outcome = NAULA_FETCH_CUT_OFF;
        answer->declared = state->declared;
    } else {
        answer->outcome = NAULA_FETCH_RECEIVED;
    }
}

/**
 * Settles a transfer by code.
 *
 * @implNote A transfer this file's own callbacks stopped is settled by their flags, never by the code: the libcurl
 * macOS ships reports that stop as CURLE_RECV_ERROR over HTTP/2 where Linux builds report CURLE_WRITE_ERROR.
 */
static void settle(const curl_api *api, const naula_fetch_request *request, int code, transfer *state,
                   const char *error_buffer) {
    naula_fetch_answer *answer = state->answer;
    if (state->out_of_memory) {
        naula_fetch_out_of_memory(answer);
    } else if (code == CURLE_OK) {
        settle_completed(state);
    } else if (state->refused_status) {
        answer->outcome = NAULA_FETCH_STATUS;
        answer->status = state->status;
    } else if (state->sink->exceeded || state->sink->unwritable) {
        answer->outcome = NAULA_FETCH_STOPPED_BY_SINK;
    } else if (code == CURLE_PARTIAL_FILE && state->declared_known) {
        answer->outcome = NAULA_FETCH_CUT_OFF;
        answer->declared = state->declared;
    } else if (code == CURLE_OPERATION_TIMEDOUT) {
        naula_fetch_deadline_passed(answer, request);
    } else if (code == CURLE_UNSUPPORTED_PROTOCOL && is_redirect(state->status)) {
        naula_fetch_refuse(answer, NAULA_FETCH_PUBLISHED_FIX, "%s redirected to a url it may not follow",
                             request->url);
    } else if (code == CURLE_TOO_MANY_REDIRECTS) {
        naula_fetch_refuse(answer, NAULA_FETCH_PUBLISHED_FIX,
                             "%s redirected more than %ld times", request->url, MAXIMUM_REDIRECTS);
    } else {
        naula_fetch_refuse(answer, NAULA_FETCH_NETWORK_FIX, "%s could not be fetched: %s", request->url,
                             error_buffer[0] != 0 ? error_buffer : api->easy_strerror(code));
        if (code == CURLE_COULDNT_RESOLVE_HOST) {
            naula_fetch_mark_host_unresolved(answer);
        }
    }
}

static void perform(const curl_api *api, curl_handle *curl, const naula_fetch_request *request, transfer *state) {
    char error_buffer[ERROR_BUFFER_SIZE] = "";
    int built = 0;
    curl_slist *headers = request_headers(api, request, &built);
    if (!built) {
        naula_fetch_out_of_memory(state->answer);
    } else if (!configure(api, curl, request, state, headers, error_buffer)) {
        naula_fetch_refuse(state->answer, "report this as a defect in naula",
                             "libcurl refused the options for %s", request->url);
    } else {
        settle(api, request, api->easy_perform(curl), state, error_buffer);
    }
    overwrite_header_lines(headers);
    api->slist_free_all(headers);
}

/** 7.58 is the first libcurl that drops a custom Authorization header when a redirect changes host. */
static int drops_authorization_on_another_host(const curl_api *api) {
    const curl_version_info_data *version = api->version_info(CURLVERSION_FIRST);
    return version != NULL && version->version_num >= FIRST_SAFE_VERSION;
}

void naula_fetch_over_network(const naula_fetch_request *request, naula_fetch_sink *sink,
                                naula_fetch_answer *answer) {
    naula_fetch_limits_start(answer);
    if (!naula_fetch_request_is_usable(request, answer)) {
        return;
    }
    int out_of_memory = 0;
    const curl_api *api = load_api(&out_of_memory);
    if (api == NULL && out_of_memory) {
        answer->outcome = NAULA_FETCH_OUT_OF_MEMORY;
        return;
    }
    if (api == NULL) {
        naula_fetch_refuse(answer, MISSING_LIBCURL_FIX, "libcurl could not be loaded, so %s cannot be fetched",
                             request->url);
        return;
    }
    if (request->authorization != NULL && !drops_authorization_on_another_host(api)) {
        const curl_version_info_data *version = api->version_info(CURLVERSION_FIRST);
        naula_fetch_refuse(answer, OLD_LIBCURL_FIX,
                           "libcurl %s may send the token to another host on a redirect, so %s is not fetched with it",
                           version == NULL || version->version == NULL ? "of an unknown version" : version->version,
                           request->url);
        return;
    }
    curl_handle *curl = api->easy_init();
    if (curl == NULL) {
        naula_fetch_refuse(answer, NAULA_FETCH_NETWORK_FIX, "libcurl could not start a transfer for %s",
                             request->url);
        return;
    }
    transfer state = {sink, answer, 0, 0, 0, 0, 0};
    perform(api, curl, request, &state);
    api->easy_cleanup(curl);
}
