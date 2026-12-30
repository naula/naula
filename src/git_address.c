#include "git_address.h"

#include <string.h>

#include "home_internal.h"
#include "repo_file_rules.h"

#define LETTERS "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
#define DIGITS "0123456789"
#define HEX_DIGITS "0123456789ABCDEFabcdef"
#define PATH_CHARACTERS LETTERS DIGITS "-._~/+@:,=!$&'()*;"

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

/** Whether a `%` starts an encoded character that is no control character. */
static int is_encoded_character(const char *text) {
    int is_encoded = text[1] != '\0' && text[2] != '\0' && strchr(HEX_DIGITS, text[1]) != NULL &&
                     strchr(HEX_DIGITS, text[2]) != NULL;
    int is_delete = is_encoded && text[1] == '7' && (text[2] == 'F' || text[2] == 'f');
    return is_encoded && text[1] != '0' && text[1] != '1' && !is_delete;
}

static int is_path(const char *text) {
    if (text[0] != '/' || text[1] == '\0') {
        return 0;
    }
    while (*text != '\0') {
        if (*text == '%' && is_encoded_character(text)) {
            text += 3;
        } else if (*text != '%' && strchr(PATH_CHARACTERS, *text) != NULL) {
            text++;
        } else {
            return 0;
        }
    }
    return 1;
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
