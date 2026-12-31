#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "naula/org.h"
#include "naula/repo_file.h"

#ifndef NAULA_REPO_FILE_FIXTURES
#error "NAULA_REPO_FILE_FIXTURES names test/fixtures/repo-file"
#endif

#define ID_A "git:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
#define ID_B "git:bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
#define ID_C "git:cccccccccccccccccccccccccccccccccccccccc"
#define ID_D "git:dddddddddddddddddddddddddddddddddddddddd"
#define PLACE(number) "{ \"url\": \"https://github.com/x/r" number "\", \"number\": \"github:" number "\" }"
#define PARENT_REFERENCE "\"parent\":{\"id\":\"git:eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee\",\"at\":[" PLACE("1") "]}"

static naula_status parse_text(const char *text, naula_repo_file *file) {
    memset(file, 0, sizeof *file);
    file->size = sizeof *file;
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    naula_status status = naula_repo_file_parse((const uint8_t *)text, strlen(text), file, &refusal);
    if (status != NAULA_OK) {
        fprintf(stderr, "cannot parse: %s: %s\n", refusal.code, refusal.detail);
        check_failures++;
    }
    return status;
}

static naula_status parse_fixture(const char *name, naula_repo_file *file) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s/repo.json", NAULA_REPO_FILE_FIXTURES, name);
    FILE *stream = fopen(path, "rb");
    if (stream == NULL) {
        fprintf(stderr, "cannot open %s\n", path);
        check_failures++;
        return NAULA_NOT_FOUND;
    }
    static char text[16384];
    size_t length = fread(text, 1, sizeof text - 1, stream);
    fclose(stream);
    text[length] = '\0';
    return parse_text(text, file);
}

static naula_refusal fresh_refusal(void) {
    naula_refusal refusal;
    memset(&refusal, 0, sizeof refusal);
    refusal.size = sizeof refusal;
    return refusal;
}

static const naula_org_declaration *entry(const naula_org_declaration *org, const char *name) {
    for (size_t index = 0; index < org->suborg_count; index++) {
        if (strcmp(org->suborgs[index].name, name) == 0) {
            return &org->suborgs[index];
        }
    }
    fprintf(stderr, "no suborg %s\n", name);
    check_failures++;
    return NULL;
}

static naula_home home(const char *provider, const char *host, const char *account) {
    naula_home made;
    memset(&made, 0, sizeof made);
    made.size = sizeof made;
    made.kind = NAULA_HOME_PROVIDER;
    made.provider = (char *)provider;
    made.host = (char *)host;
    made.account = (char *)account;
    return made;
}

static void expect_homes(const naula_org_declaration *const *levels, size_t level_count, const naula_home *wanted,
                         size_t wanted_count, const char *label) {
    naula_org_chain chain = {sizeof chain, levels, level_count};
    naula_home *homes = NULL;
    size_t count = 0;
    naula_refusal refusal = fresh_refusal();
    naula_status status = naula_homes_derive(&chain, "tools", &homes, &count, &refusal);
    if (status != NAULA_OK || !naula_homes_equal(homes, count, wanted, wanted_count)) {
        fprintf(stderr, "%s: derived %zu homes (%s %s)\n", label, count, refusal.code, refusal.detail);
        check_failures++;
    }
    naula_homes_release(homes, count);
}

static void expect_unauthorized(const naula_org_declaration *const *levels, size_t level_count, const char *label) {
    naula_org_chain chain = {sizeof chain, levels, level_count};
    naula_home *homes = NULL;
    size_t count = 0;
    naula_refusal refusal = fresh_refusal();
    naula_status status = naula_homes_derive(&chain, "tools", &homes, &count, &refusal);
    if (status != NAULA_REFUSED || homes != NULL || count != 0 || strcmp(refusal.code, "placement-unauthorized") != 0) {
        fprintf(stderr, "%s: expected placement-unauthorized, got %d with %zu homes (%s)\n", label, (int)status, count,
                refusal.code);
        check_failures++;
    }
    naula_homes_release(homes, count);
}

