#include "git_address.h"

#include <string.h>

#include "home_internal.h"
#include "repo_file_rules.h"

#define LETTERS "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
#define DIGITS "0123456789"
#define HEX_DIGITS "0123456789ABCDEFabcdef"
#define UNRESERVED LETTERS DIGITS "-._~"
#define SEGMENT_CHARACTERS UNRESERVED "+@:,=!$&'()*;"

static int is_letter_digit_or(char character, const char *others) {
    return character != '\0' && (strchr(LETTERS DIGITS, character) != NULL || strchr(others, character) != NULL);
}

/** The text after the `user@` of an ssh address, or `text` where it names none. */
static const char *skip_user(const char *text) {
    const char *end = text;
    if (!is_letter_digit_or(*text, "_")) {
        return text;
    }
    while (is_letter_digit_or(*end, "._-")) {
        end++;
    }
    return *end == '@' ? end + 1 : text;
}

/** The text after a host, an IPv6 one in brackets included; NULL where none stands there. */
static const char *skip_host(const char *text) {
    if (*text == '[') {
        size_t length = strspn(text + 1, HEX_DIGITS ":.");
        int is_closed = text[1 + length] == ']';
        return is_closed && length >= 2 && length <= REPO_FILE_NUMERIC_HOST_LENGTH_LIMIT ? text + length + 2 : NULL;
    }
    size_t length = strspn(text, LETTERS DIGITS ".-");
    int starts_well = *text != '.' && *text != '-';
    return starts_well && length > 0 && length <= REPO_FILE_DOMAIN_LENGTH_LIMIT ? text + length : NULL;
}

static const char *skip_port(const char *text) {
    if (*text != ':') {
        return text;
    }
    size_t length = strspn(text + 1, DIGITS);
    return length > 0 && length <= REPO_FILE_PORT_DIGITS_LIMIT ? text + length + 1 : NULL;
}

/** The value of a hex digit, or a value past every encoded character for anything else. */
static unsigned hex_value(char digit) {
    static const char digits[] = "0123456789abcdef";
    char lowered = digit >= 'A' && digit <= 'F' ? (char)(digit + ('a' - 'A')) : digit;
    const char *found = lowered == '\0' ? NULL : strchr(digits, lowered);
    return found == NULL ? 0x1000u : (unsigned)(found - digits);
}

/** Whether a `%` starts an encoded character, and one that is no control character and has no plain spelling too. */
static int is_encoded_character(const char *text) {
    unsigned code = hex_value(text[1]) * 16 + (text[1] == '\0' ? 0 : hex_value(text[2]));
    int is_plain = code < 0x80 && strchr(UNRESERVED "/", (int)code) != NULL;
    return code >= 0x20 && code <= 0xFF && code != 0x7F && !is_plain;
}

static size_t segment_length(const char *text) {
    size_t length = 0;
    while (text[length] != '\0') {
        int is_plain = strchr(SEGMENT_CHARACTERS, text[length]) != NULL;
        if (!is_plain && (text[length] != '%' || !is_encoded_character(text + length))) {
            break;
        }
        length += is_plain ? 1 : 3;
    }
    return length;
}

/** Whether a segment names something, and not where it stands (`.`, `..`) or whose home it is in (`~`). */
static int is_name(const char *segment, size_t length) {
    int is_dots = (length == 1 || length == 2) && strspn(segment, ".") >= length;
    return length > 0 && !is_dots && !(length == 1 && *segment == '~');
}

static int repeats_its_ending(const char *segment, size_t length) {
    static const char twice[] = ".git.git";
    return length >= sizeof twice - 1 && strncmp(segment + length - (sizeof twice - 1), twice, sizeof twice - 1) == 0;
}

/** @implNote A second spelling of one path would hide a private repo from the question whose repo is there. */
static int is_path(const char *text) {
    const char *segment = text;
    size_t length = 0;
    while (*text == '/' && (length == 0 || text[1] != '\0')) {
        segment = text + 1;
        length = segment_length(segment);
        if (!is_name(segment, length)) {
            return 0;
        }
        text = segment + length;
    }
    return length > 0 && (*text == '\0' || strcmp(text, "/") == 0) && !repeats_its_ending(segment, length);
}

int git_address_is_plain(const char *text) {
    static const char https[] = "https://";
    static const char ssh[] = "ssh://";
    const char *rest = NULL;
    if (strncmp(text, https, sizeof https - 1) == 0) {
        rest = text + sizeof https - 1;
    } else if (strncmp(text, ssh, sizeof ssh - 1) == 0) {
        rest = skip_user(text + sizeof ssh - 1);
    }
    rest = rest == NULL ? NULL : skip_host(rest);
    rest = rest == NULL ? NULL : skip_port(rest);
    return rest != NULL && strlen(text) <= REPO_FILE_URL_LENGTH_LIMIT && is_path(rest);
}
