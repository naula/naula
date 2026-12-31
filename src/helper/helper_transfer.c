#include <string.h>

#include "helper.h"
#include "naula/git.h"
#include "naula/memory.h"

/** A push takes at most 30 arguments from naula; this many refs leave room for the command and the url. */
#define REFS_PER_GIT 24
#define SYMREF_PREFIX "ref: "

static void release_refs(helper *session) {
    for (size_t index = 0; index < session->ref_count; index++) {
        naula_memory_release(session->refs[index].name);
        naula_memory_release(session->refs[index].target);
    }
    naula_memory_release(session->refs);
    session->refs = NULL;
    session->ref_count = 0;
}

static size_t count_lines(const char *text) {
    size_t count = 1;
    for (const char *at = strchr(text, '\n'); at != NULL; at = strchr(at + 1, '\n')) {
        count++;
    }
    return count;
}

/**
 * One line of `git ls-remote --symref`: `<object>\t<name>`, or `ref: <target>\t<name>`; a peeled tag is left out. A
 * name, target or object out of shape refuses the whole list.
 */
static naula_status add_ref(helper *session, const char *line, size_t length, naula_refusal *refusal) {
    const char *tab = memchr(line, '\t', length);
    if (tab == NULL) {
        naula_refuse(refusal, "ref-list-unreadable", "ask whoever runs the home what it answers",
                     "git ls-remote printed a line naula cannot read: %.*s", (int)(length > 200 ? 200 : length), line);
        return NAULA_REFUSED;
    }
    size_t name_length = length - (size_t)(tab + 1 - line);
    if (name_length >= 3 && strncmp(tab + 1 + name_length - 3, "^{}", 3) == 0) {
        return NAULA_OK;
    }
    helper_ref *ref = &session->refs[session->ref_count];
    memset(ref, 0, sizeof *ref);
    int is_symref = strncmp(line, SYMREF_PREFIX, strlen(SYMREF_PREFIX)) == 0;
    size_t value_length = (size_t)(tab - line);
    if (is_symref) {
        ref->target = cli_format("%.*s", (int)(value_length - strlen(SYMREF_PREFIX)), line + strlen(SYMREF_PREFIX));
    } else if (value_length < sizeof ref->object) {
        snprintf(ref->object, sizeof ref->object, "%.*s", (int)value_length, line);
    } else {
        return helper_refuse_ref_name("(an object id too long)", refusal);
    }
    ref->name = cli_format("%.*s", (int)name_length, tab + 1);
    naula_status status = ref->name == NULL || (is_symref && ref->target == NULL) ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    if (status == NAULA_OK && !helper_ref_name_is_valid(ref->name)) {
        status = helper_refuse_ref_name(ref->name, refusal);
    } else if (status == NAULA_OK && is_symref && !helper_ref_name_is_valid(ref->target)) {
        status = helper_refuse_ref_name(ref->target, refusal);
    } else if (status == NAULA_OK && !is_symref && !helper_object_is_valid(ref->object)) {
        status = helper_refuse_ref_name(ref->object, refusal);
    }
    if (status != NAULA_OK) {
        naula_memory_release(ref->name);
        naula_memory_release(ref->target);
        return status;
    }
    session->ref_count++;
    return NAULA_OK;
}

