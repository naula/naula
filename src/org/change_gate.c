#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

#include "disk.h"
#include "download/sha256.h"
#include "naula/git.h"
#include "naula/memory.h"
#include "naula/org_change.h"
#include "naula/repo_file.h"
#include "naula/run.h"

#define HEX_LIMIT 64
#define SIGNER_PRINCIPAL "naula-signer"
#define SSH_SIGNATURE_START "-----BEGIN SSH SIGNATURE-----"

static const char *const SIGNERS_FIX =
    "write one public key per line in the secrets place's signers file, as ssh-keygen prints it: <type> <base64>";
static const char *const ACCEPT_FIX = "check what the change does, then run again with --accept-org <org>";

typedef struct text {
    char *bytes;
    size_t length;
    size_t capacity;
    int failed;
} text;

static void add(text *into, const char *piece) {
    size_t more = piece == NULL ? 0 : strlen(piece);
    if (into->failed || more == 0) {
        return;
    }
    if (into->length + more + 1 > into->capacity) {
        size_t capacity = (into->length + more + 1) * 2;
        char *grown = naula_memory_reallocate(into->bytes, capacity);
        if (grown == NULL) {
            into->failed = 1;
            return;
        }
        into->bytes = grown;
        into->capacity = capacity;
    }
    memcpy(into->bytes + into->length, piece, more);
    into->length += more;
    into->bytes[into->length] = '\0';
}

static int same(const text *left, const text *right) {
    return left->length == right->length && (left->length == 0 || memcmp(left->bytes, right->bytes, left->length) == 0);
}

static void release_text(text *released) {
    naula_memory_release(released->bytes);
    memset(released, 0, sizeof *released);
}

/** What one version of the declaring repo says in each gated member, one text per member, compared byte for byte. */
typedef struct gated_state {
    text name;
    text accounts;
    text hold;
    text rules;
    text visibility;
    naula_repo_file *file;
} gated_state;

static void add_reference(text *into, const naula_reference *reference) {
    add(into, reference->id);
    add(into, "|");
    add(into, reference->url);
    for (size_t index = 0; index < reference->at_count; index++) {
        char *place = naula_place_text(&reference->at[index]);
        if (place == NULL) {
            into->failed = 1;
            return;
        }
        add(into, "|");
        add(into, place);
        naula_memory_release(place);
    }
    add(into, "\n");
}

static void add_accounts(text *into, const naula_org_declaration *org) {
    size_t placement_count = 0;
    const naula_placement *placements = naula_org_placements(org, &placement_count);
    add(into, "org|");
    add(into, org->name);
    add(into, "\n");
    for (size_t index = 0; index < org->account_count; index++) {
        add(into, "account|");
        add(into, org->accounts[index].provider);
        add(into, "|");
        add(into, org->accounts[index].host);
        add(into, "|");
        add(into, org->accounts[index].account);
        add(into, index < placement_count && placements[index].in_parent ? "|in-parent\n" : "|own\n");
    }
    for (size_t index = 0; index < org->suborg_count; index++) {
        add_accounts(into, &org->suborgs[index]);
    }
    add(into, "end\n");
}

/** The top org's own `name` is left out, so renaming the org reads as no change to its rules. */
static void add_rules(text *into, const naula_org_declaration *org, int is_top) {
    add(into, "org|");
    add(into, is_top ? NULL : org->name);
    add(into, "|");
    add(into, org->rules);
    add(into, "\n");
    const naula_reference *repo = naula_org_rules_repo(org);
    if (repo != NULL) {
        add_reference(into, repo);
    }
    for (size_t index = 0; index < org->suborg_count; index++) {
        add_rules(into, &org->suborgs[index], 0);
    }
    add(into, "end\n");
}

/** The top org's own `name` is left out, as in add_rules, so a rename alone is no visibility change. */
static void add_visibility(text *into, const naula_org_declaration *org, int is_top) {
    static const char *const words[] = {"unstated", "private", "public"};
    int visibility = naula_org_visibility(org);
    add(into, is_top ? NULL : org->name);
    add(into, "|");
    add(into, visibility >= 0 && visibility <= 2 ? words[visibility] : "other");
    add(into, "|");
    for (size_t index = 0; index < org->suborg_count; index++) {
        add_visibility(into, &org->suborgs[index], 0);
    }
}

static void project(gated_state *state) {
    const naula_org_declaration *org = state->file == NULL ? NULL : state->file->org;
    if (org == NULL) {
        add(&state->name, "none");
        return;
    }
    add(&state->name, org->name);
    add_accounts(&state->accounts, org);
    for (size_t index = 0; index < org->hold_count; index++) {
        add_reference(&state->hold, &org->hold[index]);
    }
    add_rules(&state->rules, org, 1);
    add_visibility(&state->visibility, org, 1);
}

static void release_state(gated_state *state) {
    release_text(&state->name);
    release_text(&state->accounts);
    release_text(&state->hold);
    release_text(&state->rules);
    release_text(&state->visibility);
    if (state->file != NULL) {
        naula_repo_file_release(state->file);
        naula_memory_release(state->file);
    }
    memset(state, 0, sizeof *state);
}

static int state_failed(const gated_state *state) {
    return state->name.failed || state->accounts.failed || state->hold.failed || state->rules.failed ||
           state->visibility.failed;
}

