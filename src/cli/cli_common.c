#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli.h"
#include "disk.h"
#include "naula/git.h"
#include "naula/memory.h"

#define CONCEALED "its address"
#define WORD_ENDS " \t\r\n'\""

static const char commands_text[] =
    "usage: naula <command> [options]\n"
    "  init <folder> <top org home>         make a root that holds an org; naula sync then lays it out\n"
    "  hold <org home>                      hold another org in this root, then sync\n"
    "  release <org>                        stop holding an org, then sync\n"
    "  sync [<org>] [--dry-run]             bring hosts to each repo.json, clone, relink; --dry-run only says it\n"
    "                                       sync, hold, release and clone show what they change and ask first; --yes says\n"
    "                                       yes beforehand, as a run without a terminal must\n"
    "  organize [--dry-run]                 write folder rules that keep each repo where it lies now, after asking\n"
    "  where <repo>                         name the folder rule that places a repo, and the facts it saw\n"
    "  clone <home | id --at <place>...>    clone a repo into its repos/<12 hex> folder\n"
    "  resolve <id> --at <place>...         print the homes that speak for an id\n"
    "  check [--repo <dir>] [--home <place>] [--ref <ref>] [--previous <commit>]   the gate a change passes,\n"
    "                                       judged against the tip the place had before the push\n"
    "  siblings [--repo <dir>]              clone every dependency at its commit into siblings/\n"
    "  new <org> <name> [--project <p>] [--private]   create a repo with its file, every home and its link;\n"
    "                                       --private makes it private whatever its org's visibility\n"
    "  adopt [<sub-org>] [--repo <dir>] [--fork-id <hex>]   write repo.json format 4 for a repo in place; with a\n"
    "                                       sub-org, list it in that sub-org's members\n"
    "  add <home | url> [--repo <dir>]      add a dependency with its id, at, importName and commit\n"
    "  update [<dependency>...] [--dry-run] move dependencies to the newest commit of their development branch that passed\n"
    "                                       its CI, name every home in at, and turn copied entries into nested\n"
    "  update --addresses [--dry-run]       give every place in repo.json the address its provider answers, and write\n"
    "                                       a file of an older format in format 4\n"
    "  update --chain [<repo>...] [--land] [--json]   show in which order a change goes through the repos beneath the\n"
    "                                       root, those named and what depends on them, or all; with --land, carry it\n"
    "                                       through: push each update on a branch, wait for its CI, move development\n"
    "  retire <home> [--repo <dir>]         archive an old home once every dependent reaches the new one\n"
    "  repos <org | org home> [--json]      list the org's repos merged by id, with the credentials git holds\n"
    "  org commit <org> [<sub-org> <id>]    commit the declaring repo's org change, signed, with its Naula-Org line\n"
    "  stamp [<checkout>] [--json]          print the coordinates a release is published under, as key=value lines\n"
    "  status [<folder>] [--all] [--json]   show every repo beneath the root with work only on this disk or out of\n"
    "                                       date; asks no host and changes nothing\n";

/** Apart, as C promises no literal longer than 4095 characters. */
static const char ci_text[] =
    "  ci fetch <job> [--repo <dir>]        place the dependencies and tools of the job, as ci run does first\n"
    "  ci run <job> [--repo <dir>] [--files <new folder>]   run a job of ci.json here as a git host would, and hold the\n"
    "                                       files it made to its writes; ends with the exit code of the command that\n"
    "                                       failed; --files also copies them there for a commit elsewhere\n"
    "  ci commit <job> --files <folder> [--repo <dir>]   commit the files of that folder to the default branch of origin\n"
    "                                       and push them; the checkout stays as it is\n"
    "  ci promote <job> --files <folder> [--repo <dir>]   merge the checked out commit of development into the\n"
    "                                       default branch of origin and push that; folder is one naula may work in\n"
    "  ci write | ci check [--repo <dir>]   write the file each git host needs from ci.json, or refuse one that is not\n"
    "                                       what write would make\n";

static const char options_text[] =
    "A home is a place: github:<number>, gitea@<host>:<number>, web:<domain> or a git url.\n"
    "Options: --root <folder>, --json (resolve, check, repos, stamp, status, update --chain),\n"
    "  --offline, --accept-rewrite <commit>,\n"
    "  --accept-home <provider>[@<host>]:<account> (sync, new: write to a home in an account no held org owns),\n"
    "  --accept-org <org> (sync: apply an org change no listed key signed), --accept-number <number>,\n"
    "  --accept-commit <commit> (update: take this newer commit of a dependency no provider confirms),\n"
    "  --accept-account <provider>[@<host>]:<account> (sync: move an org into the account its new name gives).\n"
    "  Exit 0 done, 1 refused, 2 usage; ci run also with the code of a command that failed.\n";

