#include <stdio.h>
#include <string.h>

#include "check_run.h"
#include "naula/memory.h"
#include "naula/org.h"

static const char *const DERIVE_FIX =
    "state the repo's homes, or push it to an account its org places repos in (the first account per provider)";

static const char *const KEEP_HOMES_FIX =
    "keep the line below in repo.json; delete it only once the org's placements give exactly those homes";

static int same_text(const char *left, const char *right) {
    return (left == NULL && right == NULL) || (left != NULL && right != NULL && strcmp(left, right) == 0);
}

size_t check_home_chain(const check_run *run, const naula_org_declaration **levels, size_t capacity,
                        naula_org_chain *chain) {
    size_t count = 0;
    for (size_t index = 0; run->home_orgs_read && index < run->home_orgs.length && count < capacity; index++) {
        levels[count++] = run->naming.levels[run->home_orgs.path[index]].org;
    }
    chain->size = sizeof *chain;
    chain->levels = levels;
    chain->level_count = count;
    return count;
}

const naula_home *check_homes_of(const check_run *run, size_t *count) {
    if (run->file.home_count > 0) {
        *count = run->file.home_count;
        return run->file.homes;
    }
    *count = run->derived_count;
    return run->derived;
}

static int home_is_derived(const check_run *run, const check_account *home) {
    for (size_t index = 0; index < run->derived_count; index++) {
        const naula_home *derived = &run->derived[index];
        check_account account = {derived->provider, derived->host, derived->account};
        if (check_same_account(&account, home)) {
            return 1;
        }
    }
    return 0;
}

static char *homes_line(const naula_home *homes, size_t count) {
    char *line = naula_memory_duplicate_text("\"homes\": [");
    for (size_t index = 0; line != NULL && index < count; index++) {
        const naula_home *home = &homes[index];
        char *host = home->host == NULL ? cli_format("%s", "") : cli_format(", \"host\": \"%s\"", home->host);
        char *longer = host == NULL ? NULL
                                    : cli_format("%s%s{\"provider\": \"%s\"%s, \"account\": \"%s\"}", line,
                                                 index == 0 ? "" : ", ", home->provider, host, home->account);
        naula_memory_release(host);
        naula_memory_release(line);
        line = longer;
    }
    char *closed = line == NULL ? NULL : cli_format("%s]", line);
    naula_memory_release(line);
    return closed;
}

static int states_home(const naula_repo_file *file, const naula_home *home) {
    for (size_t index = 0; index < file->home_count; index++) {
        const naula_home *stated = &file->homes[index];
        if (home->kind == NAULA_HOME_PROVIDER ? naula_home_same_account(stated, home)
                                              : stated->kind == home->kind && same_text(stated->domain, home->domain) &&
                                                    same_text(stated->url, home->url)) {
            return 1;
        }
    }
    return 0;
}

typedef struct drop_search {
    check_run *run;
    int drops;
} drop_search;

static int find_drop(void *context, const char *commit) {
    drop_search *search = context;
    naula_repo_file earlier;
    if (!check_git_file_at(search->run->repository, commit, &earlier)) {
        return 1;
    }
    for (size_t index = 0; index < earlier.home_count && !search->drops; index++) {
        search->drops = !states_home(&search->run->file, &earlier.homes[index]);
    }
    naula_repo_file_release(&earlier);
    return !search->drops;
}

/**
 * Whether some version the checkout's history holds states a home the file no longer lists: such a list is the drop,
 * kept for good since a drop holds only while a version states it (spec 4.1, 5.3).
 */
static int drops_a_home(check_run *run) {
    char *commits = check_git_versions(run->repository, "HEAD", 0);
    drop_search search = {run, 0};
    check_each_commit(commits, find_drop, &search);
    naula_memory_release(commits);
    return search.drops;
}

static void note_derivable(check_run *run) {
    if (!naula_homes_equal(run->file.homes, run->file.home_count, run->derived, run->derived_count) ||
        drops_a_home(run)) {
        return;
    }
    check_add(&run->findings, CHECK_NOTE, "homes-derivable", "delete the line below from repo.json",
              "the homes the file states are those its org's placements give it, so they need not be written");
    check_attach_line(&run->findings, homes_line(run->file.homes, run->file.home_count));
}