static void suborg_in_parent_gets_homes_in_the_parent_account(void) {
    naula_repo_file file;
    if (parse_fixture("suborg-in-parent", &file) != NAULA_OK) {
        return;
    }
    const naula_org_declaration *forebay = entry(file.org, "forebay");
    size_t count = 0;
    const naula_placement *placements = naula_org_placements(forebay, &count);
    CHECK(count == 2 && !placements[0].in_parent && placements[1].in_parent);
    const naula_org_declaration *levels[] = {forebay, file.org};
    naula_home wanted[] = {home("github", NULL, "forebay"), home("forgejo", "codeberg.org", "spisor")};
    expect_homes(levels, 2, wanted, 2, "forebay's codeberg repos live in spisor's account");
    naula_repo_file_release(&file);
}

static const char *const OWN_FOREBAY =
    "{\"format\":4,\"name\":\"docs\",\"org\":{\"name\":\"forebay\"," PARENT_REFERENCE ","
    "\"accounts\":[{\"provider\":\"github\"},{\"provider\":\"forgejo\",\"host\":\"codeberg.org\",\"in\":\"parent\"}]}}";

static void in_parent_outside_the_parents_own_file_is_unauthorized(void) {
    naula_repo_file own;
    naula_repo_file silent;
    naula_repo_file other_provider;
    naula_repo_file granting;
    if (parse_text(OWN_FOREBAY, &own) != NAULA_OK) {
        return;
    }
    parse_text("{\"format\":4,\"name\":\"organization\",\"org\":{\"name\":\"spisor\",\"accounts\":[{\"provider\":"
               "\"github\"},{\"provider\":\"forgejo\",\"host\":\"codeberg.org\"}],\"suborgs\":{\"forebay\":{}}}}",
               &silent);
    parse_text("{\"format\":4,\"name\":\"organization\",\"org\":{\"name\":\"spisor\",\"accounts\":[{\"provider\":"
               "\"github\"},{\"provider\":\"forgejo\",\"host\":\"codeberg.org\"}],\"suborgs\":{\"forebay\":{"
               "\"accounts\":[{\"provider\":\"github\",\"in\":\"parent\"},{\"provider\":\"forgejo\",\"host\":"
               "\"codeberg.org\"}]}}}}",
               &other_provider);
    parse_text("{\"format\":4,\"name\":\"organization\",\"org\":{\"name\":\"spisor\",\"accounts\":[{\"provider\":"
               "\"github\"},{\"provider\":\"forgejo\",\"host\":\"codeberg.org\"}],\"suborgs\":{\"forebay\":{"
               "\"accounts\":[{\"provider\":\"forgejo\",\"host\":\"codeberg.org\",\"in\":\"parent\"}]}}}}",
               &granting);
    const naula_org_declaration *alone[] = {own.org};
    expect_unauthorized(alone, 1, "an org with no parent level");
    const naula_org_declaration *unlisted[] = {own.org, silent.org};
    expect_unauthorized(unlisted, 2, "a parent whose entry says nothing of the placement");
    const naula_org_declaration *elsewhere[] = {own.org, other_provider.org};
    expect_unauthorized(elsewhere, 2, "a parent granting another provider");
    const naula_org_declaration *granted[] = {own.org, granting.org};
    naula_home wanted[] = {home("github", NULL, "forebay"), home("forgejo", "codeberg.org", "spisor")};
    expect_homes(granted, 2, wanted, 2, "the parent's entry grants the placement");
    naula_repo_file_release(&granting);
    naula_repo_file_release(&other_provider);
    naula_repo_file_release(&silent);
    naula_repo_file_release(&own);
}

static void a_suborg_with_no_account_anywhere_lives_in_its_parent(void) {
    naula_repo_file file;
    if (parse_fixture("suborg-in-parent", &file) != NAULA_OK) {
        return;
    }
    const naula_org_declaration *levels[] = {entry(file.org, "harbour"), file.org};
    CHECK(levels[0] != NULL && levels[0]->account_count == 0);
    naula_home wanted[] = {home("github", NULL, "spisor"), home("forgejo", "codeberg.org", "spisor")};
    expect_homes(levels, 2, wanted, 2, "a sub-org with no account lives in its parent");
    naula_repo_file_release(&file);
}

typedef struct membership_case {
    const char *id;
    naula_home homes[2];
    size_t home_count;
    int id_shared;
} membership_case;

