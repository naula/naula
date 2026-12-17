#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "disk.h"
#include "naula/memory.h"

#ifndef NAULA_SOURCE_FOLDER
#error "NAULA_SOURCE_FOLDER names the folder of naula's sources"
#endif

/**
 * Text of a host, a repo, git or a path reaches the terminal through cli_print_plain and its forms alone. This reads the
 * sources of the command line and the helper for a statement that prints a text in another way. The files below still hold
 * some; each takes no more, and a number is lowered when one of them goes.
 */
typedef struct known_file {
    const char *name;
    size_t raw;
} known_file;

static const known_file known[] = {
    {"cli/chain_ground.c", 1}, {"cli/chain_print.c", 5}, {"cli/chain_report.c", 2}, {"cli/cli_common.c", 4},
    {"cli/command_add.c", 2}, {"cli/command_adopt.c", 2}, {"cli/command_check.c", 4}, {"cli/command_new.c", 2},
    {"cli/command_org.c", 2}, {"cli/command_repos.c", 7}, {"cli/command_resolve.c", 5}, {"cli/command_retire.c", 3},
    {"cli/command_siblings.c", 4}, {"cli/command_stamp.c", 2}, {"cli/command_update.c", 15}, {"cli/status_print.c", 17},
    {"helper/helper_after.c", 2}, {"helper/helper_homes.c", 2}, {"helper/helper_protocol.c", 1},
    {"helper/helper_resolve.c", 3}, {"helper/helper_transfer.c", 1},
};

static int is_name_character(char character) {
    return character == '_' || (character >= '0' && character <= '9') || (character >= 'a' && character <= 'z') ||
           (character >= 'A' && character <= 'Z');
}

/** Whether the statement at `call`, which starts at the name of a printing function, formats a text. */
static int formats_a_text(const char *call, size_t length) {
    int is_in_text = 0;
    for (size_t at = 0; at < length; at++) {
        if (call[at] == '"' && call[at - 1] != '\\') {
            is_in_text = !is_in_text;
        }
        if (is_in_text && call[at] == '%') {
            size_t kind = at + 1 + strspn(call + at + 1, "-*.0123456789");
            if (call[kind] == 's') {
                return 1;
            }
            at = call[at + 1] == '%' ? at + 1 : at;
        }
    }
    return 0;
}

static size_t statement_length(const char *call) {
    int is_in_text = 0;
    size_t at = 0;
    for (; call[at] != '\0' && (is_in_text || call[at] != ';'); at++) {
        if (call[at] == '\\') {
            at++;
        } else if (call[at] == '"') {
            is_in_text = !is_in_text;
        }
    }
    return at;
}

/** Whether `at` starts a call that prints a text nobody looked at: a format holding one, or one given as it is. */
static int prints_raw(const char *source, const char *at) {
    static const char *const formats[] = {"printf(", "fprintf(", "vprintf(", "vfprintf("};
    static const char *const texts[] = {"puts(", "fputs("};
    if (at > source && is_name_character(at[-1])) {
        return 0;
    }
    for (size_t index = 0; index < sizeof formats / sizeof formats[0]; index++) {
        if (strncmp(at, formats[index], strlen(formats[index])) == 0) {
            return formats_a_text(at, statement_length(at));
        }
    }
    for (size_t index = 0; index < sizeof texts / sizeof texts[0]; index++) {
        size_t length = strlen(texts[index]);
        if (strncmp(at, texts[index], length) == 0) {
            return at[length] != '"' && strchr(at, '(') != NULL;
        }
    }
    return 0;
}

static size_t line_of(const char *source, const char *at) {
    size_t line = 1;
    for (const char *each = source; each < at; each++) {
        line += *each == '\n';
    }
    return line;
}

static size_t allowed_in(const char *name) {
    for (size_t index = 0; index < sizeof known / sizeof known[0]; index++) {
        if (strcmp(known[index].name, name) == 0) {
            return known[index].raw;
        }
    }
    return 0;
}

static void check_file(const char *name) {
    char path[1200];
    uint8_t *bytes = NULL;
    size_t length = 0;
    size_t found = 0;
    unsigned long error = 0;
    snprintf(path, sizeof path, "%s/%s", NAULA_SOURCE_FOLDER, name);
    CHECK(disk_file_read(path, &bytes, &length, &error) == NAULA_OK);
    const char *source = (const char *)bytes;
    for (const char *at = source; at != NULL && *at != '\0'; at++) {
        if (prints_raw(source, at)) {
            found++;
            if (found > allowed_in(name)) {
                fprintf(stderr, "%s:%zu prints a text as it is: use cli_print_plain_lines_format\n", name,
                        line_of(source, at));
            }
        }
    }
    if (found != allowed_in(name)) {
        fprintf(stderr, "{\"%s\", %zu}, where the list says %zu\n", name, found, allowed_in(name));
        check_failures++;
    }
    naula_memory_release(bytes);
}

static size_t check_folder(const char *folder) {
    char path[1200];
    char **names = NULL;
    size_t count = 0;
    size_t checked = 0;
    unsigned long error = 0;
    snprintf(path, sizeof path, "%s/%s", NAULA_SOURCE_FOLDER, folder);
    CHECK(disk_names(path, &names, &count, &error) == NAULA_OK);
    for (size_t index = 0; index < count; index++) {
        size_t length = strlen(names[index]);
        if (length > 2 && strcmp(names[index] + length - 2, ".c") == 0 && strcmp(names[index], "test_forge.c") != 0) {
            char name[300];
            snprintf(name, sizeof name, "%s/%s", folder, names[index]);
            check_file(name);
            checked++;
        }
    }
    disk_names_release(names, count);
    return checked;
}

static void what_prints_a_text_raw_is_told(void) {
    static const char *const raw[] = {"printf(\"%s\\n\", path);", "fprintf(say, \"a %.*s\", 3, path);",
                                      "fprintf(stderr,\n \"one \"\n \"%-*s\", 3, path);", "fputs(path, stdout);",
                                      "puts(path);"};
    static const char *const plain[] = {"printf(\"%zu of 100%%s\", count);", "snprintf(text, sizeof text, \"%s\", path);",
                                        "puts(\"%s\");", "cli_print_plain_format(stdout, \"%s\", path);",
                                        "fputs(\"a text\", stdout); say(\"%s\", path);"};
    for (size_t index = 0; index < sizeof raw / sizeof raw[0]; index++) {
        CHECK(prints_raw(raw[index], raw[index]));
    }
    for (size_t index = 0; index < sizeof plain / sizeof plain[0]; index++) {
        for (const char *at = plain[index]; *at != '\0'; at++) {
            CHECK(!prints_raw(plain[index], at));
        }
    }
}

int main(void) {
    what_prints_a_text_raw_is_told();
    CHECK(check_folder("cli") > 50);
    CHECK(check_folder("helper") > 5);
    return check_summary("raw_printing_test");
}