static void print_usage(FILE *stream) {
    fputs(commands_text, stream);
    cli_print_plain_lines_format(stream, "%s", ci_text);
    fputs(options_text, stream);
}

void cli_usage(void) {
    print_usage(stdout);
}

int cli_usage_error(const char *command, const char *format, ...) {
    va_list arguments;
    va_start(arguments, format);
    fprintf(stderr, "naula %s: ", command);
    vfprintf(stderr, format, arguments);
    fputc('\n', stderr);
    va_end(arguments);
    print_usage(stderr);
    return CLI_USAGE;
}

naula_refusal cli_fresh_refusal(void) {
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    return refusal;
}

int cli_refused(naula_status status, const naula_refusal *refusal) {
    if (status == NAULA_OUT_OF_MEMORY) {
        fputs("naula: out-of-memory: naula ran out of memory\n  fix: close some programs and try again\n", stderr);
        return CLI_REFUSED;
    }
    const char *code = refusal->code[0] == '\0' ? "refused" : refusal->code;
    fputs("naula: ", stderr);
    cli_print_plain_lines(stderr, code);
    fputs(": ", stderr);
    cli_print_plain_lines(stderr, refusal->detail);
    fputc('\n', stderr);
    if (refusal->fix != NULL) {
        fprintf(stderr, "  fix: %s\n", refusal->fix);
    }
    return CLI_REFUSED;
}

typedef struct option_spec {
    const char *name;
    unsigned allowed;
} option_spec;

static const option_spec value_options[] = {
    {"--at", CLI_ALLOW_AT},
    {"--root", CLI_ALLOW_ROOT},
    {"--repo", CLI_ALLOW_REPO},
    {"--previous", CLI_ALLOW_PREVIOUS},
    {"--home", CLI_ALLOW_HOME},
    {"--ref", CLI_ALLOW_REF},
    {"--accept-rewrite", CLI_ALLOW_ACCEPT},
    {"--accept-home", CLI_ALLOW_ACCEPT},
    {"--accept-org", CLI_ALLOW_ACCEPT},
    {"--accept-account", CLI_ALLOW_ACCEPT},
    {"--project", CLI_ALLOW_PROJECT},
    {"--fork-id", CLI_ALLOW_FORK_ID},
    {"--files", CLI_ALLOW_FILES},
    {"--accept-number", CLI_ALLOW_ACCEPT},
    {"--accept-commit", CLI_ALLOW_ACCEPT_COMMIT},
};

static int push(const char **list, size_t *count, const char *value) {
    if (*count >= CLI_LIST_LIMIT) {
        return 0;
    }
    list[(*count)++] = value;
    return 1;
}

static int read_number(const char *text, uint64_t *number) {
    if (text[0] < '1' || text[0] > '9' || strlen(text) > 20) {
        return 0;
    }
    char *end = NULL;
    errno = 0;
    unsigned long long value = strtoull(text, &end, 10);
    *number = (uint64_t)value;
    return errno == 0 && end != NULL && *end == '\0';
}

static int is_whole_commit(const char *text) {
    size_t length = strspn(text, "0123456789abcdef");
    return text[length] == '\0' && (length == 40 || length == 64);
}

static int take_value(const char *command, const char *name, const char *value, cli_arguments *arguments) {
    int stored = 1;
    if (strcmp(name, "--at") == 0) {
        stored = push(arguments->at, &arguments->at_count, value);
    } else if (strcmp(name, "--root") == 0) {
        arguments->root = value;
    } else if (strcmp(name, "--repo") == 0) {
        arguments->repo = value;
    } else if (strcmp(name, "--previous") == 0) {
        arguments->previous = value;
    } else if (strcmp(name, "--home") == 0) {
        arguments->home = value;
    } else if (strcmp(name, "--ref") == 0) {
        arguments->ref = value;
    } else if (strcmp(name, "--project") == 0) {
        arguments->project = value;
    } else if (strcmp(name, "--fork-id") == 0) {
        arguments->fork_id = value;
    } else if (strcmp(name, "--files") == 0) {
        arguments->files = value;
    } else if (strcmp(name, "--accept-rewrite") == 0) {
        stored = push(arguments->accept_rewrite, &arguments->accept_rewrite_count, value);
    } else if (strcmp(name, "--accept-home") == 0) {
        stored = push(arguments->accept_home, &arguments->accept_home_count, value);
    } else if (strcmp(name, "--accept-org") == 0) {
        stored = push(arguments->accept_org, &arguments->accept_org_count, value);
    } else if (strcmp(name, "--accept-account") == 0) {
        stored = push(arguments->accept_account, &arguments->accept_account_count, value);
    } else if (strcmp(name, "--accept-commit") == 0) {
        if (!is_whole_commit(value)) {
            return cli_usage_error(command, "--accept-commit takes a whole commit id, not %s", value) == 0;
        }
        stored = push(arguments->accept_commit, &arguments->accept_commit_count, value);
    } else {
        uint64_t number = 0;
        if (!read_number(value, &number)) {
            return cli_usage_error(command, "--accept-number takes a repository number, not %s", value) == 0;
        }
        stored = arguments->accept_number_count < CLI_LIST_LIMIT;
        if (stored) {
            arguments->accept_number[arguments->accept_number_count++] = number;
        }
    }
    return stored ? 1 : cli_usage_error(command, "%s is given more than %d times", name, CLI_LIST_LIMIT) == 0;
}