static naula_membership member_of(const naula_org_declaration *org, const membership_case *asked) {
    const naula_org_declaration *levels[] = {org};
    naula_org_chain chain = {sizeof chain, levels, 1};
    naula_member_query query = {sizeof query, asked->id, asked->homes, asked->home_count, asked->id_shared};
    naula_membership membership;
    memset(&membership, 0, sizeof membership);
    membership.size = sizeof membership;
    naula_refusal refusal = fresh_refusal();
    CHECK(naula_org_member_of(&chain, &query, &membership, &refusal) == NAULA_OK);
    return membership;
}

static void expect_member(const naula_org_declaration *org, const membership_case *asked,
                          const naula_org_declaration *suborg, unsigned findings, const char *label) {
    naula_membership membership = member_of(org, asked);
    if (membership.suborg != suborg || membership.findings != findings) {
        fprintf(stderr, "%s: got %s with findings %u\n", label,
                membership.suborg == NULL ? "the org" : membership.suborg->name, membership.findings);
        check_failures++;
    }
}

static void members_decides_which_parent_repos_are_the_suborgs(void) {
    naula_repo_file file;
    if (parse_fixture("suborg-in-parent", &file) != NAULA_OK) {
        return;
    }
    membership_case listed = {ID_A, {home("forgejo", "codeberg.org", "spisor")}, 1, 0};
    expect_member(file.org, &listed, entry(file.org, "forebay"), 0, "a listed repo in the shared account");
    membership_case unlisted = {ID_D, {home("forgejo", "codeberg.org", "spisor")}, 1, 0};
    expect_member(file.org, &unlisted, NULL, 0, "an unlisted repo in the shared account");
    membership_case harbour = {ID_C, {home("github", NULL, "spisor")}, 1, 0};
    expect_member(file.org, &harbour, entry(file.org, "harbour"), 0, "a repo of a sub-org with no account");
    naula_repo_file_release(&file);
}

static void a_home_in_the_suborgs_own_account_makes_it_a_member(void) {
    naula_repo_file file;
    if (parse_fixture("suborg-in-parent", &file) != NAULA_OK) {
        return;
    }
    membership_case own = {ID_D, {home("github", NULL, "Forebay")}, 1, 0};
    expect_member(file.org, &own, entry(file.org, "forebay"), 0, "an unlisted repo in forebay's own account");
    naula_repo_file_release(&file);
}

static void a_provider_attested_account_outranks_the_list(void) {
    naula_repo_file file;
    if (parse_fixture("suborg-in-parent", &file) != NAULA_OK) {
        return;
    }
    membership_case attested = {ID_C, {home("forgejo", "codeberg.org", "spisor"), home("github", NULL, "forebay")}, 2,
                                1};
    expect_member(file.org, &attested, entry(file.org, "forebay"), 0, "harbour's list loses to forebay's account");
    naula_repo_file_release(&file);
}

static void a_repo_in_two_lists_is_member_contested(void) {
    naula_repo_file file;
    if (parse_text("{\"format\":4,\"name\":\"organization\",\"org\":{\"name\":\"spisor\",\"accounts\":[{\"provider\":"
                   "\"github\"}],\"suborgs\":{\"forebay\":{\"members\":[\"" ID_A "\"]},"
                   "\"harbour\":{\"members\":[\"" ID_B
                   "\",\"" ID_A "\"]}}}}",
                   &file) != NAULA_OK) {
        return;
    }
    membership_case twice = {ID_A, {home("github", NULL, "spisor")}, 1, 0};
    naula_membership membership = member_of(file.org, &twice);
    CHECK(membership.findings == NAULA_MEMBER_CONTESTED);
    CHECK(membership.suborg == entry(file.org, "forebay") && membership.contested_with == entry(file.org, "harbour"));
    const naula_org_declaration *levels[] = {file.org};
    naula_org_chain chain = {sizeof chain, levels, 1};
    const naula_org_declaration *member_levels[2];
    naula_org_chain member_chain = {sizeof member_chain, NULL, 0};
    naula_refusal refusal = fresh_refusal();
    CHECK(naula_org_chain_of_member(&chain, &membership, member_levels, 2, &member_chain, &refusal) == NAULA_OK);
    CHECK(member_chain.level_count == 1 && member_chain.levels[0] == file.org);
    membership_case once = {ID_B, {home("github", NULL, "spisor")}, 1, 0};
    expect_member(file.org, &once, entry(file.org, "harbour"), 0, "a repo one list names");
    naula_repo_file_release(&file);
}

