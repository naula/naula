#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "check.h"
#include "disk.h"
#include "naula/memory.h"

#if !defined(NAULA_SOURCE_FOLDER) || !defined(NAULA_RAW_PRINTING_LIST)
#error "NAULA_SOURCE_FOLDER names the folder of naula's sources and NAULA_RAW_PRINTING_LIST the list of what prints raw"
#endif

#define STATEMENT_SIZE 2000
#define LIST_LIMIT 400

/**
 * Text of a host, a repo, git or a path reaches the terminal through cli_print_plain and its forms alone. This reads the
 * sources of the command line and the helper for a call of a C or system function that prints, and takes it for raw unless
 * its own text shows that only words of the source and numbers are printed. raw_printing.txt holds every raw one there is,
 * word for word: none is added, and one that goes is taken out of it.
 *
 * @implNote It reads calls, not what becomes of a text. A raw text given to a function of naula's own that prints it is
 * found where that function prints, once, and not at each call; only cli_usage_error's calls are read as well.
 */
typedef enum printed { FORMAT_FIRST, FORMAT_SECOND, TEXT_FIRST, CHARACTER_FIRST, ALWAYS_RAW } printed;

typedef struct printer {
    const char *name;
    printed prints;
} printer;

static const printer printers[] = {
    {"printf", FORMAT_FIRST},      {"fprintf", FORMAT_SECOND}, {"dprintf", FORMAT_SECOND},
    {"cli_usage_error", FORMAT_SECOND}, {"puts", TEXT_FIRST},  {"fputs", TEXT_FIRST},
    {"putchar", CHARACTER_FIRST},  {"fputc", CHARACTER_FIRST}, {"putc", CHARACTER_FIRST},
    {"vprintf", ALWAYS_RAW},       {"vfprintf", ALWAYS_RAW},   {"vdprintf", ALWAYS_RAW},
    {"fwrite", ALWAYS_RAW},        {"write", ALWAYS_RAW},      {"_write", ALWAYS_RAW},
    {"perror", ALWAYS_RAW},        {"psignal", ALWAYS_RAW},    {"wprintf", ALWAYS_RAW},
    {"fwprintf", ALWAYS_RAW},      {"vwprintf", ALWAYS_RAW},   {"vfwprintf", ALWAYS_RAW},
    {"fputws", ALWAYS_RAW},        {"fputwc", ALWAYS_RAW},     {"putwchar", ALWAYS_RAW},
    {"printf_s", ALWAYS_RAW},      {"fprintf_s", ALWAYS_RAW},  {"_cputs", ALWAYS_RAW},
    {"_cprintf", ALWAYS_RAW},      {"WriteFile", ALWAYS_RAW},  {"WriteConsoleA", ALWAYS_RAW},
    {"WriteConsoleW", ALWAYS_RAW},
};

static int is_name_character(char character) {
    return character == '_' || isalnum((unsigned char)character);
}

static const char *skip_spaces(const char *at) {
    while (isspace((unsigned char)*at) || (at[0] == '\\' && (at[1] == '\n' || at[1] == '\r'))) {
        at++;
    }
    return at;
}

/** Past the text or character constant that starts at `at`. */
static const char *skip_constant(const char *at) {
    char quote = *at++;
    while (*at != '\0' && *at != quote) {
        at += at[0] == '\\' && at[1] != '\0' ? 2 : 1;
    }
    return *at == '\0' ? at : at + 1;
}

/** Past the comment or the constant at `at`, else `at` itself. */
static const char *skip_unread(const char *at) {
    if (at[0] == '/' && at[1] == '/') {
        return at + strcspn(at, "\n");
    }
    if (at[0] == '/' && at[1] == '*') {
        const char *end = strstr(at + 2, "*/");
        return end == NULL ? at + strlen(at) : end + 2;
    }
    return at[0] == '"' || at[0] == '\'' ? skip_constant(at) : at;
}