static const option_spec *value_option(const char *word) {
    for (size_t index = 0; index < sizeof value_options / sizeof value_options[0]; index++) {
        if (strcmp(word, value_options[index].name) == 0) {
            return &value_options[index];
        }
    }
    return NULL;
}

static int take_word(const char *command, int count, char **values, int *index, unsigned allowed,
                     cli_arguments *arguments) {
    const char *word = values[*index];
    if (strcmp(word, "--json") == 0 && (allowed & CLI_ALLOW_JSON)) {
        arguments->json = 1;
        return 1;
    }
    if (strcmp(word, "--offline") == 0 && (allowed & CLI_ALLOW_OFFLINE)) {
        arguments->offline = 1;
        return 1;
    }
    if (strcmp(word, "--dry-run") == 0 && (allowed & CLI_ALLOW_DRY_RUN)) {
        arguments->dry_run = 1;
        return 1;
    }
    if (strcmp(word, "--yes") == 0 && (allowed & CLI_ALLOW_YES)) {
        arguments->yes = 1;
        return 1;
    }
    if (strcmp(word, "--all") == 0 && (allowed & CLI_ALLOW_ALL)) {
        arguments->all = 1;
        return 1;
    }
    if (strcmp(word, "--chain") == 0 && (allowed & CLI_ALLOW_CHAIN)) {
        arguments->chain = 1;
        return 1;
    }
    if (strcmp(word, "--addresses") == 0 && (allowed & CLI_ALLOW_ADDRESSES)) {
        arguments->addresses = 1;
        return 1;
    }
    if (strcmp(word, "--land") == 0 && (allowed & CLI_ALLOW_CHAIN)) {
        arguments->land = 1;
        return 1;
    }
    if (strcmp(word, "--private") == 0 && (allowed & CLI_ALLOW_PRIVATE)) {
        arguments->private_repo = 1;
        return 1;
    }
    const option_spec *option = value_option(word);
    if (option != NULL && (allowed & option->allowed)) {
        if (*index + 1 >= count) {
            return cli_usage_error(command, "%s needs a value", word) == 0;
        }
        *index += 1;
        return take_value(command, word, values[*index], arguments);
    }
    if (word[0] == '-') {
        return cli_usage_error(command, "does not take %s", word) == 0;
    }
    return push(arguments->positional, &arguments->positional_count, word) ||
           cli_usage_error(command, "takes too many arguments") == 0;
}

int cli_parse_arguments(const char *command, int count, char **values, unsigned allowed, size_t minimum,
                        size_t maximum, cli_arguments *arguments) {
    memset(arguments, 0, sizeof *arguments);
    for (int index = 0; index < count; index++) {
        if (!take_word(command, count, values, &index, allowed, arguments)) {
            return 0;
        }
    }
    if (arguments->positional_count < minimum || arguments->positional_count > maximum) {
        cli_usage_error(command, "takes %zu to %zu arguments, not %zu", minimum, maximum, arguments->positional_count);
        return 0;
    }
    return 1;
}

char *cli_format(const char *format, ...) {
    va_list arguments;
    va_start(arguments, format);
    va_list measured;
    va_copy(measured, arguments);
    int needed = vsnprintf(NULL, 0, format, measured);
    va_end(measured);
    char *text = needed < 0 ? NULL : naula_memory_allocate((size_t)needed + 1);
    if (text != NULL) {
        vsnprintf(text, (size_t)needed + 1, format, arguments);
    }
    va_end(arguments);
    return text;
}

char *cli_join(const char *folder, const char *name) {
    size_t length = strlen(folder);
    int has_separator = length > 0 && (folder[length - 1] == '/' || folder[length - 1] == '\\');
    return cli_format(has_separator ? "%s%s" : "%s/%s", folder, name);
}

void cli_git_refusal(const char *const *arguments, const naula_run_result *result, naula_refusal *refusal) {
    while (arguments[0] != NULL && arguments[1] != NULL && strcmp(arguments[0], "-c") == 0) {
        arguments += 2;
    }
    size_t length = strlen(result->error);
    while (length > 0 && (result->error[length - 1] == '\n' || result->error[length - 1] == '\r')) {
        length--;
    }
    naula_refuse(refusal, "git-failed", "run the same git command by hand to see why", "git %s exited %d: %.*s",
                 arguments[0], result->exit_code, (int)(length > 700 ? 700 : length), result->error);
}

