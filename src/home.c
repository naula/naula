#include "naula/home.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "git_address.h"
#include "home_internal.h"
#include "naula/memory.h"
#include "repo_file_rules.h"
#include "shape.h"

#define WORD_LIMIT ((size_t)REPO_FILE_PROVIDER_LENGTH_LIMIT)
#define ACCOUNT_LIMIT ((size_t)REPO_FILE_ACCOUNT_LENGTH_LIMIT)
#define HOST_LIMIT ((size_t)REPO_FILE_DOMAIN_LENGTH_LIMIT)
#define NUMBER_DIGITS_LIMIT ((size_t)REPO_FILE_NUMBER_DIGITS_LIMIT)
#define PORT_DIGITS_LIMIT ((size_t)REPO_FILE_PORT_DIGITS_LIMIT)
#define PLACE_TEXT_SIZE 2304
#define PLACE_HOST_SIZE 300

static const char *const HOME_FIX =
    "write the home as { \"provider\", \"account\" }, { \"provider\": \"web\", \"domain\" } or { \"url\": \"https://...\" }";

static int is_lowercase_letter(char character) {
    return character >= 'a' && character <= 'z';
}

static int is_digit(char character) {
    return character >= '0' && character <= '9';
}

static int is_host_character(char character) {
    return is_lowercase_letter(character) || (character >= 'A' && character <= 'Z') || is_digit(character) ||
           character == '.' || character == '-';
}

static int is_word(const char *text, size_t length) {
    if (length == 0 || length > WORD_LIMIT || !is_lowercase_letter(text[0])) {
        return 0;
    }
    for (size_t index = 1; index < length; index++) {
        if (!is_lowercase_letter(text[index]) && !is_digit(text[index]) && text[index] != '-') {
            return 0;
        }
    }
    return 1;
}

static int is_account(const char *text, size_t length) {
    if (length == 0 || length > ACCOUNT_LIMIT || (length == 1 && text[0] == '.') ||
        (length == 2 && text[0] == '.' && text[1] == '.')) {
        return 0;
    }
    for (size_t index = 0; index < length; index++) {
        if (!is_host_character(text[index]) && text[index] != '_') {
            return 0;
        }
    }
    return 1;
}

static int is_domain(const char *text, size_t length) {
    if (length == 0 || length > HOST_LIMIT || text[0] == '.' || text[0] == '-') {
        return 0;
    }
    for (size_t index = 0; index < length; index++) {
        if (!is_host_character(text[index])) {
            return 0;
        }
    }
    return 1;
}

static int is_port(const char *text, size_t length) {
    if (length == 0 || length > PORT_DIGITS_LIMIT) {
        return 0;
    }
    for (size_t index = 0; index < length; index++) {
        if (!is_digit(text[index])) {
            return 0;
        }
    }
    return 1;
}

static int is_host(const char *text, size_t length) {
    const char *colon = memchr(text, ':', length);
    if (colon == NULL) {
        return is_domain(text, length);
    }
    size_t host_length = (size_t)(colon - text);
    return is_domain(text, host_length) && is_port(colon + 1, length - host_length - 1);
}

int naula_home_is_provider(const char *text) {
    return strcmp(text, REPO_FILE_WEB_PROVIDER) != 0 && is_word(text, strlen(text));
}

int naula_home_is_account(const char *text) {
    return is_account(text, strlen(text));
}

int naula_home_is_domain(const char *text) {
    return is_domain(text, strlen(text));
}

int naula_home_is_host(const char *text) {
    return is_host(text, strlen(text));
}

int naula_home_is_git_url(const char *text) {
    return git_address_is_plain(text);
}

static char *duplicate_range(const char *text, size_t length) {
    char *copy = naula_memory_allocate(length + 1);
    if (copy != NULL) {
        memcpy(copy, text, length);
        copy[length] = '\0';
    }
    return copy;
}