static naula_status read_refs(helper *session, const char *output, naula_refusal *refusal) {
    release_refs(session);
    session->refs = naula_memory_allocate(count_lines(output) * sizeof *session->refs);
    if (session->refs == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    naula_status status = NAULA_OK;
    for (const char *line = output; status == NAULA_OK && *line != '\0';) {
        size_t length = strcspn(line, "\r\n");
        status = add_ref(session, line, length, refusal);
        line += length;
        line += strspn(line, "\r\n");
    }
    return status;
}

naula_status helper_list(helper *session, naula_refusal *refusal) {
    naula_status status = helper_resolve(session, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    const char *arguments[] = {"ls-remote", "--symref", "--end-of-options", session->url, NULL};
    naula_run_result result;
    status = cli_git(NULL, arguments, &result, refusal);
    if (status == NAULA_OK) {
        status = read_refs(session, result.output, refusal);
        naula_run_result_release(&result);
    }
    return status;
}

const char *helper_remote_object(const helper *session, const char *name) {
    for (size_t index = 0; index < session->ref_count; index++) {
        const helper_ref *ref = &session->refs[index];
        if (ref->target == NULL && strcmp(ref->name, name) == 0) {
            return ref->object;
        }
    }
    return NULL;
}

static naula_status refuse_without_repository(naula_refusal *refusal) {
    naula_refuse(refusal, "no-repository", "run git inside the repository the remote belongs to",
                 "git named no repository for the helper to fetch into or push from");
    return NAULA_REFUSED;
}

naula_status helper_fetch(helper *session, char *const *names, size_t count, naula_refusal *refusal) {
    naula_status status =
        session->git_dir == NULL ? refuse_without_repository(refusal) : helper_resolve(session, refusal);
    for (size_t index = 0; status == NAULA_OK && index < count; index++) {
        if (!helper_ref_name_is_valid(names[index])) {
            status = helper_refuse_ref_name(names[index], refusal);
        }
    }
    for (size_t first = 0; status == NAULA_OK && first < count; first += REFS_PER_GIT) {
        const char *arguments[REFS_PER_GIT + 6] = {"fetch", "--quiet", "--no-tags", "--end-of-options", session->url};
        size_t used = 5;
        for (size_t index = first; index < count && index < first + REFS_PER_GIT; index++) {
            arguments[used++] = names[index];
        }
        arguments[used] = NULL;
        naula_run_result result;
        status = helper_git(session, arguments, &result, refusal);
        if (status == NAULA_OK) {
            naula_run_result_release(&result);
        }
    }
    session->fetched = session->fetched || status == NAULA_OK;
    return status;
}

static helper_push_spec *spec_for(helper_push_spec *specs, size_t count, const char *destination, size_t length) {
    for (size_t index = 0; index < count; index++) {
        if (strlen(specs[index].destination) == length && strncmp(specs[index].destination, destination, length) == 0) {
            return &specs[index];
        }
    }
    return NULL;
}

/** One `--porcelain` line of git push, `<flag>\t<source>:<destination>\t<summary>`: `!` refused the ref. */
static void read_porcelain_line(helper_push_spec *specs, size_t count, const char *line, size_t length) {
    const char *first_tab = memchr(line, '\t', length);
    const char *second_tab =
        first_tab == NULL ? NULL : memchr(first_tab + 1, '\t', length - (size_t)(first_tab + 1 - line));
    if (first_tab == NULL || second_tab == NULL || first_tab != line + 1) {
        return;
    }
    const char *colon = second_tab;
    while (colon > first_tab && *colon != ':') {
        colon--;
    }
    helper_push_spec *spec =
        colon == first_tab ? NULL : spec_for(specs, count, colon + 1, (size_t)(second_tab - colon - 1));
    if (spec == NULL) {
        return;
    }
    if (line[0] == '!') {
        snprintf(spec->answer, sizeof spec->answer, "error %s %.*s", spec->destination,
                 (int)(length - (size_t)(second_tab + 1 - line)), second_tab + 1);
    } else {
        snprintf(spec->answer, sizeof spec->answer, "ok %s", spec->destination);
    }
}

static void read_porcelain(helper_push_spec *specs, size_t count, const char *output) {
    for (const char *line = output; *line != '\0';) {
        size_t length = strcspn(line, "\r\n");
        read_porcelain_line(specs, count, line, length);
        line += length;
        line += strspn(line, "\r\n");
    }
}

static void answer_unreported(helper_push_spec *specs, size_t count, const char *why) {
    size_t length = strcspn(why, "\r\n");
    for (size_t index = 0; index < count; index++) {
        if (specs[index].answer[0] == '\0') {
            snprintf(specs[index].answer, sizeof specs[index].answer, "error %s %.*s", specs[index].destination,
                     (int)(length == 0 ? strlen("not pushed") : length), length == 0 ? "not pushed" : why);
        }
    }
}

static void send_chunk(helper *session, const char *url, helper_push_spec *specs, size_t count) {
    char *texts[REFS_PER_GIT];
    const char *arguments[REFS_PER_GIT + 5] = {"push", "--porcelain", "--end-of-options", url};
    size_t used = 4;
    for (size_t index = 0; index < count; index++) {
        texts[index] = cli_format("%s%s:%s", specs[index].force ? "+" : "", specs[index].source,
                                  specs[index].destination);
        arguments[used++] = texts[index] == NULL ? "" : texts[index];
    }
    arguments[used] = NULL;
    naula_run_result result;
    naula_refusal refusal = cli_fresh_refusal();
    memset(&result, 0, sizeof result);
    naula_status status = naula_git_push(session->git_dir, url, arguments, NULL, &result, &refusal);
    naula_providers_forget(session->context.providers);
    if (status == NAULA_OK) {
        read_porcelain(specs, count, result.output);
        if (result.exit_code != 0) {
            fprintf(stderr, "%s", result.error);
        }
    }
    answer_unreported(specs, count, status == NAULA_OK ? result.error : refusal.detail);
    naula_run_result_release(&result);
    for (size_t index = 0; index < count; index++) {
        naula_memory_release(texts[index]);
    }
}

void helper_send_to(helper *session, const char *url, helper_push_spec *specs, size_t count) {
    for (size_t first = 0; first < count; first += REFS_PER_GIT) {
        send_chunk(session, url, specs + first, count - first < REFS_PER_GIT ? count - first : REFS_PER_GIT);
    }
}