/** What of `url` git may print without its scheme: `account/name` or a folder, "" for none. */
static void path_of_url(const char *url, char *path, size_t size) {
    const char *authority = url == NULL ? NULL : strstr(url, "://");
    const char *slash = authority == NULL ? NULL : strchr(authority + 3, '/');
    snprintf(path, size, "%s", slash == NULL ? "" : slash + 1);
    size_t length = strlen(path);
    if (length > 4 && strcmp(path + length - 4, ".git") == 0) {
        path[length - 4] = '\0';
    }
}

static int starts_address(const char *detail, const char *at, const char *path) {
    int is_start = at == detail || strchr(WORD_ENDS, at[-1]) != NULL;
    const char *scheme = is_start ? strstr(at, "://") : NULL;
    return (scheme != NULL && (size_t)(scheme - at) < strcspn(at, WORD_ENDS)) ||
           (path[0] != '\0' && strncmp(at, path, strlen(path)) == 0);
}

void cli_refusal_conceal(naula_refusal *refusal, const char *url) {
    char told[sizeof refusal->detail];
    char path[sizeof refusal->detail];
    size_t length = 0;
    path_of_url(url, path, sizeof path);
    for (const char *at = refusal->detail; *at != '\0' && length + sizeof CONCEALED < sizeof told;) {
        if (starts_address(refusal->detail, at, path)) {
            length += (size_t)snprintf(told + length, sizeof told - length, "%s", CONCEALED);
            at += strcspn(at, WORD_ENDS);
        } else {
            told[length++] = *at++;
        }
    }
    told[length] = '\0';
    memcpy(refusal->detail, told, length + 1);
}

naula_status cli_git(const char *repository, const char *const *arguments, naula_run_result *result,
                     naula_refusal *refusal) {
    naula_status status = naula_git_run(repository, arguments, NULL, 0, result, refusal);
    if (status == NAULA_OK && result->exit_code != 0) {
        cli_git_refusal(arguments, result, refusal);
        naula_run_result_release(result);
        return NAULA_REFUSED;
    }
    return status;
}

int cli_clone_url_is_allowed(const char *url) {
    if (url == NULL) {
        return 0;
    }
#if defined(NAULA_TEST_HOOKS)
    if (strncmp(url, "file://", 7) == 0 || strncmp(url, "http://127.0.0.1:", 17) == 0) {
        return 1;
    }
#endif
    return strncmp(url, "https://", 8) == 0 && url[8] != '\0';
}

static int is_git_segment(const char *segment, size_t length) {
    static const char git_folder[] = ".git";
    if (length != sizeof git_folder - 1) {
        return 0;
    }
    for (size_t index = 0; index < length; index++) {
        if (tolower((unsigned char)segment[index]) != git_folder[index]) {
            return 0;
        }
    }
    return 1;
}

naula_status cli_refuse_links_below(const char *repository, const char *relative, naula_refusal *refusal) {
    naula_status status = NAULA_OK;
    for (const char *end = relative; status == NAULA_OK && *end != '\0';) {
        const char *start = end;
        while (*end != '\0' && *end != '/') {
            end++;
        }
        if (is_git_segment(start, (size_t)(end - start))) {
            naula_refuse(refusal, "path-in-git", "name a path outside .git",
                         "%s runs through a .git folder", relative);
            return NAULA_REFUSED;
        }
        char *prefix = cli_format("%s/%.*s", repository, (int)(end - relative), relative);
        if (prefix == NULL) {
            return NAULA_OUT_OF_MEMORY;
        }
        disk_kind kind = DISK_MISSING;
        unsigned long error = 0;
        if (disk_kind_of(prefix, &kind, &error) != NAULA_OK) {
            naula_refuse(refusal, "path-unreadable", "check the folder can be read", "cannot read %s", prefix);
            status = NAULA_REFUSED;
        } else if (kind == DISK_LINK || kind == DISK_OTHER) {
            naula_refuse_on_one_line(refusal, "path-linked", "remove the link; naula writes only into real folders",
                                     "%s is a link or reparse point, so writing %s could reach outside", prefix,
                                     relative);
            status = NAULA_REFUSED;
        }
        naula_memory_release(prefix);
        if (kind == DISK_MISSING) {
            break;
        }
        end += *end == '/';
    }
    return status;
}

void cli_keep_on_one_line(naula_refusal *refusal) {
    for (char *at = refusal->detail; *at != '\0'; at++) {
        *at = *at == '\n' || *at == '\r' ? ' ' : *at;
    }
}