static naula_status refuse_home(naula_refusal *refusal, const char *format, const char *subject) {
    naula_refuse(refusal, "invalid_home", HOME_FIX, format, subject);
    return NAULA_REFUSED;
}

static naula_status refuse_place(naula_refusal *refusal, const char *text, const char *reason) {
    naula_refuse(refusal, "invalid_place", NAULA_HOME_PLACE_FIX, "\"%s\" %s", text, reason);
    return NAULA_REFUSED;
}

void naula_home_release(naula_home *home) {
    naula_memory_release(home->provider);
    naula_memory_release(home->host);
    naula_memory_release(home->account);
    naula_memory_release(home->domain);
    naula_memory_release(home->url);
    naula_shape_clear(home, sizeof *home);
}

void naula_place_release(naula_place *place) {
    naula_memory_release(place->provider);
    naula_memory_release(place->host);
    naula_memory_release(place->domain);
    naula_memory_release(place->url);
    naula_shape_clear(place, sizeof *place);
}

typedef struct home_members {
    const char *provider;
    const char *host;
    const char *account;
    const char *domain;
    const char *url;
} home_members;

static const char **member_slot(home_members *members, const char *name) {
    if (strcmp(name, REPO_FILE_HOME_PROVIDER) == 0) {
        return &members->provider;
    }
    if (strcmp(name, REPO_FILE_HOME_HOST) == 0) {
        return &members->host;
    }
    if (strcmp(name, REPO_FILE_HOME_ACCOUNT) == 0) {
        return &members->account;
    }
    if (strcmp(name, REPO_FILE_HOME_DOMAIN) == 0) {
        return &members->domain;
    }
    return strcmp(name, REPO_FILE_HOME_URL) == 0 ? &members->url : NULL;
}

int naula_home_names_member(const char *name) {
    home_members members;
    return member_slot(&members, name) != NULL;
}

static naula_status read_member(const cJSON *member, home_members *members, naula_refusal *refusal) {
    const char **slot = member_slot(members, member->string);
    if (slot == NULL) {
        return refuse_home(refusal, "a home has no member \"%s\"", member->string);
    }
    if (!cJSON_IsString(member) || member->valuestring == NULL) {
        return refuse_home(refusal, "the home's \"%s\" is not a string", member->string);
    }
    *slot = member->valuestring;
    return NAULA_OK;
}

static naula_status read_members(const cJSON *json, home_members *members, naula_refusal *refusal) {
    if (!cJSON_IsObject(json)) {
        return refuse_home(refusal, "a home is an object, not %s", cJSON_IsString(json) ? "a string" : "that");
    }
    memset(members, 0, sizeof *members);
    for (const cJSON *member = json->child; member != NULL; member = member->next) {
        naula_status status = read_member(member, members, refusal);
        if (status != NAULA_OK) {
            return status;
        }
    }
    return NAULA_OK;
}

static naula_status check_url_home(const home_members *members, naula_refusal *refusal) {
    if (members->provider != NULL || members->host != NULL || members->account != NULL || members->domain != NULL) {
        return refuse_home(refusal, "a home with a %s names nothing else", REPO_FILE_HOME_URL);
    }
    if (!git_address_is_plain(members->url)) {
        return refuse_home(refusal, "the home's %s " NAULA_HOME_ADDRESS_FAULT, REPO_FILE_HOME_URL);
    }
    return NAULA_OK;
}

static naula_status check_web_home(const home_members *members, naula_refusal *refusal) {
    if (members->domain == NULL || members->account != NULL || members->host != NULL) {
        return refuse_home(refusal, "a %s home names a domain and nothing else", REPO_FILE_WEB_PROVIDER);
    }
    if (!naula_home_is_domain(members->domain)) {
        return refuse_home(refusal, "the domain %s is not a bare domain name", members->domain);
    }
    return NAULA_OK;
}