/** Past the argument that starts at `at`: on the comma behind it, or on the bracket that ends the call. */
static const char *skip_argument(const char *at) {
    for (int depth = 0; *at != '\0';) {
        const char *past = skip_unread(at);
        if (past != at) {
            at = past;
            continue;
        }
        if (depth == 0 && (*at == ',' || *at == ')')) {
            break;
        }
        depth += *at == '(' || *at == '[' || *at == '{';
        depth -= *at == ')' || *at == ']' || *at == '}';
        at++;
    }
    return at;
}

typedef enum conversions { OF_NUMBERS, OF_A_TEXT, LEFT_OPEN } conversions;

/** What the text constant at `at` converts as a format. LEFT_OPEN: it ends inside a conversion, as before a PRI name. */
static conversions read_conversions(const char *at) {
    const char *end = skip_constant(at) - 1;
    for (at++; at < end; at++) {
        if (*at != '%') {
            continue;
        }
        at++;
        at += strspn(at, "-+ #'*.0123456789hlLqjztwI");
        if (at >= end) {
            return LEFT_OPEN;
        }
        if (strchr("diouxXeEfFgGaAp%", *at) == NULL) {
            return OF_A_TEXT;
        }
    }
    return OF_NUMBERS;
}

/**
 * Whether what stands between `at` and `end` is written out in the source: text constants beside each other, and as a
 * format no conversion of a text in them, with the PRI names of inttypes.h between.
 */
static int is_written_out(const char *at, const char *end, int is_format) {
    int holds_one = 0;
    conversions read = OF_NUMBERS;
    for (at = skip_spaces(at); at < end; at = skip_spaces(at)) {
        if (read == OF_A_TEXT) {
            return 0;
        }
        if (*at == '"' && read != LEFT_OPEN) {
            read = is_format ? read_conversions(at) : OF_NUMBERS;
            at = skip_constant(at);
            holds_one = 1;
        } else if (read == LEFT_OPEN && strncmp(at, "PRI", 3) == 0) {
            read = OF_NUMBERS;
            while (is_name_character(*at)) {
                at++;
            }
        } else {
            return 0;
        }
    }
    return holds_one && read == OF_NUMBERS;
}

/** Whether the call whose first argument starts at `at` prints a text nobody looked at. */
static int prints_raw(printed prints, const char *at) {
    const char *end = skip_argument(at);
    if (prints == ALWAYS_RAW) {
        return 1;
    }
    if (prints == CHARACTER_FIRST) {
        at = skip_spaces(at);
        return *at != '\'' || skip_spaces(skip_constant(at)) != end;
    }
    if (prints == FORMAT_SECOND) {
        if (*end != ',') {
            return 1;
        }
        at = end + 1;
        end = skip_argument(at);
    }
    return !is_written_out(at, end, prints != TEXT_FIRST);
}

/**
 * The printer the name at `at` is, NULL for another name or for one that is only declared. A name that stands without a
 * call is one given away under another, as by a macro or a pointer; `write` alone is as often a variable's.
 */
static const printer *printer_at(const char *source, const char *at, const char **arguments) {
    size_t length = 0;
    if (at > source && (is_name_character(at[-1]) || at[-1] == '.' || (at[-1] == '>' && at - 1 > source && at[-2] == '-'))) {
        return NULL;
    }
    while (is_name_character(at[length])) {
        length++;
    }
    for (size_t index = 0; index < sizeof printers / sizeof printers[0]; index++) {
        if (strlen(printers[index].name) == length && strncmp(at, printers[index].name, length) == 0) {
            const char *bracket = skip_spaces(at + length);
            *arguments = *bracket == '(' ? bracket + 1 : NULL;
            int is_declared = *bracket == '(' && strncmp(skip_spaces(bracket + 1), "const ", 6) == 0;
            int is_a_variable = *bracket != '(' && strcmp(printers[index].name, "write") == 0;
            return is_declared || is_a_variable ? NULL : &printers[index];
        }
    }
    return NULL;
}