static void a_members_id_shared_by_two_same_root_repos_is_contested(void) {
    naula_repo_file file;
    if (parse_fixture("suborg-in-parent", &file) != NAULA_OK) {
        return;
    }
    membership_case shared = {ID_A, {home("forgejo", "codeberg.org", "spisor")}, 1, 1};
    naula_membership membership = member_of(file.org, &shared);
    CHECK(membership.suborg == NULL && membership.findings == NAULA_MEMBER_CONTESTED);
    CHECK(membership.contested_with == entry(file.org, "forebay"));
    membership_case unlisted_shared = {ID_D, {home("forgejo", "codeberg.org", "spisor")}, 1, 1};
    expect_member(file.org, &unlisted_shared, NULL, 0, "an unlisted shared id is the org's, uncontested");
    naula_repo_file_release(&file);
}

static void a_member_homed_outside_the_tree_is_noted(void) {
    naula_repo_file file;
    if (parse_fixture("suborg-in-parent", &file) != NAULA_OK) {
        return;
    }
    membership_case outside = {ID_A, {home("github", NULL, "someone-else")}, 1, 0};
    expect_member(file.org, &outside, NULL, NAULA_MEMBER_ELSEWHERE, "a listed repo homed outside the tree");
    membership_case unheard = {ID_A, {home("github", NULL, "spisor")}, 0, 0};
    expect_member(file.org, &unheard, entry(file.org, "forebay"), 0, "a listed repo with no home yet");
    naula_repo_file_release(&file);
}

static void a_membership_change_never_moves_a_served_repo_and_notes_member_misplaced(void) {
    naula_repo_file file;
    if (parse_fixture("suborg-in-parent", &file) != NAULA_OK) {
        return;
    }
    membership_case served = {ID_A, {home("github", NULL, "spisor"), home("forgejo", "codeberg.org", "spisor")}, 2, 0};
    expect_member(file.org, &served, entry(file.org, "forebay"), NAULA_MEMBER_MISPLACED,
                  "forebay places its github repos in its own account");
    CHECK(strcmp(served.homes[0].account, "spisor") == 0);
    membership_case placed = {ID_B, {home("github", NULL, "forebay"), home("forgejo", "codeberg.org", "spisor")}, 2,
                              0};
    expect_member(file.org, &placed, entry(file.org, "forebay"), 0, "served where forebay places it");
    naula_repo_file_release(&file);
}

static const char *naming_retired(const naula_org_declaration *org) {
    const naula_naming *naming = naula_org_naming(org);
    return naming == NULL || naming->retired_count == 0 ? NULL : naming->retired[0];
}

static naula_org_chain chain_of(const naula_org_declaration *org, const membership_case *asked,
                                const naula_org_declaration **levels) {
    const naula_org_declaration *parent_levels[] = {org};
    naula_org_chain chain = {sizeof chain, parent_levels, 1};
    naula_membership membership = member_of(org, asked);
    naula_org_chain member = {sizeof member, NULL, 0};
    naula_refusal refusal = fresh_refusal();
    CHECK(naula_org_chain_of_member(&chain, &membership, levels, 2, &member, &refusal) == NAULA_OK);
    return member;
}

static void naming_of_a_parent_placed_repo_is_its_suborgs(void) {
    naula_repo_file file;
    if (parse_fixture("suborg-in-parent", &file) != NAULA_OK) {
        return;
    }
    membership_case placed = {ID_A, {home("forgejo", "codeberg.org", "spisor")}, 1, 0};
    const naula_org_declaration *levels[2];
    naula_org_chain chain = chain_of(file.org, &placed, levels);
    CHECK(chain.level_count == 2 && chain.levels[0] == entry(file.org, "forebay") && chain.levels[1] == file.org);
    const char *retired = chain.level_count == 2 ? naming_retired(chain.levels[0]) : NULL;
    CHECK(retired != NULL && strcmp(retired, "hub") == 0);
    CHECK(chain.level_count == 2 && naula_org_naming(chain.levels[1]) != NULL);
    naula_repo_file_release(&file);
}

