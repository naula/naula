#include <stdio.h>
#include <string.h>

#include "cli.h"
#include "naula/memory.h"
#include "pin_confirm.h"
#include "private_address.h"
#include "repo_file_internal.h"

static naula_status grow_dependencies(naula_repo_file *file, naula_dependency **added) {
    naula_dependency *grown =
        naula_memory_reallocate(file->dependencies, (file->dependency_count + 1) * sizeof *grown);
    if (grown == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    file->dependencies = grown;
    *added = &grown[file->dependency_count];
    memset(*added, 0, sizeof **added);
    (*added)->size = sizeof **added;
    (*added)->reference.size = sizeof (*added)->reference;
    return NAULA_OK;
}

static naula_status refuse_present(const naula_repo_file *file, const char *id, const char *url,
                                   naula_refusal *refusal) {
    for (size_t index = 0; index < file->dependency_count; index++) {
        const naula_dependency *each = &file->dependencies[index];
        int same_repo = (id != NULL && each->reference.id != NULL && strcmp(each->reference.id, id) == 0) ||
                        (url != NULL && each->reference.url != NULL && strcmp(each->reference.url, url) == 0);
        if (same_repo) {
            naula_refuse(refusal, "dependency-present", "run naula update to move it",
                         "dependencies[%zu] already names %s", index, id != NULL ? id : url);
            return NAULA_REFUSED;
        }
    }
    return NAULA_OK;
}

static int has_a_home_named_unasked(const naula_resolution *resolution) {
    for (size_t home = 0; home < resolution->home_count; home++) {
        if (cli_is_named_unasked(resolution, home)) {
            return 1;
        }
    }
    return 0;
}

/**
 * `{ id, at, commit }`: `at` from every home admitted at the true tip, a private one only where there is no other, `commit` that true tip, whose own repo.json
 * gives the import name, so the entry writes none.
 */
static naula_status add_by_home(cli_context *context, naula_repo_file *file, const char *text, char **line,
                                naula_refusal *refusal) {
    naula_reference reference;
    naula_status status = cli_reference_from_arguments(context, text, NULL, 0, &reference, refusal);
    if (status != NAULA_OK) {
        return status;
    }
    naula_resolution resolution;
    status = cli_resolve(context, &reference, &resolution, refusal);
    const char *tip = resolution.true_tip;
    if (status == NAULA_OK) {
        status = refuse_present(file, reference.id, NULL, refusal);
    }
    naula_dependency *added = NULL;
    if (status == NAULA_OK) {
        status = grow_dependencies(file, &added);
    }
    if (status == NAULA_OK) {
        added->reference.id = naula_memory_duplicate_text(reference.id);
        added->commit = naula_memory_duplicate_text(tip);
        added->reference.at = naula_memory_allocate(resolution.home_count * sizeof *added->reference.at);
        file->dependency_count++;
        status = added->reference.id == NULL || added->commit == NULL ||
                         added->reference.at == NULL
                     ? NAULA_OUT_OF_MEMORY
                     : NAULA_OK;
    }
    int leaves_private = status == NAULA_OK && has_a_home_named_unasked(&resolution);
    for (size_t index = 0; status == NAULA_OK && index < resolution.home_count; index++) {
        if (leaves_private && !cli_is_named_unasked(&resolution, index)) {
            continue;
        }
        naula_reference single;
        memset(&single, 0, sizeof single);
        single.size = sizeof single;
        single.at = &resolution.homes[index];
        single.at_count = 1;
        naula_reference copied;
        status = cli_reference_copy(&single, &copied);
        if (status == NAULA_OK) {
            added->reference.at[added->reference.at_count++] = copied.at[0];
            naula_memory_release(copied.at);
        }
    }
    if (status == NAULA_OK) {
        *line = cli_format("add %s as %s at %s\n", reference.id, naula_repo_file_import_name(&resolution.file), tip);
        status = *line == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    } else {
        cli_print_dependency_verdicts(&resolution);
    }
    naula_resolution_release(&resolution);
    cli_reference_release(&reference);
    return status;
}

/**
 * A dependency by url, the warned form: naula reads no file from a url before checking it out, so its `path` is written,
 * `siblings/<the url's last segment>`, and its commit is the one its HEAD names.
 */
static naula_status add_by_url(naula_repo_file *file, const char *url, char **line, naula_refusal *refusal) {
    const char *slash = strrchr(url, '/');
    size_t length = slash == NULL ? 0 : strlen(slash + 1);
    if (length > 4 && strcmp(slash + 1 + length - 4, ".git") == 0) {
        length -= 4;
    }
    char *import_name = slash == NULL ? NULL : cli_format("%.*s", (int)length, slash + 1);
    if (import_name == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    char tip[65] = "";
    naula_status status = repo_file_is_import_name(import_name) ? NAULA_OK : NAULA_REFUSED;
    if (status != NAULA_OK) {
        naula_refuse(refusal, "import-name-unknown", "add it by its provider home instead",
                     "%s does not end in a name naula can import", url);
    }
    if (status == NAULA_OK) {
        status = cli_remote_tip(url, NULL, tip, refusal);
    }
    if (status == NAULA_OK) {
        status = refuse_present(file, NULL, url, refusal);
    }
    naula_dependency *added = NULL;
    if (status == NAULA_OK) {
        status = grow_dependencies(file, &added);
    }
    if (status == NAULA_OK) {
        added->reference.url = naula_memory_duplicate_text(url);
        added->path = cli_format("siblings/%s", import_name);
        added->commit = naula_memory_duplicate_text(tip);
        file->dependency_count++;
        status = added->reference.url == NULL || added->path == NULL || added->commit == NULL ? NAULA_OUT_OF_MEMORY
                                                                                               : NAULA_OK;
    }
    if (status == NAULA_OK) {
        *line = cli_format("add %s at %s\nwarning url-dependency: a rename or move of it cannot be followed\n", url, tip);
        status = *line == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    naula_memory_release(import_name);
    return status;
}

int cli_command_add(int count, char **values) {
    cli_arguments arguments;
    if (!cli_parse_arguments("add", count, values, CLI_ALLOW_REPO | CLI_ALLOW_ACCEPT, 1, 1, &arguments)) {
        return CLI_USAGE;
    }
    char *repository = cli_repository(&arguments);
    naula_refusal refusal = cli_fresh_refusal();
    naula_repo_file file;
    memset(&file, 0, sizeof file);
    file.size = sizeof file;
    naula_status status = repository == NULL ? NAULA_OUT_OF_MEMORY : cli_read_repo_file(repository, &file, &refusal);
    if (status == NAULA_NOT_FOUND || (status == NAULA_REFUSED && strcmp(refusal.code, "repo-file-format-one") == 0)) {
        naula_refuse(&refusal, "unadopted", "run naula adopt first", "the repo has no repo.json naula reads");
        status = NAULA_REFUSED;
    }
    const char *text = arguments.positional[0];
    int by_url = strncmp(text, "https://", 8) == 0 || strncmp(text, "file://", 7) == 0;
    cli_context context;
    int opened = 0;
    char *line = NULL;
    if (status == NAULA_OK) {
        status = cli_context_open(&arguments, &context, &refusal);
        opened = status == NAULA_OK;
    }
    if (status == NAULA_OK) {
        status = by_url ? add_by_url(&file, text, &line, &refusal) : add_by_home(&context, &file, text, &line, &refusal);
    }
    if (status == NAULA_OK) {
        status = private_address_refuse(&context, repository, &file, &refusal);
    }
    if (status == NAULA_OK) {
        status = pin_confirm_every(&context, &file, file.dependency_count - 1, &refusal);
    }
    int changed = 0;
    if (status == NAULA_OK) {
        cli_print_plain_lines(stdout, line);
        status = cli_write_repo_file(repository, &file, &changed, &refusal);
    }
    if (opened) {
        cli_print_questions(&context);
        cli_context_close(&context);
    }
    naula_memory_release(line);
    naula_repo_file_release(&file);
    naula_memory_release(repository);
    return status == NAULA_OK ? CLI_DONE : cli_refused(status, &refusal);
}