/** The raw call at or after `at`, whose text `statement` receives in one line; NULL where there is no more. */
static const char *next_raw(const char *source, const char *at, char *statement) {
    while (*at != '\0') {
        const char *past = skip_unread(at);
        const char *arguments = NULL;
        const printer *found = past == at && is_name_character(*at) ? printer_at(source, at, &arguments) : NULL;
        if (found != NULL && (arguments == NULL || prints_raw(found->prints, arguments))) {
            const char *end = arguments == NULL ? at + strcspn(at, "\r\n") : arguments;
            while (arguments != NULL && *end != ')' && *end != '\0') {
                end = skip_argument(end);
                end += *end == ',';
            }
            size_t length = 0;
            for (const char *each = at; each <= end && *each != '\0' && length + 1 < STATEMENT_SIZE; each++) {
                int is_space = isspace((unsigned char)*each);
                if (!is_space || (length > 0 && statement[length - 1] != ' ')) {
                    statement[length++] = is_space ? ' ' : *each;
                }
            }
            length -= length > 0 && statement[length - 1] == ' ';
            statement[length] = '\0';
            return at;
        }
        if (past == at && is_name_character(*at)) {
            while (is_name_character(*at)) {
                at++;
            }
        } else {
            at = past == at ? at + 1 : past;
        }
    }
    return NULL;
}

/** The lines of raw_printing.txt, `<file>: <call>`, each struck once a call is found for it. */
typedef struct raw_list {
    char *text;
    char *lines[LIST_LIMIT];
    size_t count;
} raw_list;

static void read_list(raw_list *list) {
    uint8_t *bytes = NULL;
    size_t length = 0;
    unsigned long error = 0;
    memset(list, 0, sizeof *list);
    CHECK(disk_file_read(NAULA_RAW_PRINTING_LIST, &bytes, &length, &error) == NAULA_OK);
    list->text = naula_memory_allocate(length + 1);
    CHECK(list->text != NULL);
    if (bytes != NULL && list->text != NULL) {
        memcpy(list->text, bytes, length);
        list->text[length] = '\0';
        for (char *line = strtok(list->text, "\r\n"); line != NULL && list->count < LIST_LIMIT; line = strtok(NULL, "\r\n")) {
            list->lines[list->count++] = line;
        }
        CHECK(list->count < LIST_LIMIT);
    }
    naula_memory_release(bytes);
}

