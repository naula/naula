#include "command_addresses.h"

#include <stdio.h>
#include <string.h>

#include "address_pin.h"
#include "naula/memory.h"
#include "private_address.h"
#include "repo_file_references.h"

typedef struct address_run {
    cli_context *context;
    size_t silent_count;
} address_run;

static naula_status address_of_number(cli_context *context, const naula_place *place, char **address, naula_refusal *why) {
    naula_repository repository;
    naula_status status = cli_history_lookup(context->history, place, &repository, why);
    if (status != NAULA_OK) {
        return status;
    }
    status = address_of_repository(&repository, address);
    naula_repository_release(&repository);
    return status;
}

static naula_status address_of_domain(cli_context *context, const naula_reference *reference, char **address,
                                      naula_refusal *why) {
    naula_resolution resolution;
    naula_status status = cli_resolve(context, reference, &resolution, why);
    size_t home = status == NAULA_OK ? cli_serving_home(&resolution) : 0;
    if (status == NAULA_OK && home < resolution.home_count && resolution.homes[home].url != NULL) {
        *address = naula_memory_duplicate_text(resolution.homes[home].url);
        status = *address == NULL ? NAULA_OUT_OF_MEMORY : NAULA_OK;
    }
    naula_resolution_release(&resolution);
    return status;
}

static naula_status say_silent(address_run *run, const char *member, size_t index, const naula_place *place,
                               const naula_refusal *why) {
    char *text = naula_place_text(place);
    if (text == NULL) {
        return NAULA_OUT_OF_MEMORY;
    }
    cli_print_plain_format(stderr, "  %s.at[%zu], %s: %s", member, index, text,
                           why->detail[0] == '\0' ? "it gives no plain https or ssh address" : why->detail);
    fputc('\n', stderr);
    naula_memory_release(text);
    run->silent_count++;
    return NAULA_OK;
}

static naula_status give_address(void *data, const char *member, naula_reference *reference) {
    address_run *run = data;
    for (size_t index = 0; index < reference->at_count; index++) {
        naula_place *place = &reference->at[index];
        naula_refusal why = cli_fresh_refusal();
        char *address = NULL;
        if (place->kind == NAULA_HOME_URL) {
            continue;
        }
        naula_status status = place->kind == NAULA_HOME_PROVIDER ? address_of_number(run->context, place, &address, &why)
                                                                 : address_of_domain(run->context, reference, &address, &why);
        if (status != NAULA_OUT_OF_MEMORY && address == NULL) {
            status = say_silent(run, member, index, place, &why);
        } else if (address != NULL) {
            naula_memory_release(place->url);
            place->url = address;
        }
        if (status == NAULA_OUT_OF_MEMORY) {
            return status;
        }
    }
    return NAULA_OK;
}

static naula_status print_address(void *data, const char *member, naula_reference *reference) {
    (void)data;
    for (size_t index = 0; index < reference->at_count; index++) {
        cli_print_plain_format(stdout, "%s.at[%zu] is at %s", member, index, reference->at[index].url);
        putchar('\n');
    }
    return NAULA_OK;
}

static naula_status address_file(cli_context *context, const char *repository, const naula_repo_file *file,
                                 naula_refusal *refusal) {
    address_run run = {context, 0};
    naula_status status = repo_file_each_reference(file, give_address, &run);
    if (status == NAULA_OK && run.silent_count > 0) {
        naula_refuse(refusal, "address-unanswered", "run it again once they answer, or take a place out whose repo is gone",
                     "%zu place%s above gave no address, so none was written", run.silent_count, run.silent_count == 1 ? "" : "s");
        return NAULA_REFUSED;
    }
    if (status == NAULA_OK) {
        status = private_address_refuse(context, repository, file, refusal);
    }
    return status == NAULA_OK ? repo_file_each_reference(file, print_address, NULL) : status;
}

static naula_status address_checkout(const cli_arguments *arguments, const char *repository, int *is_changed,
                                     naula_refusal *refusal) {
    naula_repo_file file;
    cli_repo_bytes read = {NULL, 0};
    cli_context context;
    memset(&file, 0, sizeof file);
    file.size = sizeof file;
    naula_status status = cli_read_repo_bytes(repository, &read, refusal);
    if (status == NAULA_OK) {
        status = naula_repo_file_parse_past(read.bytes, read.length, &file, refusal);
    }
    if (status == NAULA_OK) {
        status = cli_context_open(arguments, &context, refusal);
        if (status == NAULA_OK) {
            status = address_file(&context, repository, &file, refusal);
            cli_print_questions(&context);
            cli_context_close(&context);
        }
    }
    if (status == NAULA_OK && !arguments->dry_run) {
        status = cli_write_repo_file_over(repository, &file, &read, is_changed, refusal);
    }
    naula_memory_release(read.bytes);
    naula_repo_file_release(&file);
    return status;
}

int command_addresses(const cli_arguments *arguments) {
    if (arguments->positional_count > 0 || arguments->accept_commit_count > 0) {
        return cli_usage_error("update", "--addresses takes no dependency and no --accept-commit: it gives every place its "
                                         "address and moves no commit");
    }
    naula_refusal refusal = cli_fresh_refusal();
    int is_changed = 0;
    char *repository = cli_repository(arguments);
    naula_status status = repository == NULL ? NAULA_OUT_OF_MEMORY
                                             : address_checkout(arguments, repository, &is_changed, &refusal);
    puts(status != NAULA_OK   ? "nothing written"
         : arguments->dry_run ? "nothing written: a dry run"
         : is_changed         ? "wrote repo.json, in format 4"
                              : "repo.json is as it was");
    naula_memory_release(repository);
    return status == NAULA_OK ? CLI_DONE : cli_refused(status, &refusal);
}
