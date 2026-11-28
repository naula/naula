#include <stdarg.h>
#include <string.h>

#include "helper.h"
#include "naula/memory.h"

/** One line of git's, its line end removed; 0 at the end of the input. */
static int read_line(FILE *input, char line[HELPER_LINE_SIZE]) {
    if (fgets(line, HELPER_LINE_SIZE, input) == NULL) {
        return 0;
    }
    line[strcspn(line, "\r\n")] = '\0';
    return 1;
}

static void answer(const helper *session, const char *format, ...) {
    va_list arguments;
    va_start(arguments, format);
    vfprintf(session->protocol, format, arguments);
    va_end(arguments);
}

static int serve_list(helper *session) {
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = helper_list(session, &refusal);
    if (status != NAULA_OK) {
        helper_print_refusal("naula", &refusal);
        return 1;
    }
    for (size_t index = 0; index < session->ref_count; index++) {
        const helper_ref *ref = &session->refs[index];
        answer(session, "%s%s %s\n", ref->target == NULL ? "" : "@", ref->target == NULL ? ref->object : ref->target,
               ref->name);
    }
    answer(session, "\n");
    return 0;
}

static void release_texts(char **texts, size_t count) {
    for (size_t index = 0; index < count; index++) {
        naula_memory_release(texts[index]);
    }
}

/** A batch of `fetch <object> <name>` lines, the first already read, ended by a blank line. */
static int serve_fetch(helper *session, FILE *input, char *line) {
    char *names[HELPER_BATCH_LIMIT];
    size_t count = 0;
    int failed = 0;
    do {
        const char *name = strchr(line + strlen("fetch "), ' ');
        if (name == NULL || count == HELPER_BATCH_LIMIT) {
            failed = 1;
        } else if ((names[count] = naula_memory_duplicate_text(name + 1)) == NULL) {
            failed = 1;
        } else {
            count++;
        }
    } while (read_line(input, line) && line[0] != '\0');
    naula_refusal refusal = cli_fresh_refusal();
    if (failed) {
        naula_refuse(&refusal, "fetch-unreadable", "fetch fewer refs at once",
                     "git asked for more than %d refs at once, or for one written in a way the helper cannot read",
                     HELPER_BATCH_LIMIT);
    }
    naula_status status = failed ? NAULA_REFUSED : helper_fetch(session, names, count, &refusal);
    release_texts(names, count);
    if (status != NAULA_OK) {
        helper_print_refusal("naula", &refusal);
        return 1;
    }
    answer(session, "\n");
    return 0;
}

/** Reads `[+]<source>:<destination>`; 0 for a spec written otherwise. */
static int read_spec(const char *text, helper_push_spec *spec) {
    memset(spec, 0, sizeof *spec);
    spec->force = text[0] == '+';
    text += spec->force;
    const char *colon = strchr(text, ':');
    if (colon == NULL || colon[1] == '\0') {
        return 0;
    }
    spec->source = cli_format("%.*s", (int)(colon - text), text);
    spec->destination = naula_memory_duplicate_text(colon + 1);
    return spec->source != NULL && spec->destination != NULL;
}

static void release_specs(helper_push_spec *specs, size_t count) {
    for (size_t index = 0; index < count; index++) {
        naula_memory_release(specs[index].source);
        naula_memory_release(specs[index].destination);
    }
}

/** A batch of `push <spec>` lines, the first already read, ended by a blank line; each ref gets its own answer. */
static int serve_push(helper *session, FILE *input, char *line) {
    static helper_push_spec specs[HELPER_BATCH_LIMIT];
    size_t count = 0;
    int failed = 0;
    do {
        if (count == HELPER_BATCH_LIMIT || !read_spec(line + strlen("push "), &specs[count])) {
            failed = 1;
            if (count < HELPER_BATCH_LIMIT) {
                release_specs(&specs[count], 1);
            }
        } else {
            count++;
        }
    } while (read_line(input, line) && line[0] != '\0');
    if (failed) {
        fprintf(stderr, "naula: push-unreadable: git asked to push more than %d refs at once, or a ref written in a "
                        "way the helper cannot read; nothing was sent\n",
                HELPER_BATCH_LIMIT);
        release_specs(specs, count);
        return 1;
    }
    helper_push(session, specs, count);
    for (size_t index = 0; index < count; index++) {
        answer(session, "%s\n", specs[index].answer);
    }
    answer(session, "\n");
    release_specs(specs, count);
    return 0;
}

static int serve_one(helper *session, FILE *input, char *line) {
    if (strcmp(line, "capabilities") == 0) {
        answer(session, "fetch\npush\n\n");
        return 0;
    }
    if (strcmp(line, "list") == 0 || strcmp(line, "list for-push") == 0) {
        return serve_list(session);
    }
    if (strncmp(line, "fetch ", strlen("fetch ")) == 0) {
        return serve_fetch(session, input, line);
    }
    if (strncmp(line, "push ", strlen("push ")) == 0) {
        return serve_push(session, input, line);
    }
    fprintf(stderr, "naula: unsupported-command: git asked for \"%s\", which git-remote-naula does not offer\n", line);
    return 1;
}

int helper_serve(helper *session, FILE *input) {
    char line[HELPER_LINE_SIZE];
    while (read_line(input, line) && line[0] != '\0') {
        int failed = serve_one(session, input, line);
        fflush(session->protocol);
        if (failed) {
            return 1;
        }
    }
    fflush(session->protocol);
    helper_finish(session);
    return 0;
}
