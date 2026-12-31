#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "cli.h"
#include "memory_testing.h"

#define OUTPUT_SIZE 8192

typedef void (*printer)(FILE *file, const char *text);

static void as_text(FILE *file, const char *text) {
    cli_print_plain(file, text, strlen(text));
}

static void as_format(FILE *file, const char *text) {
    cli_print_plain_format(file, "%s", text);
}

static void as_lines_format(FILE *file, const char *text) {
    cli_print_plain_lines_format(file, "%s\n", text);
}

static void as_made_plain(FILE *file, const char *text) {
    char made[64];
    snprintf(made, sizeof made, "%s", text);
    cli_make_plain(made);
    fputs(made, file);
}

/** What `print` writes for `text`, read back from a file opened so that no line end is changed. */
static const char *printed(printer print, const char *text) {
    static char output[OUTPUT_SIZE];
    FILE *file = fopen("cli_text_test.out", "wb+");
    size_t length = 0;
    CHECK(file != NULL);
    if (file != NULL) {
        print(file, text);
        rewind(file);
        length = fread(output, 1, sizeof output - 1, file);
        fclose(file);
        remove("cli_text_test.out");
    }
    output[length] = '\0';
    return output;
}

static void what_is_plain_stays(void) {
    static const char text[] = "org/left  caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x98\x80 100%";
    check_text(printed(as_text, text), text, "text");
    check_text(printed(as_format, text), text, "a format");
    check_text(printed(cli_print_plain_lines, text), text, "lines");
}

static void what_steers_a_terminal_is_replaced(void) {
    check_text(printed(as_text, "a\033[2Jb\rc\nd\x7F"), "a?[2Jb?c?d?", "controls");
    check_text(printed(as_text, "a\xC2\x9B" "2J\xC2\x85"), "a?2J?", "controls of the upper half");
    check_text(printed(as_text, "a\xE2\x80\xAE" "b\xE2\x81\xA6" "c\xE2\x80\x8F" "d\xD8\x9C"), "a?b?c?d?", "directions");
    check_text(printed(as_text, "a\xE2\x80\xA8" "b"), "a?b", "a line end of Unicode");
    check_text(printed(as_text, "a\x9B\xFF\xC0\x80\xE2\x80"), "a??????", "bytes that are no character");
    check_text(printed(as_format, "a\033b\nc"), "a?b?c", "through a format");
}

static void words_made_plain_are_what_is_printed(void) {
    static const char *const texts[] = {"", "caf\xC3\xA9 \xE2\x82\xAC", "a\033[2Jb\rc\nd\x7F", ("a\xE2\x80\xAE" "b\xD8\x9C"),
                                        "a\x9B\xFF\xC0\x80\xE2\x80"};
    for (size_t index = 0; index < sizeof texts / sizeof texts[0]; index++) {
        char expected[64];
        snprintf(expected, sizeof expected, "%s", printed(as_text, texts[index]));
        check_text(printed(as_made_plain, texts[index]), expected, "made plain");
    }
}

static void lines_are_kept_where_they_are_wanted(void) {
    check_text(printed(cli_print_plain_lines, "a\r\n\tb\rc\033\n"), "a\r\n\tb?c?\n", "lines");
    check_text(printed(as_lines_format, "a\nb\033"), "a\nb?\n", "lines through a format");
}

static void json_is_escaped_and_still_the_same(void) {
    check_text(printed(cli_print_json_line, "{\"a\":\"x\xE2\x80\xAEy\xC2\x85z\x7F\\n\"}"),
               "{\"a\":\"x\\u202ey\\u0085z\\u007f\\n\"}\n", "JSON");
}

static void a_long_text_is_printed_whole(void) {
    static char text[5000];
    memset(text, 'x', sizeof text - 1);
    text[sizeof text - 2] = '\033';
    const char *output = printed(as_format, text);
    CHECK(strlen(output) == sizeof text - 1 && output[sizeof text - 2] == '?');
    naula_memory_fail_at(1);
    output = printed(as_format, text);
    naula_memory_fail_at(0);
    CHECK(strlen(output) == 1023);
}

int main(void) {
    what_is_plain_stays();
    what_steers_a_terminal_is_replaced();
    words_made_plain_are_what_is_printed();
    lines_are_kept_where_they_are_wanted();
    json_is_escaped_and_still_the_same();
    a_long_text_is_printed_whole();
    return check_summary("cli_text_test");
}