static naula_status run_git(const char *repository, const char *const *arguments, naula_run_result *result,
                            naula_refusal *refusal) {
    memset(result, 0, sizeof *result);
    result->size = sizeof *result;
    return naula_git_run(repository, arguments, NULL, 0, result, refusal);
}

/**
 * The gated members of `repo.json` at `commit`. A version naula cannot read counts as changing every gated member,
 * so it is never applied without a signature or an acceptance.
 */
static naula_status read_state(const char *repository, const char *commit, gated_state *state,
                               naula_refusal *refusal) {
    memset(state, 0, sizeof *state);
    char object[HEX_LIMIT + 16];
    snprintf(object, sizeof object, "%s:repo.json", commit);
    const char *arguments[] = {"cat-file", "blob", object, NULL};
    naula_run_result result;
    naula_status status = run_git(repository, arguments, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    if (result.exit_code != 0) {
        naula_run_result_release(&result);
        add(&state->name, "none");
        return state_failed(state) ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    state->file = naula_memory_allocate(sizeof *state->file);
    if (state->file == NULL) {
        naula_run_result_release(&result);
        return NAULA_OUT_OF_MEMORY;
    }
    memset(state->file, 0, sizeof *state->file);
    state->file->size = sizeof *state->file;
    naula_refusal ignored;
    memset(&ignored, 0, sizeof ignored);
    ignored.size = sizeof ignored;
    status = naula_repo_file_parse_past((const uint8_t *)result.output, result.output_length, state->file, &ignored);
    naula_run_result_release(&result);
    if (status == NAULA_OUT_OF_MEMORY) {
        return status;
    }
    if (status != NAULA_OK) {
        naula_repo_file_release(state->file);
        naula_memory_release(state->file);
        state->file = NULL;
        add(&state->name, "unreadable|");
        add(&state->name, commit);
        add(&state->accounts, commit);
        add(&state->hold, commit);
        add(&state->rules, commit);
        add(&state->visibility, commit);
    } else {
        project(state);
    }
    return state_failed(state) ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static unsigned changed_members(const gated_state *before, const gated_state *after) {
    unsigned gated = 0;
    gated |= same(&before->name, &after->name) ? 0u : NAULA_ORG_GATED_NAME;
    gated |= same(&before->accounts, &after->accounts) ? 0u : NAULA_ORG_GATED_ACCOUNTS;
    gated |= same(&before->hold, &after->hold) ? 0u : NAULA_ORG_GATED_HOLD;
    gated |= same(&before->rules, &after->rules) ? 0u : NAULA_ORG_GATED_RULES;
    gated |= same(&before->visibility, &after->visibility) ? 0u : NAULA_ORG_GATED_VISIBILITY;
    return gated;
}

static int is_hex(const char *candidate, size_t length) {
    for (size_t index = 0; index < length; index++) {
        char digit = candidate[index];
        if (!((digit >= '0' && digit <= '9') || (digit >= 'a' && digit <= 'f'))) {
            return 0;
        }
    }
    return length == 40 || length == 64;
}

static int is_declaring_id(const char *id) {
    return id != NULL && strncmp(id, "git:", 4) == 0 && is_hex(id + 4, strlen(id + 4));
}

static int is_branch_name(const char *branch) {
    return branch != NULL && branch[0] != '\0' && branch[0] != '-' && strlen(branch) < 200 &&
           strpbrk(branch, " \t\r\n:~^?*[\\") == NULL && strstr(branch, "..") == NULL;
}

static naula_status refuse_question(naula_refusal *refusal, const char *what) {
    naula_refuse(refusal, "org-change-unasked", "pass the declaring repo's git id, its working branch, the secrets "
                                                "place and a root, with every size set",
                 "the gate was asked without %s", what);
    return NAULA_REFUSED;
}

static char *join(const char *folder, const char *name) {
    size_t length = strlen(folder) + strlen(name) + 2;
    char *joined = naula_memory_allocate(length);
    if (joined != NULL) {
        snprintf(joined, length, "%s/%s", folder, name);
    }
    return joined;
}

static char *concat(const char *first, const char *second) {
    size_t length = strlen(first) + strlen(second) + 1;
    char *joined = naula_memory_allocate(length);
    if (joined != NULL) {
        snprintf(joined, length, "%s%s", first, second);
    }
    return joined;
}

static void root_key(const char *root, char key[DOWNLOAD_SHA256_HEX_SIZE]) {
    download_sha256 hash;
    download_sha256_start(&hash);
    download_sha256_add(&hash, (const uint8_t *)root, strlen(root));
    download_sha256_hex(&hash, key);
}

static char *applied_below(const char *root, const char *declaring_id) {
    char key[DOWNLOAD_SHA256_HEX_SIZE];
    root_key(root, key);
    size_t length = strlen("applied/") + strlen(key) + 1 + strlen(declaring_id) + 1;
    char *below = naula_memory_allocate(length);
    if (below != NULL) {
        snprintf(below, length, "applied/%s/%s", key, declaring_id + 4);
    }
    return below;
}

/** Reads the applied commit into `applied`, leaving it empty where this root never recorded one. */
static naula_status read_applied(const char *secrets_place, const char *root, const char *declaring_id,
                                 char applied[HEX_LIMIT + 1], naula_refusal *refusal) {
    applied[0] = '\0';
    char *below = applied_below(root, declaring_id);
    char *path = below == NULL ? NULL : join(secrets_place, below);
    naula_memory_release(below);
    if (path == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    uint8_t *bytes = NULL;
    size_t length = 0;
    unsigned long error = 0;
    naula_status status = disk_file_read(path, &bytes, &length, &error);
    if (status == NAULA_OUT_OF_MEMORY || status == NAULA_NOT_FOUND) {
        naula_memory_release(path);
        return status == NAULA_NOT_FOUND ? NAULA_OK : status;
    }
    while (status == NAULA_OK && length > 0 && (bytes[length - 1] == '\n' || bytes[length - 1] == '\r')) {
        length--;
    }
    if (status == NAULA_OK && is_hex((const char *)bytes, length)) {
        memcpy(applied, bytes, length);
        applied[length] = '\0';
    } else {
        naula_refuse(refusal, "applied-state-unreadable",
                     "restore the record, or delete it and run naula sync --accept-org <org> once you trust the tip",
                     "the applied state %s cannot be read as a commit", path);
        status = NAULA_REFUSED;
    }
    naula_memory_release(bytes);
    naula_memory_release(path);
    return status;
}

static naula_status make_folder(const char *secrets_place, const char *below, naula_refusal *refusal) {
    char *path = join(secrets_place, below);
    if (path == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    disk_kind kind = DISK_MISSING;
    unsigned long error = 0;
    naula_status status = disk_kind_of(path, &kind, &error);
    if (status == NAULA_OK && kind == DISK_MISSING) {
        status = disk_folder_make(secrets_place, below, DISK_FOR_NAULA_FILE, &error);
    } else if (status == NAULA_OK && kind != DISK_FOLDER) {
        status = NAULA_REFUSED;
    }
    if (status == NAULA_REFUSED) {
        naula_refuse(refusal, "secrets-unwritable", "make the secrets place a folder naula may write in",
                     "cannot make the folder %s", path);
    }
    naula_memory_release(path);
    return status;
}

static naula_status write_secret(const char *secrets_place, const char *below, const char *bytes,
                                 naula_refusal *refusal) {
    unsigned long error = 0;
    naula_status status = disk_file_replace(secrets_place, below, (const uint8_t *)bytes, strlen(bytes),
                                            DISK_FOR_NAULA_FILE, &error);
    if (status == NAULA_REFUSED) {
        naula_refuse(refusal, "secrets-unwritable", "make the secrets place a folder naula may write in",
                     "cannot write %s in the secrets place %s", below, secrets_place);
    }
    return status;
}

naula_status naula_org_applied_read(const char *secrets_place, const char *root, const char *declaring_id,
                                    char applied[65], naula_refusal *refusal) {
    applied[0] = 0;
    if (secrets_place == NULL || root == NULL || !is_declaring_id(declaring_id)) {
        return refuse_question(refusal, "a secrets place, a root and a git id");
    }
    return read_applied(secrets_place, root, declaring_id, applied, refusal);
}

naula_status naula_org_applied_record(const char *secrets_place, const char *root, const char *declaring_id,
                                      const char *commit, naula_refusal *refusal) {
    if (secrets_place == NULL || root == NULL || !is_declaring_id(declaring_id) || commit == NULL ||
        !is_hex(commit, strlen(commit))) {
        return refuse_question(refusal, "a secrets place, a root, a git id and a commit");
    }
    char *below = applied_below(root, declaring_id);
    if (below == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    char *folder = naula_memory_duplicate_text(below);
    naula_status status = folder == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    if (status == NAULA_OK) {
        *strrchr(folder, '/') = '\0';
        status = make_folder(secrets_place, "applied", refusal);
    }
    if (status == NAULA_OK) {
        status = make_folder(secrets_place, folder, refusal);
    }
    char line[HEX_LIMIT + 2];
    snprintf(line, sizeof line, "%s\n", commit);
    if (status == NAULA_OK) {
        status = write_secret(secrets_place, below, line, refusal);
    }
    naula_memory_release(folder);
    naula_memory_release(below);
    return status;
}

/** Whether `lines` holds only `<sub-org>\t<provider>[@<host>]:<account>` lines, with no blank inside either part. */
static int are_accepted_lines(const char *lines, size_t length) {
    size_t start = 0;
    while (start < length) {
        const char *line = lines + start;
        const char *end = memchr(line, '\n', length - start);
        size_t size = end == NULL ? length - start : (size_t)(end - line);
        const char *tab = memchr(line, '\t', size);
        const char *colon = tab == NULL ? NULL : memchr(tab, ':', size - (size_t)(tab - line));
        if (tab == NULL || tab == line || colon == NULL || colon == tab + 1 || colon + 1 == line + size) {
            return 0;
        }
        for (size_t index = 0; index < size; index++) {
            if (line + index != tab && (unsigned char)line[index] <= ' ') {
                return 0;
            }
        }
        start += size + 1;
    }
    return 1;
}

naula_status naula_org_accepted_read(const char *secrets_place, const char *root, const char *declaring_id, char **lines,
                                     naula_refusal *refusal) {
    *lines = NULL;
    if (secrets_place == NULL || root == NULL || !is_declaring_id(declaring_id)) {
        return refuse_question(refusal, "a secrets place, a root and a git id");
    }
    char *below = applied_below(root, declaring_id);
    char *path = below == NULL ? NULL : join(secrets_place, below);
    char *file = path == NULL ? NULL : concat(path, ".accepted");
    naula_memory_release(below);
    naula_memory_release(path);
    if (file == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    uint8_t *bytes = NULL;
    size_t length = 0;
    unsigned long error = 0;
    naula_status status = disk_file_read(file, &bytes, &length, &error);
    if (status == NAULA_NOT_FOUND) {
        naula_memory_release(file);
        return NAULA_OK;
    }
    if (status == NAULA_OK && are_accepted_lines((const char *)bytes, length)) {
        *lines = naula_memory_allocate(length + 1);
        status = *lines == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
        if (status == NAULA_OK) {
            memcpy(*lines, bytes, length);
            (*lines)[length] = '\0';
        }
    } else if (status != NAULA_OUT_OF_MEMORY) {
        naula_refuse(refusal, "accepted-state-unreadable",
                     "restore the record, or delete it and accept the sub-org accounts again with naula sync "
                     "--accept-account",
                     "the accepted sub-org accounts %s cannot be read", file);
        status = NAULA_REFUSED;
    }
    naula_memory_release(bytes);
    naula_memory_release(file);
    return status;
}

naula_status naula_org_accepted_record(const char *secrets_place, const char *root, const char *declaring_id,
                                       const char *lines, naula_refusal *refusal) {
    if (secrets_place == NULL || root == NULL || !is_declaring_id(declaring_id) || lines == NULL ||
        !are_accepted_lines(lines, strlen(lines))) {
        return refuse_question(refusal, "a secrets place, a root, a git id and accepted lines");
    }
    char *below = applied_below(root, declaring_id);
    char *file = below == NULL ? NULL : concat(below, ".accepted");
    char *folder = below == NULL ? NULL : naula_memory_duplicate_text(below);
    naula_status status = file == NULL || folder == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    if (status == NAULA_OK) {
        *strrchr(folder, '/') = '\0';
        status = make_folder(secrets_place, "applied", refusal);
    }
    if (status == NAULA_OK) {
        status = make_folder(secrets_place, folder, refusal);
    }
    if (status == NAULA_OK && lines[0] != '\0') {
        status = write_secret(secrets_place, file, lines, refusal);
    } else if (status == NAULA_OK) {
        unsigned long error = 0;
        status = disk_file_remove(secrets_place, file, DISK_FOR_NAULA_FILE, &error);
        status = status == NAULA_NOT_FOUND ? NAULA_OK : status;
        if (status == NAULA_REFUSED) {
            naula_refuse(refusal, "secrets-unwritable", "make the secrets place a folder naula may write in",
                         "cannot remove %s in the secrets place %s", file, secrets_place);
        }
    }
    naula_memory_release(folder);
    naula_memory_release(file);
    naula_memory_release(below);
    return status;
}

static int is_key_type(const char *type, size_t length) {
    static const char *const prefixes[] = {"ssh-", "ecdsa-sha2-", "sk-ssh-", "sk-ecdsa-sha2-"};
    for (size_t index = 0; index < sizeof prefixes / sizeof prefixes[0]; index++) {
        size_t prefix = strlen(prefixes[index]);
        if (length > prefix && strncmp(type, prefixes[index], prefix) == 0) {
            for (size_t at = prefix; at < length; at++) {
                char letter = type[at];
                if (!((letter >= 'a' && letter <= 'z') || (letter >= '0' && letter <= '9') || letter == '-' ||
                      letter == '.' || letter == '@')) {
                    return 0;
                }
            }
            return 1;
        }
    }
    return 0;
}

static int is_base64(const char *candidate, size_t length) {
    for (size_t index = 0; index < length; index++) {
        char letter = candidate[index];
        int alphanumeric = (letter >= 'A' && letter <= 'Z') || (letter >= 'a' && letter <= 'z') ||
                           (letter >= '0' && letter <= '9');
        if (!alphanumeric && letter != '+' && letter != '/' && letter != '=') {
            return 0;
        }
    }
    return length > 0;
}

/**
 * Turns one line of `signers` into one allowed-signers line naming only naula's principal and the git namespace. A
 * line carrying options (`cert-authority`, a principal list) is refused, since it could widen who verifies.
 */
static naula_status add_signer(text *allowed, const char *line, size_t length, size_t *keys,
                               naula_refusal *refusal) {
    while (length > 0 && (line[length - 1] == '\r' || line[length - 1] == ' ' || line[length - 1] == '\t')) {
        length--;
    }
    while (length > 0 && (*line == ' ' || *line == '\t')) {
        line++;
        length--;
    }
    if (length == 0 || line[0] == '#') {
        return NAULA_OK;
    }
    const char *space = memchr(line, ' ', length);
    size_t type_length = space == NULL ? length : (size_t)(space - line);
    const char *key = space == NULL ? line + length : space + 1;
    const char *end = memchr(key, ' ', length - (size_t)(key - line));
    size_t key_length = end == NULL ? length - (size_t)(key - line) : (size_t)(end - key);
    if (!is_key_type(line, type_length) || !is_base64(key, key_length)) {
        naula_refuse(refusal, "signers-invalid", SIGNERS_FIX, "a line of the signers list is not a public key");
        return NAULA_REFUSED;
    }
    add(allowed, SIGNER_PRINCIPAL " namespaces=\"git\" ");
    char piece[1024];
    if (type_length + key_length + 3 > sizeof piece) {
        naula_refuse(refusal, "signers-invalid", SIGNERS_FIX, "a key of the signers list is longer than naula reads");
        return NAULA_REFUSED;
    }
    snprintf(piece, sizeof piece, "%.*s %.*s\n", (int)type_length, line, (int)key_length, key);
    add(allowed, piece);
    (*keys)++;
    return allowed->failed ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

/** Reads the secrets place's `signers` into allowed-signers lines in `allowed`; `keys` 0 for none or no file. */
static naula_status read_signers(const char *secrets_place, text *allowed, size_t *keys, naula_refusal *refusal) {
    *keys = 0;
    char *path = join(secrets_place, "signers");
    if (path == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    uint8_t *bytes = NULL;
    size_t length = 0;
    unsigned long error = 0;
#if !defined(_WIN32)
    struct stat facts;
    if (lstat(path, &facts) == 0 && (!S_ISREG(facts.st_mode) || (facts.st_mode & 0077) != 0)) {
        naula_refuse(refusal, "secrets-place-unsafe", "make the signers file a regular file only you may read (chmod 600)",
                     "the signers list %s is not a regular file only its owner may read", path);
        naula_memory_release(path);
        return NAULA_REFUSED;
    }
#endif
    naula_status status = disk_file_read(path, &bytes, &length, &error);
    naula_memory_release(path);
    if (status == NAULA_NOT_FOUND) {
        return NAULA_OK;
    }
    if (status != NAULA_OK) {
        if (status == NAULA_REFUSED) {
            naula_refuse(refusal, "signers-invalid", SIGNERS_FIX, "the signers list cannot be read");
        }
        return status;
    }
    const char *cursor = (const char *)bytes;
    const char *stop = cursor + length;
    while (status == NAULA_OK && cursor < stop) {
        const char *newline = memchr(cursor, '\n', (size_t)(stop - cursor));
        size_t line = newline == NULL ? (size_t)(stop - cursor) : (size_t)(newline - cursor);
        status = add_signer(allowed, cursor, line, keys, refusal);
        cursor += line + 1;
    }
    naula_memory_release(bytes);
    return status;
}

/** Writes the allowed-signers file from the secrets place's `signers`; `keys` 0 is a fully manual root. */
static naula_status generate_allowed_signers(const char *secrets_place, size_t *keys, naula_refusal *refusal) {
    text allowed = {NULL, 0, 0, 0};
    naula_status status = read_signers(secrets_place, &allowed, keys, refusal);
    if (status == NAULA_OK && *keys > 0) {
        status = write_secret(secrets_place, "allowed-signers", allowed.bytes, refusal);
    }
    if (status == NAULA_OK) {
        status = write_secret(secrets_place, "empty-git-config", "", refusal);
    }
    release_text(&allowed);
    return status;
}

naula_status naula_org_signers_listed(const char *secrets_place, size_t *keys, naula_refusal *refusal) {
    if (keys == NULL || secrets_place == NULL) {
        return refuse_question(refusal, "a secrets place and a count");
    }
    text allowed = {NULL, 0, 0, 0};
    naula_status status = read_signers(secrets_place, &allowed, keys, refusal);
    release_text(&allowed);
    return status;
}

/** Whether `line`, `length` bytes, is exactly `Naula-Org: <declaring_id> <branch>`. */
static int is_trailer_line(const char *line, size_t length, const char *declaring_id, const char *branch) {
    static const char key[] = "Naula-Org: ";
    size_t key_length = sizeof key - 1;
    size_t id_length = strlen(declaring_id);
    size_t branch_length = strlen(branch);
    return length == key_length + id_length + 1 + branch_length && strncmp(line, key, key_length) == 0 &&
           strncmp(line + key_length, declaring_id, id_length) == 0 && line[key_length + id_length] == ' ' &&
           strncmp(line + key_length + id_length + 1, branch, branch_length) == 0;
}

static int carries_trailer(const char *message, const char *declaring_id, const char *branch) {
    const char *paragraph = message;
    for (const char *blank = strstr(message, "\n\n"); blank != NULL; blank = strstr(blank + 1, "\n\n")) {
        if (blank[2] != '\0' && blank[2] != '\n') {
            paragraph = blank + 2;
        }
    }
    for (const char *line = paragraph; line != NULL && *line != '\0';) {
        const char *end = strchr(line, '\n');
        size_t length = end == NULL ? strlen(line) : (size_t)(end - line);
        if (is_trailer_line(line, length, declaring_id, branch)) {
            return 1;
        }
        line = end == NULL ? NULL : end + 1;
    }
    return 0;
}

/** Whether the commit object carries an SSH signature header and, in its message's last paragraph, the trailer. */
static naula_status reads_as_signed_for(const char *repository, const char *commit, const char *declaring_id,
                                        const char *branch, int *answer, naula_refusal *refusal) {
    *answer = 0;
    const char *arguments[] = {"cat-file", "commit", commit, NULL};
    naula_run_result result;
    naula_status status = run_git(repository, arguments, &result, refusal);
    if (status != NAULA_OK || result.exit_code != 0) {
        naula_run_result_release(&result);
        return status;
    }
    const char *message = strstr(result.output, "\n\n");
    const char *signature = strstr(result.output, "\ngpgsig " SSH_SIGNATURE_START);
    *answer = message != NULL && signature != NULL && signature < message &&
              carries_trailer(message + 2, declaring_id, branch);
    naula_run_result_release(&result);
    return NAULA_OK;
}

/**
 * Verifies with git against naula's own allowed signers alone: no global or system configuration, and every key of
 * the repository's own configuration that names the signers or a verifying program overridden on the command line.
 */
static naula_status verifies(const char *repository, const char *secrets_place, const char *commit, int *answer,
                             naula_refusal *refusal) {
    *answer = 0;
    char *allowed = join(secrets_place, "allowed-signers");
    char *empty = join(secrets_place, "empty-git-config");
    char *allowed_setting = allowed == NULL ? NULL : concat("gpg.ssh.allowedSignersFile=", allowed);
    char *global = empty == NULL ? NULL : concat("GIT_CONFIG_GLOBAL=", empty);
    naula_status status = allowed_setting == NULL || global == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    naula_git_environment_entries environment;
    naula_git_environment(&environment);
    const char *entries[sizeof environment.list / sizeof environment.list[0] + 3];
    size_t count = 0;
    for (size_t index = 0; environment.list[index] != NULL; index++) {
        entries[count++] = environment.list[index];
    }
    entries[count++] = "GIT_CONFIG_NOSYSTEM=1";
    entries[count++] = global;
    entries[count] = NULL;
    const char *arguments[] = {"git",
                               "-c", allowed_setting,
                               "-c", "gpg.ssh.program=ssh-keygen",
                               "-c", "gpg.program=naula-refuses-gpg",
                               "-c", "gpg.openpgp.program=naula-refuses-gpg",
                               "-c", "gpg.x509.program=naula-refuses-gpg",
                               "verify-commit", commit, NULL};
    naula_run_result result;
    memset(&result, 0, sizeof result);
    result.size = sizeof result;
    if (status == NAULA_OK) {
        status = naula_run(arguments, repository, entries, &result, refusal);
    }
    if (status == NAULA_OK) {
        *answer = result.exit_code == 0;
        naula_run_result_release(&result);
    } else if (status == NAULA_NOT_FOUND) {
        naula_refuse(refusal, "git-missing", "install git 2.24 or newer and put it on PATH",
                     "no git program was found");
        status = NAULA_REFUSED;
    }
    naula_memory_release(global);
    naula_memory_release(allowed_setting);
    naula_memory_release(empty);
    naula_memory_release(allowed);
    return status;
}

static naula_status revision_of(const char *repository, const char *revision, char hex[HEX_LIMIT + 1],
                                naula_refusal *refusal) {
    hex[0] = '\0';
    const char *arguments[] = {"rev-parse", "--verify", "--quiet", "--end-of-options", revision, NULL};
    naula_run_result result;
    naula_status status = run_git(repository, arguments, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    size_t length = result.output == NULL ? 0 : strcspn(result.output, "\r\n");
    if (result.exit_code == 0 && is_hex(result.output, length)) {
        memcpy(hex, result.output, length);
        hex[length] = '\0';
    }
    naula_run_result_release(&result);
    if (hex[0] == '\0') {
        naula_refuse(refusal, "org-tip-missing", "fetch the declaring repo's true tip into its working branch first",
                     "%s names no commit in %s", revision, repository);
        return NAULA_NOT_FOUND;
    }
    return NAULA_OK;
}

/** Every commit after `applied` up to `tip`, merges included, each line `<commit> <parent> ...`. */
static naula_status commits_since(const char *repository, const char *applied, const char *tip,
                                  naula_run_result *result, naula_refusal *refusal) {
    char range[2 * HEX_LIMIT + 4];
    snprintf(range, sizeof range, "%s..%s", applied, tip);
    const char *arguments[] = {"rev-list", "--parents", range, NULL};
    naula_status status = run_git(repository, arguments, result, refusal);
    if (status == NAULA_OK && result->exit_code != 0) {
        naula_refuse(refusal, "git-failed", "run the same git command by hand to see why", "git rev-list %s: %s",
                     range, result->error);
        naula_run_result_release(result);
        return NAULA_REFUSED;
    }
    return status;
}

typedef struct gate_run {
    const char *repository;
    const char *declaring_id;
    const char *branch;
    const char *secrets_place;
    size_t signer_keys;
    unsigned gated;
    int unsigned_commits;
    char first_unsigned[HEX_LIMIT + 1];
} gate_run;

/** Judges one commit against each of its parents: one that changes a gated member must be signed for this repo. */
static naula_status judge_commit(gate_run *run, char *line, naula_refusal *refusal) {
    char *commit = strtok(line, " ");
    if (commit == NULL || !is_hex(commit, strlen(commit))) {
        return NAULA_OK;
    }
    gated_state after;
    naula_status status = read_state(run->repository, commit, &after, refusal);
    unsigned changed = 0;
    for (char *parent = strtok(NULL, " "); status == NAULA_OK && parent != NULL; parent = strtok(NULL, " ")) {
        gated_state before;
        status = read_state(run->repository, parent, &before, refusal);
        changed |= status == NAULA_OK ? changed_members(&before, &after) : 0u;
        release_state(&before);
    }
    release_state(&after);
    if (status != NAULA_OK || changed == 0) {
        return status;
    }
    run->gated |= changed;
    int signed_here = 0;
    status = reads_as_signed_for(run->repository, commit, run->declaring_id, run->branch, &signed_here, refusal);
    if (status == NAULA_OK && signed_here && run->signer_keys > 0) {
        status = verifies(run->repository, run->secrets_place, commit, &signed_here, refusal);
    } else {
        signed_here = 0;
    }
    if (status == NAULA_OK && !signed_here && run->unsigned_commits++ == 0) {
        snprintf(run->first_unsigned, sizeof run->first_unsigned, "%s", commit);
    }
    return status;
}

static naula_status judge_commits(gate_run *run, const char *applied, const char *tip, naula_refusal *refusal) {
    naula_run_result result;
    naula_status status = commits_since(run->repository, applied, tip, &result, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    char *cursor = result.output;
    while (status == NAULA_OK && cursor != NULL && *cursor != '\0') {
        char *end = strchr(cursor, '\n');
        if (end != NULL) {
            *end = '\0';
        }
        size_t length = strlen(cursor);
        if (length > 0 && cursor[length - 1] == '\r') {
            cursor[length - 1] = '\0';
        }
        status = judge_commit(run, cursor, refusal);
        cursor = end == NULL ? NULL : end + 1;
    }
    naula_run_result_release(&result);
    return status;
}

static int in_parent_at(const naula_org_declaration *org, size_t index) {
    size_t count = 0;
    const naula_placement *placements = naula_org_placements(org, &count);
    return index < count && placements[index].in_parent;
}

static int same_place(const naula_home *left, const naula_home *right) {
    if (left->provider == NULL || right->provider == NULL || strcmp(left->provider, right->provider) != 0) {
        return 0;
    }
    return (left->host == NULL && right->host == NULL) ||
           (left->host != NULL && right->host != NULL && strcmp(left->host, right->host) == 0);
}

static int same_account_name(const char *left, const char *right) {
    if (left == NULL || right == NULL) {
        return left == right;
    }
    for (; *left != '\0' && *right != '\0'; left++, right++) {
        if (tolower((unsigned char)*left) != tolower((unsigned char)*right)) {
            return 0;
        }
    }
    return *left == *right;
}

/**
 * Whether `before` has `after`'s entry `index` as it is: the same provider, host and account, inside its parent or
 * not alike.
 */
static int keeps_placement(const naula_org_declaration *before, const naula_org_declaration *after, size_t index) {
    for (size_t earlier = 0; before != NULL && earlier < before->account_count; earlier++) {
        if (same_place(&before->accounts[earlier], &after->accounts[index]) &&
            same_account_name(before->accounts[earlier].account, after->accounts[index].account) &&
            in_parent_at(before, earlier) == in_parent_at(after, index)) {
            return 1;
        }
    }
    return 0;
}

static const naula_org_declaration *suborg_named(const naula_org_declaration *org, const char *name) {
    for (size_t index = 0; org != NULL && name != NULL && index < org->suborg_count; index++) {
        if (org->suborgs[index].name != NULL && strcmp(org->suborgs[index].name, name) == 0) {
            return &org->suborgs[index];
        }
    }
    return NULL;
}

/**
 * Whether `after` names an account `before` lacks: a provider, host or account no entry of that org or sub-org had,
 * or one moved into or out of its parent (a toggle). A renamed account on a kept placement is an added account, so it
 * applies only on his signature or acceptance, whatever its source account holds.
 */
static int adds_a_placement(const naula_org_declaration *before, const naula_org_declaration *after) {
    for (size_t index = 0; index < after->account_count; index++) {
        if (!keeps_placement(before, after, index)) {
            return 1;
        }
    }
    for (size_t index = 0; index < after->suborg_count; index++) {
        if (adds_a_placement(suborg_named(before, after->suborgs[index].name), &after->suborgs[index])) {
            return 1;
        }
    }
    return 0;
}

static int every_account_owned(const naula_org_change *change, const naula_org_declaration *org) {
    for (size_t index = 0; index < org->account_count; index++) {
        if (!change->account_owned(change->context, &org->accounts[index])) {
            return 0;
        }
    }
    for (size_t index = 0; index < org->suborg_count; index++) {
        if (!every_account_owned(change, &org->suborgs[index])) {
            return 0;
        }
    }
    return 1;
}

/**
 * Spec 7.6 step 2's shortcut: a change to `name` or `accounts` alone that another machine already made on the hosts.
 * Never for `rules` or `hold`, which no host shows, never where the tip adds a placement or toggles one (spec 8.2.1:
 * those apply only on his signature or acceptance), and never where it names an account his credential does not own.
 */
static int hosts_already_match(naula_org_change *change, const gate_run *run, const gated_state *applied,
                               const gated_state *tip) {
    if ((run->gated & ~(NAULA_ORG_GATED_NAME | NAULA_ORG_GATED_ACCOUNTS)) != 0 || tip->file == NULL ||
        tip->file->org == NULL || change->hosts_match == NULL || change->account_owned == NULL) {
        return 0;
    }
    const naula_org_declaration *before = applied->file == NULL ? NULL : applied->file->org;
    change->account_added = adds_a_placement(before, tip->file->org);
    return !change->account_added && before != NULL && every_account_owned(change, tip->file->org) &&
           change->hosts_match(change->context, before, tip->file->org);
}

static naula_status hold_back(naula_org_change *change, const char *format, const char *first, const char *second) {
    char why[512];
    snprintf(why, sizeof why, format, first, second);
    change->outcome = NAULA_ORG_CHANGE_PENDING;
    change->pending = naula_memory_duplicate_text(why);
    return change->pending == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
}

static naula_status judge_since(naula_org_change *change, gate_run *run, int accepted, naula_refusal *refusal) {
    naula_status status = judge_commits(run, change->applied, change->tip, refusal);
    change->gated = run->gated;
    if (status != NAULA_OK) {
        return status;
    }
    if (run->gated == 0) {
        change->outcome = NAULA_ORG_CHANGE_UNGATED;
        return NAULA_OK;
    }
    gated_state applied;
    gated_state tip;
    status = read_state(run->repository, change->applied, &applied, refusal);
    if (status == NAULA_OK) {
        status = read_state(run->repository, change->tip, &tip, refusal);
        if (status == NAULA_OK && hosts_already_match(change, run, &applied, &tip)) {
            change->outcome = NAULA_ORG_CHANGE_HOSTS_MATCH;
        } else if (status == NAULA_OK && run->unsigned_commits == 0) {
            change->outcome = NAULA_ORG_CHANGE_SIGNED;
        } else if (status == NAULA_OK && accepted) {
            change->outcome = NAULA_ORG_CHANGE_ACCEPTED;
        } else if (status == NAULA_OK) {
            status = hold_back(change,
                               "org-change-pending: %s changes what naula writes or which rules load, and is not "
                               "signed by a listed key for this repo and branch; %s",
                               run->first_unsigned, ACCEPT_FIX);
        }
        release_state(&tip);
    }
    release_state(&applied);
    return status;
}

/** Whether the repository holds `commit`; an applied state rewritten away is no ancestor of anything. */
static int holds_commit(const char *repository, const char *commit) {
    char object[HEX_LIMIT + 16];
    snprintf(object, sizeof object, "%s^{commit}", commit);
    const char *arguments[] = {"cat-file", "-e", object, NULL};
    naula_run_result result;
    naula_refusal ignored;
    memset(&ignored, 0, sizeof ignored);
    ignored.size = sizeof ignored;
    if (run_git(repository, arguments, &result, &ignored) != NAULA_OK) {
        return 0;
    }
    int held = result.exit_code == 0;
    naula_run_result_release(&result);
    return held;
}

naula_status naula_org_change_applicable(const char *repository, const char *declaring_id, const char *branch,
                                         const char *secrets_place, int accepted, naula_org_change *change,
                                         naula_refusal *refusal) {
    if (change == NULL || change->size < offsetof(naula_org_change, pending) + sizeof change->pending) {
        return refuse_question(refusal, "a change of its first shape");
    }
    change->applied[0] = '\0';
    change->tip[0] = '\0';
    change->outcome = NAULA_ORG_CHANGE_PENDING;
    change->gated = 0;
    change->account_added = 0;
    change->pending = NULL;
    if (repository == NULL || secrets_place == NULL || change->root == NULL || !is_declaring_id(declaring_id) ||
        !is_branch_name(branch)) {
        return refuse_question(refusal, "a repository, a secrets place, a root, a git id or a branch");
    }
    char reference[300];
    snprintf(reference, sizeof reference, "refs/heads/%s", branch);
    naula_status status =
        revision_of(repository, change->tip_revision != NULL ? change->tip_revision : reference, change->tip, refusal);
    if (status == NAULA_OK) {
        status = read_applied(secrets_place, change->root, declaring_id, change->applied, refusal);
    }
    gate_run run = {repository, declaring_id, branch, secrets_place, 0, 0, 0, {0}};
    if (status == NAULA_OK) {
        status = generate_allowed_signers(secrets_place, &run.signer_keys, refusal);
    }
    if (status != NAULA_OK) {
        return status;
    }
    if (strcmp(change->applied, change->tip) == 0) {
        change->outcome = NAULA_ORG_CHANGE_CURRENT;
        return NAULA_OK;
    }
    int ancestor = 0;
    if (change->applied[0] != '\0' && holds_commit(repository, change->applied)) {
        status = naula_git_is_ancestor(repository, change->applied, change->tip, &ancestor, refusal);
    }
    if (status != NAULA_OK) {
        return status;
    }
    if (!ancestor) {
        if (accepted) {
            change->outcome = NAULA_ORG_CHANGE_ACCEPTED;
            return NAULA_OK;
        }
        return hold_back(change,
                    change->applied[0] == '\0' ? "org-change-pending: this root never recorded an applied state%s; %s"
                                               : "org-change-pending: the applied state %s is no ancestor of the "
                                                 "declaring repo's true tip; %s",
                    change->applied, ACCEPT_FIX);
    }
    return judge_since(change, &run, accepted, refusal);
}

void naula_org_change_release(naula_org_change *change) {
    if (change != NULL && change->size >= offsetof(naula_org_change, pending) + sizeof change->pending) {
        naula_memory_release(change->pending);
        change->pending = NULL;
    }
}
