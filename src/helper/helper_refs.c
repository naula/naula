#include <string.h>

#include "helper.h"

#define REFS_PREFIX "refs/"

static int is_forbidden_character(unsigned char character) {
    return character < 0x20 || character == 0x7f || strchr(" ~^:?*[\\", character) != NULL;
}

/** One `/`-separated part of a ref name as `git check-ref-format` takes it: not empty, no leading `.`, no `.lock`. */
static int is_valid_component(const char *component, size_t length) {
    static const char lock[] = ".lock";
    size_t lock_length = sizeof lock - 1;
    return length > 0 && component[0] != '.' &&
           !(length >= lock_length && strncmp(component + length - lock_length, lock, lock_length) == 0);
}

/** `git check-ref-format --allow-onelevel`, written out, so a name is judged before any git sees it. */
static int passes_ref_format(const char *name) {
    size_t length = strlen(name);
    if (length == 0 || strcmp(name, "@") == 0 || name[length - 1] == '.' || strstr(name, "..") != NULL ||
        strstr(name, "@{") != NULL) {
        return 0;
    }
    for (size_t index = 0; index < length; index++) {
        if (is_forbidden_character((unsigned char)name[index])) {
            return 0;
        }
    }
    for (const char *component = name;;) {
        const char *slash = strchr(component, '/');
        size_t component_length = slash == NULL ? strlen(component) : (size_t)(slash - component);
        if (!is_valid_component(component, component_length)) {
            return 0;
        }
        if (slash == NULL) {
            return 1;
        }
        component = slash + 1;
    }
}

int helper_ref_name_is_valid(const char *name) {
    return name != NULL && (strcmp(name, "HEAD") == 0 ||
                            (strncmp(name, REFS_PREFIX, strlen(REFS_PREFIX)) == 0 && passes_ref_format(name)));
}

int helper_object_is_valid(const char *text) {
    size_t length = text == NULL ? 0 : strspn(text, "0123456789abcdef");
    return (length == 40 || length == 64) && text[length] == '\0';
}

naula_status helper_refuse_ref_name(const char *name, naula_refusal *refusal) {
    naula_refuse(refusal, "ref-name-invalid", "ask whoever runs the primary why it holds such a ref",
                 "\"%.200s\" is no ref name git checks, or does not start with refs/; nothing was run with it", name);
    return NAULA_REFUSED;
}