void check_derived_homes(check_run *run) {
    int states_none = run->file.home_count == 0 && (run->file.id == NULL || strncmp(run->file.id, "local:", 6) != 0);
    if (!run->home_known || !run->home_orgs_read) {
        return;
    }
    const naula_org_declaration *levels[CHECK_NAMING_DEPTH];
    naula_org_chain chain;
    naula_refusal refusal = cli_fresh_refusal();
    naula_status status = NAULA_REFUSED;
    if (check_home_chain(run, levels, CHECK_NAMING_DEPTH, &chain) > 0) {
        status = naula_homes_derive(&chain, run->file.name, &run->derived, &run->derived_count, &refusal);
    }
    check_out_of_memory(&run->findings, status);
    check_account home = {run->home.provider, run->home.host, run->home_repository.account};
    if (!states_none) {
        if (status == NAULA_OK) {
            note_derivable(run);
        }
        return;
    }
    if (status != NAULA_OK && status != NAULA_OUT_OF_MEMORY) {
        check_add(&run->findings, CHECK_ERROR, "homes-underivable", DERIVE_FIX,
                  "the file states no homes, and no org holding %s account %s, where the change was pushed, places "
                  "repos there",
                  home.provider, home.account);
    } else if (status == NAULA_OK && !home_is_derived(run, &home)) {
        check_add(&run->findings, CHECK_ERROR, "home-not-placed", DERIVE_FIX,
                  "the file states no homes, and the org holding %s account %s, where the change was pushed, does not "
                  "place its repos there",
                  home.provider, home.account);
    } else if (status == NAULA_OK && run->has_base_file && run->base_file.home_count > 0 &&
               !naula_homes_equal(run->base_file.homes, run->base_file.home_count, run->derived,
                                  run->derived_count)) {
        check_add(&run->findings, CHECK_ERROR, "homes-not-derivable", KEEP_HOMES_FIX,
                  "the change deletes the homes its base states, and its org's placements give it other homes, so the "
                  "deletion would move the repo");
        check_attach_line(&run->findings, homes_line(run->base_file.homes, run->base_file.home_count));
    }
}

static void check_import_name_change(const naula_repo_file *base, const naula_repo_file *change,
                                     check_findings *findings) {
    if (base->name == NULL || change->name == NULL || strcmp(base->name, change->name) == 0) {
        return;
    }
    const char *kept = naula_repo_file_import_name(base);
    if (strcmp(kept, naula_repo_file_import_name(change)) == 0) {
        return;
    }
    check_add(findings, CHECK_ERROR, "import-name-would-change", "write the line below in repo.json",
              "the change renames %s to %s, which would change the import name compilers reach it by from %s",
              base->name, change->name, kept);
    check_attach_line(findings, cli_format("\"importName\": \"%s\"", kept));
}

void check_file_change(const naula_repo_file *base, const naula_repo_file *change, const char *own_id,
                       check_findings *findings) {
    check_import_name_change(base, change, findings);
    check_standard_change(base, change, own_id, findings);
}

static int holds_finding(const check_findings *findings, const check_finding *wanted) {
    for (size_t index = 0; index < findings->count; index++) {
        if (strcmp(findings->items[index].code, wanted->code) == 0 &&
            strcmp(findings->items[index].detail, wanted->detail) == 0) {
            return 1;
        }
    }
    return 0;
}

/** The rules against the tip a force push replaced, each said once where the base already gave it. */
static void check_file_against_replaced(check_run *run) {
    check_findings *replaced = naula_memory_allocate(sizeof *replaced);
    if (replaced == NULL) {
        run->findings.out_of_memory = 1;
        return;
    }
    memset(replaced, 0, sizeof *replaced);
    check_file_change(&run->replaced_file, &run->file, run->own_id, replaced);
    run->findings.out_of_memory = run->findings.out_of_memory || replaced->out_of_memory;
    for (size_t index = 0; index < replaced->count; index++) {
        const check_finding *finding = &replaced->items[index];
        if (!holds_finding(&run->findings, finding)) {
            check_add(&run->findings, finding->level, finding->code, finding->fix, "%s", finding->detail);
            if (finding->line != NULL) {
                check_attach_line(&run->findings, naula_memory_duplicate_text(finding->line));
            }
        }
    }
    check_findings_release(replaced);
    naula_memory_release(replaced);
}

void check_file_kept(check_run *run) {
    if (run->has_base_file) {
        check_file_change(&run->base_file, &run->file, run->own_id, &run->findings);
    }
    if (run->has_replaced_file) {
        check_file_against_replaced(run);
    }
}