static naula_status check_provider_home(const home_members *members, naula_refusal *refusal) {
    if (!naula_home_is_provider(members->provider)) {
        return refuse_home(refusal, "the provider %s is not a provider word", members->provider);
    }
    if (members->account == NULL || members->domain != NULL) {
        return refuse_home(refusal, "the %s home names an account and no domain", members->provider);
    }
    if (!naula_home_is_account(members->account)) {
        return refuse_home(refusal, "the account %s is not an account name", members->account);
    }
    if (members->host != NULL && !naula_home_is_host(members->host)) {
        return refuse_home(refusal, "the host %s is not a host name", members->host);
    }
    return NAULA_OK;
}

static naula_status check_home(const home_members *members, uint32_t *kind, naula_refusal *refusal) {
    if (members->url != NULL) {
        *kind = NAULA_HOME_URL;
        return check_url_home(members, refusal);
    }
    if (members->provider == NULL) {
        return refuse_home(refusal, "a home names a provider or a url, and %s does", "none");
    }
    if (strcmp(members->provider, REPO_FILE_WEB_PROVIDER) == 0) {
        *kind = NAULA_HOME_WEB;
        return check_web_home(members, refusal);
    }
    *kind = NAULA_HOME_PROVIDER;
    return check_provider_home(members, refusal);
}

static int copy_optional(const char *text, char **out) {
    if (text == NULL) {
        return 1;
    }
    *out = duplicate_range(text, strlen(text));
    return *out != NULL;
}

static void start_home(naula_home *home) {
    naula_shape_clear(home, sizeof *home);
}

naula_status naula_home_from_json(const cJSON *json, naula_home *home, naula_refusal *refusal) {
    if (home->size < offsetof(naula_home, url) + sizeof home->url) {
        return refuse_home(refusal, "the home struct is smaller than its first shape (%s)", "size");
    }
    start_home(home);
    home_members members;
    naula_status status = read_members(json, &members, refusal);
    if (status == NAULA_OK) {
        status = check_home(&members, &home->kind, refusal);
    }
    if (status != NAULA_OK) {
        return status;
    }
    if (!copy_optional(members.provider, &home->provider) || !copy_optional(members.host, &home->host) ||
        !copy_optional(members.account, &home->account) || !copy_optional(members.domain, &home->domain) ||
        !copy_optional(members.url, &home->url)) {
        naula_home_release(home);
        return NAULA_OUT_OF_MEMORY;
    }
    return NAULA_OK;
}

typedef struct place_parts {
    const char *word;
    size_t word_length;
    const char *host;
    size_t host_length;
    const char *rest;
} place_parts;

/** A host may carry a port, so with an `@` the host ends at the last colon and the rest follows it. */
static int split_place(const char *text, place_parts *parts) {
    const char *colon = strchr(text, ':');
    const char *at = strchr(text, '@');
    if (colon == NULL) {
        return 0;
    }
    memset(parts, 0, sizeof *parts);
    parts->word = text;
    if (at == NULL || at > colon) {
        parts->word_length = (size_t)(colon - text);
        parts->rest = colon + 1;
        return 1;
    }
    const char *last_colon = strrchr(at, ':');
    if (last_colon == NULL) {
        return 0;
    }
    parts->word_length = (size_t)(at - text);
    parts->host = at + 1;
    parts->host_length = (size_t)(last_colon - at - 1);
    parts->rest = last_colon + 1;
    return 1;
}

static int split_named_place(const char *text, place_parts *parts) {
    return strstr(text, "://") == NULL && split_place(text, parts) && is_word(parts->word, parts->word_length);
}

static int is_web_word(const place_parts *parts) {
    return parts->word_length == sizeof REPO_FILE_WEB_PROVIDER - 1 &&
           strncmp(parts->word, REPO_FILE_WEB_PROVIDER, parts->word_length) == 0;
}