static int strike(raw_list *list, const char *line) {
    for (size_t index = 0; index < list->count; index++) {
        if (list->lines[index] != NULL && strcmp(list->lines[index], line) == 0) {
            list->lines[index] = NULL;
            return 1;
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

static void check_file(raw_list *list, const char *name) {
    char path[1200];
    uint8_t *bytes = NULL;
    size_t length = 0;
    unsigned long error = 0;
    char statement[STATEMENT_SIZE];
    snprintf(path, sizeof path, "%s/%s", NAULA_SOURCE_FOLDER, name);
    CHECK(disk_file_read(path, &bytes, &length, &error) == NAULA_OK);
    const char *source = (const char *)bytes;
    const char *at = source == NULL ? NULL : next_raw(source, source, statement);
    while (at != NULL) {
        char line[STATEMENT_SIZE + 300];
        snprintf(line, sizeof line, "%s: %s", name, statement);
        if (!strike(list, line)) {
            fprintf(stderr, "line %zu may print a text as it is: use cli_print_plain_lines_format\n%s\n", line_of(source, at),
                    line);
            check_failures++;
        }
        while (is_name_character(*at)) {
            at++;
        }
        at = next_raw(source, at, statement);
    }
    naula_memory_release(bytes);
}

static size_t check_folder(raw_list *list, const char *folder) {
    char path[1200];
    char **names = NULL;
    size_t count = 0;
    size_t checked = 0;
    unsigned long error = 0;
    snprintf(path, sizeof path, "%s/%s", NAULA_SOURCE_FOLDER, folder);
    CHECK(disk_names(path, &names, &count, &error) == NAULA_OK);
    for (size_t index = 0; index < count; index++) {
        size_t length = strlen(names[index]);
        int is_source = length > 2 && (strcmp(names[index] + length - 2, ".c") == 0 ||
                                       strcmp(names[index] + length - 2, ".h") == 0);
        if (is_source && strcmp(names[index], "test_forge.c") != 0) {
            char name[300];
            snprintf(name, sizeof name, "%s/%s", folder, names[index]);
            check_file(list, name);
            checked++;
        }
    }
    disk_names_release(names, count);
    return checked;
}

static void what_prints_a_text_raw_is_told(void) {
    static const char *const raw[] = {
        "printf(\"%s\\n\", path);",
        "fprintf(say, \"a %.*s\", 3, path);",
        "fprintf(stderr,\n \"one \"\n \"%-*s\", 3, path);",
        "fputs(path, stdout);",
        "puts(path);",
        "printf (\"%s\", path);",
        "printf(path);",
        "printf(format, path);",
        "printf(\"%d\" FORMAT, 1, path);",
        "vfprintf(stdout, format, arguments);",
        "cli_usage_error(\"sync\", \"%s\", path);",
        "cli_usage_error(\"sync\", path);",
        "fwrite(path, 1, length, stdout);",
        "for (; *path; path++) fputc(*path, stdout);",
        "putchar(path[0]);",
        "call(\"ends in \\\\\"); printf(\"%s\", path);",
        "call('\"'); printf(\"%s\", path);",
        "printf(\"%hs\", path);",
        "printf(\"%ls\", path);",
        "printf(\"%#s\", path);",
        "printf(\"%c\", path[0]);",
        "printf(\"%\" \"s\", path);",
        "printf(\"%\", path);",
        "printf(\"%d%%%s\", 1, path);",
        "puts(is_one ? \"one\" : path);",
        "#define say printf\n",
        "int (*say)(const char *, FILE *) = fputs;",
        "(printf)(\"a text\");",
        "printf(/* a \" in a comment */ \"%s\", path);",
        "write(1, path, length);",
        "perror(path);",
    };
    static const char *const plain[] = {
        "printf(\"%zu of 100%%s\", count);",
        "snprintf(text, sizeof text, \"%s\", path);",
        "puts(\"%s\");",
        "cli_print_plain_format(stdout, \"%s\", path);",
        "fputs(\"a text\", stdout); say(\"%s\", path);",
        "printf(\"%\" PRIu64 \" of %5.1f, %#x\\n\", count, share, flags);",
        "fputc('\\n', stdout); putchar('\\'');",
        "cli_usage_error(\"sync\", \"takes %zu\", count);",
        "int cli_usage_error(const char *command, const char *format, ...);",
        "/* printf(\"%s\", path) */ // puts(path)\n",
        "call(\"printf(path)\"); own->write(path); disk.puts(path);",
    };
    char statement[STATEMENT_SIZE];
    for (size_t index = 0; index < sizeof raw / sizeof raw[0]; index++) {
        if (next_raw(raw[index], raw[index], statement) == NULL) {
            fprintf(stderr, "taken for plain: %s\n", raw[index]);
            check_failures++;
        }
    }
    for (size_t index = 0; index < sizeof plain / sizeof plain[0]; index++) {
        if (next_raw(plain[index], plain[index], statement) != NULL) {
            fprintf(stderr, "taken for raw: %s\n", plain[index]);
            check_failures++;
        }
    }
    CHECK(next_raw("x; fputs(a,\n     b(c, d));", "x; fputs(a,\n     b(c, d));", statement) != NULL);
    CHECK(strcmp(statement, "fputs(a, b(c, d))") == 0);
}

int main(void) {
    raw_list list;
    what_prints_a_text_raw_is_told();
    read_list(&list);
    CHECK(check_folder(&list, "cli") > 100);
    CHECK(check_folder(&list, "helper") > 5);
    for (size_t index = 0; index < list.count; index++) {
        if (list.lines[index] != NULL) {
            fprintf(stderr, "is there no more, so take it out of raw_printing.txt: %s\n", list.lines[index]);
            check_failures++;
        }
    }
    naula_memory_release(list.text);
    return check_summary("raw_printing_test");
}
