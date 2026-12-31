#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "cli.h"
#include "naula/memory.h"

#define LINE_SIZE 1024

/**
 * One character of a text: its bytes and its code, or one byte that is no UTF-8. `is_plain` is 0 for what a terminal takes
 * as a command or for a change of the direction it writes in, and for a byte that is no character.
 */
typedef struct text_character {
    size_t length;
    unsigned code;
    int is_plain;
} text_character;

static int is_plain_code(unsigned code) {
    int is_control = code < 0x20 || (code >= 0x7F && code <= 0x9F);
    int is_line_end = code == 0x2028 || code == 0x2029;
    int is_direction = code == 0x061C || code == 0x200E || code == 0x200F || (code >= 0x202A && code <= 0x202E) ||
                       (code >= 0x2066 && code <= 0x2069);
    return !is_control && !is_line_end && !is_direction;
}

static text_character read_character(const char *text, size_t left) {
    const unsigned char *bytes = (const unsigned char *)text;
    size_t length = bytes[0] < 0x80 ? 1 : bytes[0] >= 0xF0 ? 4 : bytes[0] >= 0xE0 ? 3 : bytes[0] >= 0xC2 ? 2 : 0;
    unsigned code = length == 1 ? bytes[0] : length == 0 ? 0 : bytes[0] & (0x7Fu >> length);
    text_character none = {1, bytes[0], 0};
    if (length == 0 || length > left) {
        return none;
    }
    for (size_t index = 1; index < length; index++) {
        if ((bytes[index] & 0xC0) != 0x80) {
            return none;
        }
        code = code << 6 | (bytes[index] & 0x3Fu);
    }
    return (text_character){length, code, is_plain_code(code)};
}

/** Prints the text with every character that is not plain as `?`, but line ends where `keeps_lines`. */
static void print(FILE *file, const char *text, size_t length, int keeps_lines) {
    for (size_t at = 0; at < length;) {
        text_character character = read_character(text + at, length - at);
        int is_return = text[at] == '\r' && at + 1 < length && text[at + 1] == '\n';
        int is_line_end = text[at] == '\n' || text[at] == '\t' || is_return;
        if (character.is_plain || (keeps_lines && is_line_end)) {
            fwrite(text + at, 1, character.length, file);
        } else {
            fputc('?', file);
        }
        at += character.length;
    }
}

void cli_print_plain(FILE *file, const char *text, size_t length) {
    print(file, text, length, 0);
}

void cli_print_plain_lines(FILE *file, const char *text) {
    print(file, text, strlen(text), 1);
}

void cli_make_plain(char *text) {
    size_t length = strlen(text);
    size_t kept = 0;
    for (size_t at = 0; at < length;) {
        text_character character = read_character(text + at, length - at);
        if (character.is_plain) {
            memmove(text + kept, text + at, character.length);
            kept += character.length;
        } else {
            text[kept++] = '?';
        }
        at += character.length;
    }
    text[kept] = '\0';
}

static void print_format(FILE *file, int keeps_lines, const char *format, va_list arguments) {
    char line[LINE_SIZE];
    va_list again;
    va_copy(again, arguments);
    int length = vsnprintf(line, sizeof line, format, arguments);
    char *whole = length < LINE_SIZE ? NULL : naula_memory_allocate((size_t)length + 1);
    if (whole != NULL) {
        vsnprintf(whole, (size_t)length + 1, format, again);
    }
    va_end(again);
    const char *text = whole == NULL ? line : whole;
    print(file, length < 0 ? "" : text, length < 0 ? 0 : strlen(text), keeps_lines);
    naula_memory_release(whole);
}

void cli_print_plain_format(FILE *file, const char *format, ...) {
    va_list arguments;
    va_start(arguments, format);
    print_format(file, 0, format, arguments);
    va_end(arguments);
}

void cli_print_plain_lines_format(FILE *file, const char *format, ...) {
    va_list arguments;
    va_start(arguments, format);
    print_format(file, 1, format, arguments);
    va_end(arguments);
}

void cli_print_json_line(FILE *file, const char *json) {
    size_t length = strlen(json);
    for (size_t at = 0; at < length;) {
        text_character character = read_character(json + at, length - at);
        if (character.is_plain) {
            fwrite(json + at, 1, character.length, file);
        } else {
            fprintf(file, "\\u%04x", character.code);
        }
        at += character.length;
    }
    fputc('\n', file);
}