static int is_digit_run(const char *digits, size_t length) {
    if (length == 0 || length > NUMBER_DIGITS_LIMIT) {
        return 0;
    }
    for (size_t index = 0; index < length; index++) {
        if (!is_digit(digits[index])) {
            return 0;
        }
    }
    return 1;
}

static int is_zero_run(const char *digits, size_t length) {
    return is_digit_run(digits, length) && strspn(digits, "0") == length;
}

static int is_place_number(const char *digits) {
    size_t length = strlen(digits);
    return is_digit_run(digits, length) && !is_zero_run(digits, length);
}

static int is_numbered_parts(const place_parts *parts) {
    return is_place_number(parts->rest) && (parts->host == NULL || is_host(parts->host, parts->host_length));
}

static int is_web_parts(const place_parts *parts) {
    return parts->host == NULL && is_domain(parts->rest, strlen(parts->rest));
}

int naula_home_is_numbered_place(const char *text) {
    place_parts parts;
    return split_named_place(text, &parts) && !is_web_word(&parts) && is_numbered_parts(&parts);
}

static const char *numbered_place_fault(const place_parts *parts) {
    if (is_zero_run(parts->rest, strlen(parts->rest))) {
        return "carries the number 0, which is no repository";
    }
    return is_place_number(parts->rest) ? "names a host that is not a host name" : "carries no repository number";
}

static uint64_t number_value(const char *digits) {
    uint64_t value = 0;
    for (const char *digit = digits; *digit != '\0'; digit++) {
        value = value * 10u + (uint64_t)(*digit - '0');
    }
    return value;
}