static void dropping_a_repo_from_members_never_drops_the_parents_naming(void) {
    naula_repo_file listed;
    naula_repo_file dropped;
    if (parse_fixture("suborg-in-parent", &listed) != NAULA_OK) {
        return;
    }
    if (parse_text("{\"format\":4,\"name\":\"organization\",\"org\":{\"name\":\"spisor\",\"accounts\":[{\"provider\":"
                   "\"github\"},{\"provider\":\"forgejo\",\"host\":\"codeberg.org\"}],"
                   "\"naming\":{\"retired\":[\"cairn\"]},"
                   "\"suborgs\":{\"forebay\":{\"accounts\":[{\"provider\":\"github\"},"
                   "{\"provider\":\"forgejo\",\"host\":"
                   "\"codeberg.org\",\"in\":\"parent\"}],\"naming\":{\"retired\":[\"hub\"]},"
                   "\"members\":[\"" ID_B "\"]}}}}",
                   &dropped) != NAULA_OK) {
        naula_repo_file_release(&listed);
        return;
    }
    membership_case repo = {ID_A, {home("forgejo", "codeberg.org", "spisor")}, 1, 0};
    const naula_org_declaration *levels[2];
    naula_org_chain before = chain_of(listed.org, &repo, levels);
    CHECK(before.level_count == 2);
    naula_org_chain after = chain_of(dropped.org, &repo, levels);
    CHECK(after.level_count == 1 && after.levels != NULL && after.levels[0] == dropped.org);
    const char *retired = after.level_count >= 1 ? naming_retired(after.levels[after.level_count - 1]) : NULL;
    CHECK(retired != NULL && strcmp(retired, "cairn") == 0);
    naula_repo_file_release(&dropped);
    naula_repo_file_release(&listed);
}

static void a_name_held_by_parent_and_suborg_is_refused_when_they_share_an_account(void) {
    naula_repo_file file;
    if (parse_text("{\"format\":4,\"name\":\"organization\",\"org\":{\"name\":\"spisor\",\"accounts\":[{\"provider\":"
                   "\"github\"},{\"provider\":\"forgejo\",\"host\":\"codeberg.org\"}],\"naming\":{\"unique\":false},"
                   "\"suborgs\":{\"forebay\":{\"accounts\":[{\"provider\":\"github\"},"
                   "{\"provider\":\"forgejo\",\"host\":"
                   "\"codeberg.org\",\"in\":\"parent\"}]},\"compose\":{\"accounts\":[{\"provider\":\"github\"}]}}}}",
                   &file) != NAULA_OK) {
        return;
    }
    const naula_org_declaration *forebay = entry(file.org, "forebay");
    const naula_org_declaration *compose = entry(file.org, "compose");
    naula_org_repo_name shared[] = {{sizeof shared[0], "tools", file.org}, {sizeof shared[1], "Tools", forebay}};
    naula_refusal refusal = fresh_refusal();
    CHECK(naula_org_names_check(file.org, shared, 2, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "name-taken-in-parent", "a name held by the parent and a sub-org inside it");
    naula_org_repo_name apart[] = {{sizeof apart[0], "tools", file.org}, {sizeof apart[1], "tools", compose},
                                   {sizeof apart[2], "proxy", forebay}};
    refusal = fresh_refusal();
    CHECK(naula_org_names_check(file.org, apart, 3, &refusal) == NAULA_OK);
    naula_repo_file_release(&file);
}

int main(void) {
    suborg_in_parent_gets_homes_in_the_parent_account();
    in_parent_outside_the_parents_own_file_is_unauthorized();
    a_suborg_with_no_account_anywhere_lives_in_its_parent();
    members_decides_which_parent_repos_are_the_suborgs();
    a_home_in_the_suborgs_own_account_makes_it_a_member();
    a_provider_attested_account_outranks_the_list();
    a_repo_in_two_lists_is_member_contested();
    a_members_id_shared_by_two_same_root_repos_is_contested();
    a_member_homed_outside_the_tree_is_noted();
    a_membership_change_never_moves_a_served_repo_and_notes_member_misplaced();
    naming_of_a_parent_placed_repo_is_its_suborgs();
    dropping_a_repo_from_members_never_drops_the_parents_naming();
    a_name_held_by_parent_and_suborg_is_refused_when_they_share_an_account();
    return check_summary("org_test");
}