static naula_status fill_web_place(const char *text, const place_parts *parts, naula_place *place,
                                   naula_refusal *refusal) {
    if (!is_web_parts(parts)) {
        return refuse_place(refusal, text, "does not name a bare web domain");
    }
    place->kind = NAULA_HOME_WEB;
    place->domain = duplicate_range(parts->rest, strlen(parts->rest));
    return place->domain == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status fill_numbered_place(const char *text, const place_parts *parts, naula_place *place,
                                        naula_refusal *refusal) {
    if (!is_numbered_parts(parts)) {
        return refuse_place(refusal, text, numbered_place_fault(parts));
    }
    place->number = number_value(parts->rest);
    place->kind = NAULA_HOME_PROVIDER;
    place->provider = duplicate_range(parts->word, parts->word_length);
    place->host = parts->host == NULL ? NULL : duplicate_range(parts->host, parts->host_length);
    return place->provider == NULL || (parts->host != NULL && place->host == NULL) ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status fill_url_place(const char *text, naula_place *place, naula_refusal *refusal) {
    if (!git_address_is_plain(text)) {
        return refuse_place(refusal, REPO_FILE_HOME_URL, NAULA_HOME_ADDRESS_FAULT);
    }
    place->kind = NAULA_HOME_URL;
    place->url = duplicate_range(text, strlen(text));
    return place->url == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status fill_place(const char *text, naula_place *place, naula_refusal *refusal) {
    place_parts parts;
    if (strstr(text, "://") != NULL) {
        return fill_url_place(text, place, refusal);
    }
    if (!split_named_place(text, &parts)) {
        return refuse_place(refusal, text, "is not <provider>:<number>, web:<domain> or a git url");
    }
    return is_web_word(&parts) ? fill_web_place(text, &parts, place, refusal)
                               : fill_numbered_place(text, &parts, place, refusal);
}

naula_status naula_place_parse(const char *text, naula_place *place, naula_refusal *refusal) {
    if (place->size < offsetof(naula_place, url) + sizeof place->url) {
        return refuse_place(refusal, "", "is read into a place struct smaller than its first shape");
    }
    naula_shape_clear(place, sizeof *place);
    naula_status status = fill_place(text, place, refusal);
    if (status != NAULA_OK) {
        naula_place_release(place);
    }
    return status;
}

static naula_status read_place_member(const cJSON *json, const char *name, const char **out, naula_refusal *refusal) {
    const cJSON *member = cJSON_GetObjectItemCaseSensitive(json, name);
    *out = NULL;
    if (member == NULL) {
        return NAULA_OK;
    }
    if (!cJSON_IsString(member) || member->valuestring == NULL) {
        return refuse_place(refusal, name, "is not a string");
    }
    *out = member->valuestring;
    return NAULA_OK;
}

static naula_status fill_place_members(const char *address, const char *number, const char *domain, naula_place *place,
                                       naula_refusal *refusal) {
    if (address == NULL) {
        return refuse_place(refusal, REPO_FILE_HOME_URL, "is missing: every place has an address git can fetch");
    }
    if (number != NULL && domain != NULL) {
        return refuse_place(refusal, REPO_FILE_PLACE_NUMBER, "stands beside a domain, and a place has one of the two");
    }
    if (number != NULL && !naula_home_is_numbered_place(number)) {
        return refuse_place(refusal, REPO_FILE_PLACE_NUMBER, "is not <provider>:<number>");
    }
    if (domain != NULL && !naula_home_is_domain(domain)) {
        return refuse_place(refusal, REPO_FILE_HOME_DOMAIN, "is not a bare domain name");
    }
    naula_status status = number != NULL ? fill_place(number, place, refusal) : NAULA_OK;
    if (status == NAULA_OK && domain != NULL) {
        place->kind = NAULA_HOME_WEB;
        place->domain = duplicate_range(domain, strlen(domain));
        status = place->domain == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    uint32_t kind = place->kind;
    if (status == NAULA_OK) {
        status = fill_url_place(address, place, refusal);
    }
    place->kind = kind == 0 ? place->kind : kind;
    return status;
}

naula_status naula_place_from_json(const cJSON *json, naula_place *place, naula_refusal *refusal) {
    const char *address = NULL;
    const char *number = NULL;
    const char *domain = NULL;
    if (place->size < offsetof(naula_place, url) + sizeof place->url || !cJSON_IsObject(json)) {
        return refuse_place(refusal, "at", "holds no object, or is read into a struct smaller than its first shape");
    }
    naula_shape_clear(place, sizeof *place);
    naula_status status = read_place_member(json, REPO_FILE_HOME_URL, &address, refusal);
    if (status == NAULA_OK) {
        status = read_place_member(json, REPO_FILE_PLACE_NUMBER, &number, refusal);
    }
    if (status == NAULA_OK) {
        status = read_place_member(json, REPO_FILE_HOME_DOMAIN, &domain, refusal);
    }
    if (status == NAULA_OK) {
        status = fill_place_members(address, number, domain, place, refusal);
    }
    if (status != NAULA_OK) {
        naula_place_release(place);
    }
    return status;
}

static void lowercase(char *text) {
    for (; *text != '\0'; text++) {
        if (*text >= 'A' && *text <= 'Z') {
            *text = (char)(*text + ('a' - 'A'));
        }
    }
}

char *naula_place_text(const naula_place *place) {
    char text[PLACE_TEXT_SIZE];
    char host[PLACE_HOST_SIZE];
    if (place->kind == NAULA_HOME_WEB) {
        snprintf(text, sizeof text, "%s:%s", REPO_FILE_WEB_PROVIDER, place->domain);
        lowercase(text);
    } else if (place->kind == NAULA_HOME_URL) {
        snprintf(text, sizeof text, "%s", place->url);
    } else {
        snprintf(host, sizeof host, "%s", place->host == NULL ? "" : place->host);
        lowercase(host);
        if (strcmp(place->provider, "github") == 0 && strcmp(host, "github.com") == 0) {
            host[0] = '\0';
        }
        snprintf(text, sizeof text, "%s%s%s:%llu", place->provider, host[0] == '\0' ? "" : "@", host,
                 (unsigned long long)place->number);
    }
    return naula_memory_duplicate_text(text);
}
