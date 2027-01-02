#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "cJSON.h"
#include "home_internal.h"
#include "memory_testing.h"
#include "naula/json.h"
#include "naula/org.h"
#include "naula/repo_file.h"

#ifndef NAULA_REPO_FILE_FIXTURES
#error "NAULA_REPO_FILE_FIXTURES names test/fixtures/repo-file"
#endif
#ifndef NAULA_REPO_FILE_FORMAT_ONE
#error "NAULA_REPO_FILE_FORMAT_ONE names the format 1 fixture"
#endif

static const char *const VALID_FIXTURES[] = {"valid",           "valid-fork",
                                             "valid-local",     "valid-org",
                                             "valid-top-org",   "org-without-rules",
                                             "url-dependency",  "valid-member-of",
                                             "derived-homes",   "derived-import-name",
                                             "org-registries",  "rules-in-another-repo",
                                             "org-account-defaulted", "dependency-without-import-name",
                                             "suborg-in-parent", "versions"};
#define VALID_FIXTURE_COUNT (sizeof VALID_FIXTURES / sizeof VALID_FIXTURES[0])

typedef struct file_bytes {
    uint8_t *bytes;
    size_t length;
} file_bytes;

static file_bytes read_path(const char *path) {
    file_bytes read = {NULL, 0};
    FILE *stream = fopen(path, "rb");
    if (stream == NULL) {
        fprintf(stderr, "cannot open %s\n", path);
        check_failures++;
        return read;
    }
    fseek(stream, 0, SEEK_END);
    long size = ftell(stream);
    fseek(stream, 0, SEEK_SET);
    read.bytes = malloc((size_t)size + 1);
    read.length = fread(read.bytes, 1, (size_t)size, stream);
    read.bytes[read.length] = '\0';
    fclose(stream);
    return read;
}

static file_bytes read_fixture(const char *name) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s/repo.json", NAULA_REPO_FILE_FIXTURES, name);
    return read_path(path);
}

static void start(naula_repo_file *file, naula_refusal *refusal) {
    memset(file, 0, sizeof *file);
    file->size = sizeof *file;
    memset(refusal, 0, sizeof *refusal);
    refusal->size = sizeof *refusal;
}

static naula_status parse_text(const char *text, naula_repo_file *file, naula_refusal *refusal) {
    start(file, refusal);
    return naula_repo_file_parse((const uint8_t *)text, strlen(text), file, refusal);
}

static naula_status parse_past_text(const char *text, naula_repo_file *file, naula_refusal *refusal) {
    start(file, refusal);
    return naula_repo_file_parse_past((const uint8_t *)text, strlen(text), file, refusal);
}

static naula_status parse_fixture(const char *name, naula_repo_file *file, naula_refusal *refusal) {
    file_bytes read = read_fixture(name);
    start(file, refusal);
    naula_status status = naula_repo_file_parse(read.bytes, read.length, file, refusal);
    if (status != NAULA_OK) {
        fprintf(stderr, "%s: %s: %s\n", name, refusal->code, refusal->detail);
    }
    free(read.bytes);
    return status;
}

static void every_valid_fixture_parses(void) {
    for (size_t index = 0; index < VALID_FIXTURE_COUNT; index++) {
        naula_repo_file file;
        naula_refusal refusal;
        CHECK(parse_fixture(VALID_FIXTURES[index], &file, &refusal) == NAULA_OK);
        CHECK(file.format == 4 && file.name != NULL && naula_repo_file_import_name(&file) != NULL);
        naula_repo_file_release(&file);
    }
}

static void the_valid_fixture_reads_every_member(void) {
    naula_repo_file file;
    naula_refusal refusal;
    if (parse_fixture("valid", &file, &refusal) != NAULA_OK) {
        check_failures++;
        return;
    }
    check_text(file.name, "naula", "name");
    check_text(file.import_name, "naula", "importName");
    CHECK(file.home_count == 1 && file.homes[0].kind == NAULA_HOME_PROVIDER);
    check_text(file.homes[0].account, "intisy", "home account");
    CHECK(file.id == NULL);
    CHECK(file.metadata.present ==
          (NAULA_METADATA_DESCRIPTION | NAULA_METADATA_TOPICS | NAULA_METADATA_HOMEPAGE | NAULA_METADATA_SETTINGS));
    CHECK(file.metadata.topic_count == 2);
    check_text(file.metadata.topics[1], "git", "second topic");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(file.metadata.settings, "issues")));
    check_text(file.registry_npm, "intisy", "npm registry");
    check_text(file.registry_maven, "com.intisy", "maven registry");
    CHECK(file.dependency_count == 2);
    naula_dependency *second = &file.dependencies[1];
    check_text(second->reference.id,
               "git:4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f/plugins/runtime", "second id");
    CHECK(second->reference.at_count == 2 && second->reference.at[0].number == 12);
    check_text(second->reference.at[1].domain, "naula.dev", "web place");
    check_text(second->path, "siblings/library/siblings/runtime", "path");
    CHECK(file.dependencies[0].path == NULL);
    CHECK(file.org == NULL);
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(file.access, "readers")) == 1);
    naula_repo_file_release(&file);
}

static void the_fork_fixture_states_its_own_id(void) {
    naula_repo_file file;
    naula_refusal refusal;
    if (parse_fixture("valid-fork", &file, &refusal) != NAULA_OK) {
        check_failures++;
        return;
    }
    check_text(file.id, "git:3ac5a2bb587e0f1d2c3b4a5968778695a4b3c2d1", "fork id");
    CHECK(file.home_count == 4 && file.homes[1].kind == NAULA_HOME_PROVIDER && file.homes[2].kind == NAULA_HOME_WEB &&
          file.homes[3].kind == NAULA_HOME_URL);
    CHECK(file.metadata.present == NAULA_METADATA_TOPICS && file.metadata.topic_count == 0);
    naula_repo_file_release(&file);
}

static void the_org_fixture_reads_its_declaration(void) {
    naula_repo_file file;
    naula_refusal refusal;
    if (parse_fixture("valid-org", &file, &refusal) != NAULA_OK) {
        check_failures++;
        return;
    }
    naula_org_declaration *org = file.org;
    check_text(org->name, "spisor", "org name");
    CHECK(org->parent != NULL && org->parent->at_count == 1 && org->parent->at[0].number == 1000000001u);
    check_text(org->rules, "RULES.md", "rules");
    CHECK(org->project_count == 2);
    check_text(org->project_names[1], "platform", "second project");
    check_text(org->project_descriptions[0], "What any spisor application uses.", "first project");
    CHECK(org->suborg_count == 1 && org->hold_count == 0);
    check_text(org->suborgs[0].name, "forebay", "suborg name");
    check_text(org->suborgs[0].rules, "forebay/CLAUDE.md", "suborg rules");
    CHECK(org->suborgs[0].parent == NULL && org->suborgs[0].account_count == 1);
    naula_repo_file_release(&file);
}

static void the_org_fixture_reads_its_naming(void) {
    naula_repo_file file;
    naula_refusal refusal;
    if (parse_fixture("valid-org", &file, &refusal) != NAULA_OK) {
        check_failures++;
        return;
    }
    const naula_naming *naming = naula_org_naming(file.org);
    CHECK(naming != NULL && naming->lowercase_words == 1 && naming->unique == 1 && naming->role_count == 2);
    if (naming != NULL && naming->role_count == 2 && naming->abbreviation_count == 2 && naming->application_count == 2) {
        check_text(naming->role_topics[1], "reference", "a role's topic");
        check_text(naming->role_words[1], "stub", "a role's word");
        check_text(naming->abbreviations[1], "ctl", "an abbreviation");
        check_text(naming->retired_prefixes[0], "core-", "a retired prefix");
        check_text(naming->applications[1], "forebay", "an application part");
    } else {
        check_failures++;
    }
    const naula_naming *below = naula_org_naming(&file.org->suborgs[0]);
    CHECK(below != NULL && below->stated == (NAULA_NAMING_UNIQUE | NAULA_NAMING_RETIRED) && below->unique == 0 &&
          below->retired_count == 0);
    naula_org_declaration small = *file.org;
    small.size = (uint32_t)(offsetof(naula_org_declaration, hold_count) + sizeof small.hold_count);
    CHECK(naula_org_naming(&small) == NULL);
    naula_repo_file_release(&file);
}

static void the_org_fixture_reads_its_adoption_and_incoming(void) {
    naula_repo_file file;
    naula_refusal refusal;
    if (parse_fixture("valid-org", &file, &refusal) != NAULA_OK) {
        check_failures++;
        return;
    }
    CHECK(naula_org_adoption_required(file.org) == 1);
    CHECK(naula_org_adoption_required(&file.org->suborgs[0]) == 0);
    CHECK(naula_org_repo_names_are_products(file.org) == 1);
    CHECK(naula_org_repo_names_are_products(&file.org->suborgs[0]) == 0);
    size_t count = 0;
    char *const *incoming = naula_org_incoming(file.org, &count);
    CHECK(count == 1);
    if (count == 1) {
        check_text(incoming[0], "git:149922759dd0000000000000000000000000000a", "an incoming id");
    }
    size_t account_count = 0;
    const naula_home *accounts = naula_org_incoming_accounts(file.org, &account_count);
    CHECK(account_count == 1);
    if (account_count == 1) {
        check_text(accounts[0].account, "personal", "an incoming account");
    }
    naula_org_declaration small = *file.org;
    small.size = (uint32_t)(offsetof(naula_org_declaration, naming) + sizeof small.naming);
    CHECK(naula_org_adoption_required(&small) == 0);
    CHECK(naula_org_repo_names_are_products(&small) == 0);
    CHECK(naula_org_incoming(&small, &count) == NULL && count == 0);
    CHECK(naula_org_incoming_accounts(&small, &count) == NULL && count == 0);
    naula_repo_file_release(&file);
}

#define ORG_FILE_WITH(members)                                                                                        \
    "{\"format\":4,\"name\":\"organization\",\"importName\":\"organization\",\"homes\":[{\"provider\":\"github\","      \
    "\"account\":\"x\"}],\"org\":{\"name\":\"x\",\"accounts\":[{\"provider\":\"github\",\"account\":\"x\"}]" members "}}"

static void an_org_states_its_visibility_and_resources(void) {
    naula_repo_file file;
    naula_refusal refusal;
    CHECK(parse_text(ORG_FILE_WITH(",\"visibility\":\"public\",\"resources\":[\"workflows\",\"kit\"]"), &file,
                     &refusal) == NAULA_OK);
    CHECK(naula_org_visibility(file.org) == NAULA_ORG_VISIBILITY_PUBLIC);
    CHECK(naula_org_is_resource(file.org, "workflows") && naula_org_is_resource(file.org, "kit"));
    CHECK(!naula_org_is_resource(file.org, "naula"));
    char *text = NULL;
    size_t length = 0;
    CHECK(naula_repo_file_write(&file, &text, &length) == NAULA_OK);
    CHECK(text != NULL && strstr(text, "\"visibility\": \"public\"") != NULL &&
          strstr(text, "\"resources\": [") != NULL && strstr(text, "\"workflows\"") != NULL);
    naula_org_declaration small = *file.org;
    small.size = (uint32_t)(offsetof(naula_org_declaration, incoming_account_count) + sizeof small.incoming_account_count);
    size_t count = 0;
    CHECK(naula_org_visibility(&small) == NAULA_ORG_VISIBILITY_UNSTATED);
    CHECK(naula_org_resources(&small, &count) == NULL && count == 0);
    naula_memory_release(text);
    naula_repo_file_release(&file);
    CHECK(parse_text(ORG_FILE_WITH(""), &file, &refusal) == NAULA_OK);
    CHECK(naula_org_visibility(file.org) == NAULA_ORG_VISIBILITY_UNSTATED);
    CHECK(naula_org_resources(file.org, &count) == NULL && count == 0);
    naula_repo_file_release(&file);
    CHECK(parse_text(ORG_FILE_WITH(",\"visibility\":\"internal\""), &file, &refusal) == NAULA_REFUSED);
    CHECK(parse_text(ORG_FILE_WITH(",\"resources\":[]"), &file, &refusal) == NAULA_REFUSED);
    CHECK(parse_text(ORG_FILE_WITH(",\"resources\":[\"kit\",\"kit\"]"), &file, &refusal) == NAULA_REFUSED);
    CHECK(parse_text(ORG_FILE_WITH(",\"resources\":[\"a/b\"]"), &file, &refusal) == NAULA_REFUSED);
}

static void the_top_org_fixture_holds_orgs(void) {
    naula_repo_file file;
    naula_refusal refusal;
    if (parse_fixture("valid-top-org", &file, &refusal) != NAULA_OK) {
        check_failures++;
        return;
    }
    CHECK(file.org->parent == NULL && file.org->account_count == 2 && file.org->hold_count == 2);
    check_text(file.org->hold[1].url, "https://github.com/weivel/records", "hold by url");
    naula_repo_file_release(&file);
}

static void the_member_of_fixture_confirms_an_org(void) {
    naula_repo_file file;
    naula_refusal refusal;
    if (parse_fixture("valid-member-of", &file, &refusal) != NAULA_OK) {
        check_failures++;
        return;
    }
    CHECK(file.org == NULL && file.member_of != NULL);
    if (file.member_of != NULL) {
        check_text(file.member_of->id, "git:5a0c1e2f3b4d5e6f708192a3b4c5d6e7f8091a2b", "memberOf id");
        CHECK(file.member_of->at_count == 1 && file.member_of->at[0].number == 1000000000u);
    }
    naula_repo_file_release(&file);
}

static void a_local_repo_needs_no_home(void) {
    naula_repo_file file;
    naula_refusal refusal;
    if (parse_fixture("valid-local", &file, &refusal) != NAULA_OK) {
        check_failures++;
        return;
    }
    check_text(file.id, "local:scratch", "local id");
    CHECK(file.home_count == 0 && file.homes == NULL);
    naula_repo_file_release(&file);
}

static void org_without_rules_parses_with_rules_null(void) {
    naula_repo_file file;
    naula_refusal refusal;
    if (parse_fixture("org-without-rules", &file, &refusal) != NAULA_OK) {
        check_failures++;
        return;
    }
    CHECK(file.org != NULL && file.org->rules == NULL);
    check_text(file.org->name, "pinaxis", "org name");
    naula_repo_file_release(&file);
}

static void url_dependency_parses_with_url_set(void) {
    naula_repo_file file;
    naula_refusal refusal;
    if (parse_fixture("url-dependency", &file, &refusal) != NAULA_OK) {
        check_failures++;
        return;
    }
    CHECK(file.dependency_count == 1 && file.dependencies[0].reference.id == NULL &&
          file.dependencies[0].reference.at_count == 0);
    check_text(file.dependencies[0].reference.url, "https://github.com/intisy/workflows", "dependency url");
    check_text(file.dependencies[0].path, ".workflows", "a path outside siblings");
    naula_repo_file_release(&file);
}

static void expect_refused(naula_status status, const naula_repo_file *file, const naula_refusal *refusal,
                           const char *member, const char *label) {
    if (status != NAULA_REFUSED) {
        fprintf(stderr, "%s: expected a refusal, got status %d\n", label, (int)status);
        check_failures++;
        return;
    }
    check_text(refusal->code, "repo-file-invalid", label);
    if (strstr(refusal->detail, member) == NULL) {
        fprintf(stderr, "%s: the detail \"%s\" does not name %s\n", label, refusal->detail, member);
        check_failures++;
    }
    CHECK(refusal->fix != NULL && refusal->fix[0] != '\0');
    CHECK(file->name == NULL && file->homes == NULL && file->dependencies == NULL && file->org == NULL &&
          file->member_of == NULL);
}

static void refused_fixtures_name_the_member(void) {
    static const struct {
        const char *fixture;
        const char *member;
    } cases[] = {{"forge-id", "dependencies[0].id"},
                 {"string-home", "homes[0]"},
                 {"place-present", "\"place\""},
                 {"claims-present", "\"claims\""},
                 {"member-of-beside-members", "org: \"name\""},
                 {"member-of-local", "org.memberOf.id"}};
    for (size_t index = 0; index < sizeof cases / sizeof cases[0]; index++) {
        naula_repo_file file;
        naula_refusal refusal;
        file_bytes read = read_fixture(cases[index].fixture);
        start(&file, &refusal);
        naula_status status = naula_repo_file_parse(read.bytes, read.length, &file, &refusal);
        expect_refused(status, &file, &refusal, cases[index].member, cases[index].fixture);
        free(read.bytes);
    }
}

#define PLACE(number) "{ \"url\": \"https://github.com/x/r" number "\", \"number\": \"github:" number "\" }"
#define FILE_HEAD "{ \"format\": 4, \"name\": \"a\", \"importName\": \"a\", "
#define GITHUB_HOME "\"homes\": [ { \"provider\": \"github\", \"account\": \"intisy\" } ]"
#define HEX40 "32866ac44fbf250f2509e42687d61db489e9da8e"
#define GIT_ID "\"git:" HEX40 "\""

static void expect_text_refused(const char *text, const char *member, const char *label) {
    naula_repo_file file;
    naula_refusal refusal;
    naula_status status = parse_text(text, &file, &refusal);
    expect_refused(status, &file, &refusal, member, label);
    if (status == NAULA_OK) {
        naula_repo_file_release(&file);
    }
}

static void members_out_of_shape_are_refused(void) {
    expect_text_refused(FILE_HEAD GITHUB_HOME ", \"name\": \"b\" }", "\"name\"", "a member written twice");
    expect_text_refused(FILE_HEAD GITHUB_HOME ", \"hosts\": [ \"github:intisy\" ] }", "\"hosts\"", "hosts");
    expect_text_refused(FILE_HEAD "\"homes\": [] }", "homes", "an empty homes");
    expect_text_refused(FILE_HEAD GITHUB_HOME ", \"id\": \"local:a\" }", "homes", "homes beside a local id");
    expect_text_refused(FILE_HEAD GITHUB_HOME ", \"id\": \"git:" HEX40 "/plugin\" }", "id", "a repo id with a segment");
    expect_text_refused("{ \"format\": 4, \"importName\": \"a\", " GITHUB_HOME " }", "name", "no name");
    expect_text_refused("{ \"format\": 4, \"name\": \"a/b\", \"importName\": \"a\", " GITHUB_HOME " }", "name",
                        "a name with a slash");
    expect_text_refused("{ \"format\": 4, \"name\": \"a\", \"importName\": \"A\", " GITHUB_HOME " }", "importName",
                        "an uppercase importName");
    expect_text_refused(FILE_HEAD GITHUB_HOME ", \"topics\": [ \"Tools\" ] }", "topics[0]", "an uppercase topic");
    expect_text_refused(FILE_HEAD GITHUB_HOME ", \"topics\": [ \"git\", \"tools\", \"git\" ] }", "topics[2]",
                        "a repeated topic");
    expect_text_refused(FILE_HEAD GITHUB_HOME ", \"settings\": { \"pages\": true } }", "settings", "a settings member");
    expect_text_refused(FILE_HEAD GITHUB_HOME ", \"registries\": { \"pypi\": \"x\" } }", "registries",
                        "a registry naula does not know");
    expect_text_refused(FILE_HEAD GITHUB_HOME ", \"registries\": { \"npm\": \"@alpha\" } }", "registries.npm",
                        "an npm scope with its at sign");
    expect_text_refused(FILE_HEAD GITHUB_HOME ", \"org\": { \"name\": \"x\", \"registries\": { \"npm\": \"@x\" } } }",
                        "registries.npm", "an org's npm scope with its at sign");
    naula_repo_file file;
    naula_refusal refusal;
    if (parse_text(FILE_HEAD GITHUB_HOME ", \"registries\": { \"npm\": \"@alpha\" } }", &file, &refusal) ==
        NAULA_REFUSED) {
        CHECK(refusal.fix != NULL && strstr(refusal.fix, "without its at sign") != NULL);
    } else {
        naula_repo_file_release(&file);
    }
}

static void dependencies_out_of_shape_are_refused(void) {
    expect_text_refused(FILE_HEAD GITHUB_HOME ", \"dependencies\": [ { \"id\": " GIT_ID
                                              ", \"commit\": \"" HEX40 "\" } ] }",
                        "dependencies[0].at", "a git id with no at");
    expect_text_refused(FILE_HEAD GITHUB_HOME ", \"dependencies\": [ { \"id\": \"local:b\", \"at\": [ " PLACE("1") " ], "
                                              "\"commit\": \"" HEX40 "\" } ] }",
                        "dependencies[0].at", "a local id with an at");
    expect_text_refused(FILE_HEAD GITHUB_HOME ", \"dependencies\": [ { \"id\": " GIT_ID ", \"url\": "
                                              "\"https://github.com/a/b\", \"at\": [ " PLACE("1") " ], "
                                              "\"commit\": \"" HEX40 "\" } ] }",
                        "dependencies[0]", "an id beside a url");
    expect_text_refused(FILE_HEAD GITHUB_HOME ", \"dependencies\": [ { \"id\": " GIT_ID ", \"at\": [ " PLACE("x") " ], "
                                              "\"commit\": \"" HEX40 "\" } ] }",
                        "dependencies[0].at[0]", "a place with no number");
    expect_text_refused(FILE_HEAD GITHUB_HOME ", \"dependencies\": [ { \"id\": " GIT_ID ", \"at\": [ " PLACE("1") " ], "
                                              "\"commit\": \"0D62D7FD7AC5127A0AD5613BD9FA3643ACB3CB39\" } ] }",
                        "dependencies[0].commit", "an uppercase commit");
    expect_text_refused(FILE_HEAD GITHUB_HOME ", \"dependencies\": [ { \"id\": " GIT_ID ", \"at\": [ " PLACE("1") " ], "
                                              "\"commit\": \"" HEX40 "\", \"path\": "
                                              "\"siblings/../../b\" } ] }",
                        "dependencies[0].path", "a path out of the repo");
    expect_text_refused(FILE_HEAD GITHUB_HOME ", \"dependencies\": [ { \"id\": " GIT_ID ", \"at\": [ " PLACE("1") " ], "
                                              "\"commit\": \"" HEX40 "\", \"path\": \"/b\" } ] }",
                        "dependencies[0].path", "an absolute path");
}

#define ORG_HEAD FILE_HEAD GITHUB_HOME ", \"org\": { \"name\": \"o\", "
#define PARENT "\"parent\": { \"id\": " GIT_ID ", \"at\": [ " PLACE("1") " ] }"

static void org_declarations_out_of_shape_are_refused(void) {
    expect_text_refused(ORG_HEAD PARENT ", \"hold\": [ { \"id\": " GIT_ID ", \"at\": [ " PLACE("1") " ] } ] } }",
                        "org.hold", "hold beside a parent");
    expect_text_refused(ORG_HEAD "\"suborgs\": { \"f\": { " PARENT " } } } }", "org.suborgs.f", "a suborg's parent");
    expect_text_refused(ORG_HEAD "\"accounts\": [ { \"provider\": \"web\", \"domain\": \"naula.dev\" } ] } }",
                        "org.accounts[0]", "a web account");
    expect_text_refused(ORG_HEAD "\"projects\": { \"p\": \"two\\nlines\" } } }", "org.projects.p",
                        "a project on two lines");
    expect_text_refused(FILE_HEAD GITHUB_HOME ", \"org\": { \"rules\": \"RULES.md\" } }", "org.name", "an org with no name");
}

static void parse_never_answers_not_found(void) {
    naula_repo_file file;
    naula_refusal refusal;
    CHECK(parse_text("", &file, &refusal) == NAULA_MALFORMED);
    check_text(refusal.code, "repo-file-not-json", "empty bytes");
    CHECK(parse_text("{ \"format\": 4,", &file, &refusal) == NAULA_MALFORMED);
    CHECK(parse_text("[]", &file, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "repo-file-invalid", "an array");
    CHECK(parse_text("{ \"format\": 1, \"importName\": \"a\" }", &file, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "repo-file-format-one", "format 1");
    CHECK(parse_text("{ \"format\": 5 }", &file, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "repo-file-format", "format 5");
    CHECK(parse_text("{ \"name\": \"a\" }", &file, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "repo-file-format", "no format");
}

static void a_file_struct_smaller_than_its_first_shape_is_refused(void) {
    naula_repo_file file;
    naula_refusal refusal;
    start(&file, &refusal);
    file.size = 8;
    const char *text = FILE_HEAD GITHUB_HOME " }";
    CHECK(naula_repo_file_parse((const uint8_t *)text, strlen(text), &file, &refusal) == NAULA_REFUSED);
    CHECK(file.name == NULL);
}

static void expect_bytes_malformed(const char *bytes, size_t length, const char *label) {
    naula_repo_file file;
    naula_refusal refusal;
    start(&file, &refusal);
    naula_status status = naula_repo_file_parse((const uint8_t *)bytes, length, &file, &refusal);
    if (status != NAULA_MALFORMED || strcmp(refusal.code, "repo-file-not-json") != 0) {
        fprintf(stderr, "%s: expected repo-file-not-json, got status %d (%s)\n", label, (int)status, refusal.code);
        check_failures++;
    }
    if (status == NAULA_OK) {
        naula_repo_file_release(&file);
    }
}

static void bytes_not_held_to_json_are_malformed(void) {
    const char *trailing = FILE_HEAD GITHUB_HOME " } trailing";
    expect_bytes_malformed(trailing, strlen(trailing), "trailing text");
    const char *second = FILE_HEAD GITHUB_HOME " } { }";
    expect_bytes_malformed(second, strlen(second), "a second value");
    const char *latin1 = "{ \"format\": 4, \"name\": \"a\xe9\", \"importName\": \"a\", " GITHUB_HOME " }";
    expect_bytes_malformed(latin1, strlen(latin1), "a Latin-1 byte");
    const char *escaped_nul = "{ \"format\": 4, \"name\": \"a\\u0000b\", \"importName\": \"a\", " GITHUB_HOME " }";
    expect_bytes_malformed(escaped_nul, strlen(escaped_nul), "an escaped NUL");
    const char raw_nul[] = "{ \"format\": 4, \"name\": \"a\0b\", \"importName\": \"a\" }";
    expect_bytes_malformed(raw_nul, sizeof raw_nul - 1, "a raw NUL");
}

#define DEPENDENCY_WITH_PATH(path)                                                                                    \
    FILE_HEAD GITHUB_HOME ", \"dependencies\": [ { \"id\": " GIT_ID ", \"at\": [ " PLACE("1") " ], "                     \
                          "\"commit\": \"" HEX40 "\", \"path\": \"" path "\" } ] }"

static void expect_text_accepted(const char *text, const char *label) {
    naula_repo_file file;
    naula_refusal refusal;
    if (parse_text(text, &file, &refusal) != NAULA_OK) {
        fprintf(stderr, "%s: refused: %s\n", label, refusal.detail);
        check_failures++;
        return;
    }
    naula_repo_file_release(&file);
}

static void paths_git_or_windows_cannot_hold_are_refused(void) {
    expect_text_refused(DEPENDENCY_WITH_PATH(".git"), "dependencies[0].path", "a .git segment");
    expect_text_refused(DEPENDENCY_WITH_PATH("siblings/.GIT/b"), "dependencies[0].path", "a .GIT segment");
    expect_text_refused(DEPENDENCY_WITH_PATH("siblings/b."), "dependencies[0].path", "a trailing dot");
    expect_text_refused(DEPENDENCY_WITH_PATH("siblings/con"), "dependencies[0].path", "con");
    expect_text_refused(DEPENDENCY_WITH_PATH("siblings/CON.txt"), "dependencies[0].path", "CON with an extension");
    expect_text_refused(DEPENDENCY_WITH_PATH("nul"), "dependencies[0].path", "nul");
    expect_text_refused(DEPENDENCY_WITH_PATH("aux.tar.gz"), "dependencies[0].path", "aux with two extensions");
    expect_text_refused(DEPENDENCY_WITH_PATH("siblings/prn"), "dependencies[0].path", "prn");
    expect_text_refused(DEPENDENCY_WITH_PATH("siblings/com1"), "dependencies[0].path", "com1");
    expect_text_refused(DEPENDENCY_WITH_PATH("siblings/LPT9.log"), "dependencies[0].path", "lpt9 with an extension");
    expect_text_refused(ORG_HEAD "\"rules\": \".Git/RULES.md\" } }", "org.rules", "rules under .git");
    expect_text_refused("{ \"format\": 4, \"name\": \"CON\", \"importName\": \"a\", " GITHUB_HOME " }", "name",
                        "a device name as the repo's name");
    expect_text_refused("{ \"format\": 4, \"name\": \"naula.\", \"importName\": \"a\", " GITHUB_HOME " }", "name",
                        "a name with a trailing dot");
    expect_text_accepted(DEPENDENCY_WITH_PATH("siblings/console"), "console");
    expect_text_accepted(DEPENDENCY_WITH_PATH("siblings/com10/.github/lpt"), "com10, .github and lpt");
}

static void a_number_that_is_not_finite_is_refused_in_access(void) {
    expect_text_refused(FILE_HEAD GITHUB_HOME ", \"access\": { \"limit\": [ 1, -1e999 ] } }", "access",
                        "an infinite number");
}

static void a_home_written_twice_over_is_refused(void) {
    expect_text_refused(FILE_HEAD "\"homes\": [ { \"provider\": \"github\", \"account\": \"a\", \"account\": \"b\" } ] }",
                        "homes[0]", "an account written twice");
    expect_text_refused(ORG_HEAD "\"accounts\": [ { \"provider\": \"github\", \"provider\": \"gitea\", \"account\": "
                                 "\"a\" } ] } }",
                        "org.accounts[0]", "a provider written twice");
}

static void a_local_parent_or_hold_is_refused(void) {
    expect_text_refused(ORG_HEAD "\"parent\": { \"id\": \"local:docs\" } } }", "org.parent.id", "a local parent");
    expect_text_refused(ORG_HEAD "\"hold\": [ { \"id\": \"local:docs\" } ] } }", "org.hold[0].id", "a local hold");
    expect_text_accepted(ORG_HEAD "\"parent\": { \"url\": \"https://github.com/intisy/docs\" } } }", "a url parent");
}

static void a_parent_or_hold_naming_a_part_of_a_repo_is_refused(void) {
    expect_text_refused(ORG_HEAD "\"parent\": { \"id\": \"git:" HEX40 "/docs\", \"at\": [ " PLACE("1") " ] } } }",
                        "org.parent.id", "a parent with a segment");
    expect_text_refused(ORG_HEAD "\"hold\": [ { \"id\": \"git:" HEX40 "/docs\", \"at\": [ " PLACE("1") " ] } ] } }",
                        "org.hold[0].id", "a hold with a segment");
    expect_text_accepted(ORG_HEAD "\"parent\": { \"id\": \"git:" HEX40 "\", \"at\": [ " PLACE("1") " ] } } }",
                         "a whole-repo parent");
}

static void references_by_url_or_local_id(void) {
    expect_text_refused(FILE_HEAD GITHUB_HOME ", \"dependencies\": [ { \"url\": \"https://github.com/a/b\", \"at\": [ "
                                              "\"github:1\" ], \"commit\": \"" HEX40 "\" } ] }",
                        "dependencies[0].at", "a url with an at");
    naula_repo_file file;
    naula_refusal refusal;
    const char *local = FILE_HEAD GITHUB_HOME ", \"dependencies\": [ { \"id\": \"local:b\", "
                                              "\"commit\": \"" HEX40 "\" } ] }";
    if (parse_text(local, &file, &refusal) != NAULA_OK) {
        fprintf(stderr, "a local dependency: refused: %s\n", refusal.detail);
        check_failures++;
        return;
    }
    check_text(file.dependencies[0].reference.id, "local:b", "local dependency id");
    CHECK(file.dependencies[0].reference.at_count == 0);
    naula_repo_file_release(&file);
}

static void a_url_out_of_shape_is_named_by_its_member_alone(void) {
    naula_repo_file file;
    naula_refusal refusal;
    const char *text = FILE_HEAD GITHUB_HOME ", \"dependencies\": [ { \"url\": \"http://github.com/a/b\", "
                                             "\"commit\": \"" HEX40 "\" } ] }";
    CHECK(parse_text(text, &file, &refusal) == NAULA_REFUSED);
    CHECK(strstr(refusal.detail, "dependencies[0].url: is not a plain https or ssh git address") != NULL);
    CHECK(strstr(refusal.detail, "github.com") == NULL && refusal.fix != NULL);
}

static void write_refuses_a_struct_smaller_than_its_first_shape(void) {
    naula_repo_file file;
    naula_refusal refusal;
    if (parse_fixture("valid", &file, &refusal) != NAULA_OK) {
        check_failures++;
        return;
    }
    uint32_t size = file.size;
    file.size = 8;
    char *json = NULL;
    size_t length = 0;
    CHECK(naula_repo_file_write(&file, &json, &length) == NAULA_REFUSED && json == NULL);
    file.size = size;
    naula_repo_file_release(&file);
}

static int same_text(const char *left, const char *right) {
    return (left == NULL && right == NULL) || (left != NULL && right != NULL && strcmp(left, right) == 0);
}

static int same_home(const naula_home *left, const naula_home *right) {
    return left->kind == right->kind && same_text(left->provider, right->provider) &&
           same_text(left->host, right->host) && same_text(left->account, right->account) &&
           same_text(left->domain, right->domain) && same_text(left->url, right->url);
}

static int same_homes(const naula_home *left, const naula_home *right, size_t count) {
    for (size_t index = 0; index < count; index++) {
        if (!same_home(&left[index], &right[index])) {
            return 0;
        }
    }
    return 1;
}

static int same_place(const naula_place *left, const naula_place *right) {
    return left->kind == right->kind && left->number == right->number && same_text(left->provider, right->provider) &&
           same_text(left->host, right->host) && same_text(left->domain, right->domain) &&
           same_text(left->url, right->url);
}

static int same_reference(const naula_reference *left, const naula_reference *right) {
    if (!same_text(left->id, right->id) || !same_text(left->url, right->url) || left->at_count != right->at_count) {
        return 0;
    }
    for (size_t index = 0; index < left->at_count; index++) {
        if (!same_place(&left->at[index], &right->at[index])) {
            return 0;
        }
    }
    return 1;
}

static int same_texts(char *const *left, char *const *right, size_t count) {
    for (size_t index = 0; index < count; index++) {
        if (!same_text(left[index], right[index])) {
            return 0;
        }
    }
    return 1;
}

static int same_org_parent(const naula_org_declaration *left, const naula_org_declaration *right) {
    if (left->parent == NULL || right->parent == NULL) {
        return left->parent == right->parent;
    }
    return same_reference(left->parent, right->parent);
}

static int same_placements(const naula_org_declaration *left, const naula_org_declaration *right) {
    size_t left_count = 0;
    size_t right_count = 0;
    const naula_placement *left_placements = naula_org_placements(left, &left_count);
    const naula_placement *right_placements = naula_org_placements(right, &right_count);
    for (size_t index = 0; left_count == right_count && index < left_count; index++) {
        if (left_placements[index].account_stated != right_placements[index].account_stated ||
            left_placements[index].in_parent != right_placements[index].in_parent ||
            left_placements[index].rename != right_placements[index].rename) {
            return 0;
        }
    }
    size_t left_members = 0;
    size_t right_members = 0;
    char *const *left_ids = naula_org_members(left, &left_members);
    char *const *right_ids = naula_org_members(right, &right_members);
    if (left_members != right_members || !same_texts(left_ids, right_ids, left_members)) {
        return 0;
    }
    size_t left_standards = 0;
    size_t right_standards = 0;
    const naula_reference *left_repos = naula_org_standards(left, &left_standards);
    const naula_reference *right_repos = naula_org_standards(right, &right_standards);
    for (size_t index = 0; left_standards == right_standards && index < left_standards; index++) {
        if (!same_reference(&left_repos[index], &right_repos[index])) {
            return 0;
        }
    }
    const naula_reference *left_rules = naula_org_rules_repo(left);
    const naula_reference *right_rules = naula_org_rules_repo(right);
    return left_count == right_count && left_standards == right_standards &&
           same_text(naula_org_registry_npm(left), naula_org_registry_npm(right)) &&
           same_text(naula_org_registry_maven(left), naula_org_registry_maven(right)) &&
           ((left_rules == NULL && right_rules == NULL) ||
            (left_rules != NULL && right_rules != NULL && same_reference(left_rules, right_rules)));
}

static int same_org(const naula_org_declaration *left, const naula_org_declaration *right) {
    if (left == NULL || right == NULL) {
        return left == right;
    }
    if (!same_placements(left, right)) {
        return 0;
    }
    if (!same_text(left->name, right->name) || !same_org_parent(left, right) ||
        left->account_count != right->account_count || !same_homes(left->accounts, right->accounts, left->account_count) ||
        !same_text(left->rules, right->rules) || left->project_count != right->project_count ||
        !same_texts(left->project_names, right->project_names, left->project_count) ||
        !same_texts(left->project_descriptions, right->project_descriptions, left->project_count) ||
        left->suborg_count != right->suborg_count || left->hold_count != right->hold_count) {
        return 0;
    }
    for (size_t index = 0; index < left->suborg_count; index++) {
        if (!same_org(&left->suborgs[index], &right->suborgs[index])) {
            return 0;
        }
    }
    for (size_t index = 0; index < left->hold_count; index++) {
        if (!same_reference(&left->hold[index], &right->hold[index])) {
            return 0;
        }
    }
    return 1;
}

static int same_member_of(const naula_reference *left, const naula_reference *right) {
    if (left == NULL || right == NULL) {
        return left == right;
    }
    return same_reference(left, right);
}

static int same_nested(const naula_dependency *left, const naula_dependency *right) {
    size_t left_count = 0;
    size_t right_count = 0;
    char *const *left_names = naula_dependency_nested(left, &left_count);
    char *const *right_names = naula_dependency_nested(right, &right_count);
    int same = left_count == right_count;
    for (size_t index = 0; same && index < left_count; index++) {
        same = same_text(left_names[index], right_names[index]);
    }
    return same;
}

static int same_dependency(const naula_dependency *left, const naula_dependency *right) {
    return same_reference(&left->reference, &right->reference) && same_text(left->commit, right->commit) &&
           same_text(left->path, right->path) &&
           same_text(naula_dependency_pinned(left), naula_dependency_pinned(right)) && same_nested(left, right);
}

static int same_standards(const naula_repo_file *left, const naula_repo_file *right) {
    size_t left_count = 0;
    size_t right_count = 0;
    const naula_owned_standard *left_standards = naula_repo_file_standards(left, &left_count);
    const naula_owned_standard *right_standards = naula_repo_file_standards(right, &right_count);
    for (size_t index = 0; left_count == right_count && index < left_count; index++) {
        const naula_owned_standard *one = &left_standards[index];
        const naula_owned_standard *other = &right_standards[index];
        if (!same_text(one->name, other->name) || one->version != other->version || one->oldest != other->oldest ||
            one->required != other->required || !same_text(one->retired, other->retired)) {
            return 0;
        }
    }
    return left_count == right_count;
}

static int same_implemented(const naula_implementation *left, const naula_implementation *right) {
    for (size_t index = 0; left->standard_count == right->standard_count && index < left->standard_count; index++) {
        const naula_implemented_standard *one = &left->standards[index];
        const naula_implemented_standard *other = &right->standards[index];
        if (!same_text(one->name, other->name) || one->version != other->version ||
            !same_text(one->pinned, other->pinned) || !same_text(one->waived, other->waived)) {
            return 0;
        }
    }
    return left->standard_count == right->standard_count;
}

static int same_implementations(const naula_repo_file *left, const naula_repo_file *right) {
    size_t left_count = 0;
    size_t right_count = 0;
    const naula_implementation *left_entries = naula_repo_file_implementations(left, &left_count);
    const naula_implementation *right_entries = naula_repo_file_implementations(right, &right_count);
    if (left_count != right_count) {
        return 0;
    }
    for (size_t index = 0; index < left_count; index++) {
        if (!same_reference(&left_entries[index].reference, &right_entries[index].reference) ||
            !same_implemented(&left_entries[index], &right_entries[index])) {
            return 0;
        }
    }
    return 1;
}

static int same_json(const cJSON *left, const cJSON *right) {
    if (left == NULL || right == NULL) {
        return left == right;
    }
    return cJSON_Compare(left, right, 1);
}

static int same_metadata(const naula_metadata *left, const naula_metadata *right) {
    return left->present == right->present && same_text(left->description, right->description) &&
           left->topic_count == right->topic_count && same_texts(left->topics, right->topics, left->topic_count) &&
           same_text(left->homepage, right->homepage) && same_json(left->settings, right->settings);
}

static int same_file(const naula_repo_file *left, const naula_repo_file *right) {
    if (!same_text(left->name, right->name) || !same_text(left->import_name, right->import_name) ||
        left->home_count != right->home_count || !same_homes(left->homes, right->homes, left->home_count) ||
        !same_text(left->id, right->id) || !same_metadata(&left->metadata, &right->metadata) ||
        !same_text(left->registry_npm, right->registry_npm) || !same_text(left->registry_maven, right->registry_maven) ||
        left->dependency_count != right->dependency_count || !same_org(left->org, right->org) ||
        !same_member_of(left->member_of, right->member_of) || !same_json(left->access, right->access) ||
        !same_standards(left, right) || !same_implementations(left, right)) {
        return 0;
    }
    for (size_t index = 0; index < left->dependency_count; index++) {
        if (!same_dependency(&left->dependencies[index], &right->dependencies[index])) {
            return 0;
        }
    }
    return 1;
}

static void write_then_parse_is_identity(void) {
    for (size_t index = 0; index < VALID_FIXTURE_COUNT; index++) {
        naula_repo_file first;
        naula_repo_file second;
        naula_refusal refusal;
        if (parse_fixture(VALID_FIXTURES[index], &first, &refusal) != NAULA_OK) {
            check_failures++;
            continue;
        }
        char *json = NULL;
        size_t length = 0;
        CHECK(naula_repo_file_write(&first, &json, &length) == NAULA_OK);
        start(&second, &refusal);
        if (json != NULL && naula_repo_file_parse((const uint8_t *)json, length, &second, &refusal) == NAULA_OK) {
            if (!same_file(&first, &second)) {
                fprintf(stderr, "%s: the written file reads back differently\n", VALID_FIXTURES[index]);
                check_failures++;
            }
            naula_repo_file_release(&second);
        } else {
            fprintf(stderr, "%s: the written file does not parse: %s\n", VALID_FIXTURES[index], refusal.detail);
            check_failures++;
        }
        naula_memory_release(json);
        naula_repo_file_release(&first);
    }
}

static void write_is_byte_stable(void) {
    for (size_t index = 0; index < VALID_FIXTURE_COUNT; index++) {
        file_bytes fixture = read_fixture(VALID_FIXTURES[index]);
        naula_repo_file file;
        naula_refusal refusal;
        start(&file, &refusal);
        if (naula_repo_file_parse(fixture.bytes, fixture.length, &file, &refusal) != NAULA_OK) {
            check_failures++;
            free(fixture.bytes);
            continue;
        }
        char *json = NULL;
        size_t length = 0;
        CHECK(naula_repo_file_write(&file, &json, &length) == NAULA_OK);
        if (json == NULL || length != fixture.length || memcmp(json, fixture.bytes, length) != 0) {
            fprintf(stderr, "%s: writing what was read changed bytes:\n%s\n", VALID_FIXTURES[index],
                    json == NULL ? "(nothing)" : json);
            check_failures++;
        }
        CHECK(json == NULL || json[length] == '\0');
        naula_memory_release(json);
        naula_repo_file_release(&file);
        free(fixture.bytes);
    }
}

static void format_one_reads_paths_and_github_ids(void) {
    file_bytes read = read_path(NAULA_REPO_FILE_FORMAT_ONE);
    naula_repo_file file;
    naula_refusal refusal;
    start(&file, &refusal);
    if (naula_repo_file_parse_format_one(read.bytes, read.length, &file, &refusal) != NAULA_OK) {
        fprintf(stderr, "format one: %s: %s\n", refusal.code, refusal.detail);
        check_failures++;
        free(read.bytes);
        return;
    }
    CHECK(file.format == 1 && file.name == NULL);
    check_text(file.import_name, "claude-code-proxy", "format one importName");
    CHECK(file.metadata.topic_count == 9 && (file.metadata.present & NAULA_METADATA_DESCRIPTION) != 0);
    CHECK(file.dependency_count == 13);
    size_t with_path = 0;
    for (size_t index = 0; index < file.dependency_count; index++) {
        naula_reference *reference = &file.dependencies[index].reference;
        CHECK(reference->id != NULL && strncmp(reference->id, "github:", 7) == 0);
        CHECK(reference->at_count == 1 && reference->at[0].kind == NAULA_HOME_PROVIDER);
        check_text(reference->at[0].provider, "github", "format one place");
        with_path += file.dependencies[index].path != NULL;
    }
    CHECK(with_path == 13);
    check_text(file.dependencies[0].path, "siblings/typescript", "an importName becomes the default path");
    check_text(file.dependencies[0].reference.id, "github:1427561829", "first id");
    CHECK(file.dependencies[0].reference.at[0].number == 1427561829u);
    check_text(file.dependencies[3].path, "siblings/typescript/siblings/conformance", "fourth path");
    check_text(file.dependencies[12].commit, "56c4a516ff1efb3ff2802f1122a14c52eb7458cf", "last commit");
    char *json = NULL;
    size_t length = 0;
    CHECK(naula_repo_file_write(&file, &json, &length) == NAULA_REFUSED && json == NULL);
    naula_repo_file_release(&file);
    free(read.bytes);
}

static void format_one_keeps_hosts_and_projects(void) {
    const char *text = "{ \"format\": 1, \"importName\": \"docs\", \"place\": \"docs\", \"hosts\": [ \"github:spisor\", "
                       "\"gitea@git.example.com:spisor\" ], \"claims\": [ \"github:forebay\" ], \"projects\": { "
                       "\"shared\": \"What any application uses.\" }, \"dependencies\": [ { \"id\": "
                       "\"github:12/runtime\", \"importName\": \"runtime\", \"commit\": \"" HEX40 "\" } ] }";
    naula_repo_file file;
    naula_refusal refusal;
    start(&file, &refusal);
    if (naula_repo_file_parse_format_one((const uint8_t *)text, strlen(text), &file, &refusal) != NAULA_OK) {
        fprintf(stderr, "format one: %s\n", refusal.detail);
        check_failures++;
        return;
    }
    CHECK(file.home_count == 2 && file.homes[1].kind == NAULA_HOME_PROVIDER);
    check_text(file.homes[1].host, "git.example.com", "format one home host");
    check_text(file.homes[0].account, "spisor", "format one home account");
    CHECK(file.org != NULL && file.org->name == NULL && file.org->project_count == 1);
    check_text(file.org->project_names[0], "shared", "format one project");
    check_text(file.dependencies[0].reference.id, "github:12/runtime", "format one id with a segment");
    CHECK(file.dependencies[0].reference.at[0].number == 12);
    naula_repo_file_release(&file);
    const char *two = "{ \"format\": 4, \"importName\": \"a\" }";
    start(&file, &refusal);
    CHECK(naula_repo_file_parse_format_one((const uint8_t *)two, strlen(two), &file, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "repo-file-format", "format 2 read as format 1");
}

static void format_one_reads_a_forge_id_from_the_left(void) {
    const char *text = "{ \"format\": 1, \"importName\": \"a\", \"dependencies\": [ { \"id\": "
                       "\"github:12/plugins/a:b\", \"importName\": \"b\", \"commit\": \"" HEX40 "\" } ] }";
    naula_repo_file file;
    naula_refusal refusal;
    start(&file, &refusal);
    if (naula_repo_file_parse_format_one((const uint8_t *)text, strlen(text), &file, &refusal) != NAULA_OK) {
        fprintf(stderr, "a segment holding a colon: %s\n", refusal.detail);
        check_failures++;
        return;
    }
    check_text(file.dependencies[0].reference.id, "github:12/plugins/a:b", "the id kept verbatim");
    CHECK(file.dependencies[0].reference.at_count == 1 && file.dependencies[0].reference.at[0].number == 12);
    naula_repo_file_release(&file);
}

static void write_fails_cleanly_at_every_allocation(const naula_repo_file *file, const char *label) {
    char *json = NULL;
    size_t length = 0;
    naula_memory_fail_at(0);
    CHECK(naula_repo_file_write(file, &json, &length) == NAULA_OK);
    uint64_t attempts = naula_memory_attempts();
    naula_memory_release(json);
    for (uint64_t attempt = 1; attempt <= attempts; attempt++) {
        json = NULL;
        naula_memory_fail_at(attempt);
        naula_status status = naula_repo_file_write(file, &json, &length);
        naula_memory_fail_at(0);
        if (status != NAULA_OUT_OF_MEMORY || json != NULL) {
            fprintf(stderr, "%s: failing write allocation %llu answered %d\n", label, (unsigned long long)attempt,
                    (int)status);
            check_failures++;
            naula_memory_release(json);
        }
    }
}

static void parse_fails_cleanly_at_every_allocation(const file_bytes *fixture, const char *label) {
    naula_repo_file file;
    naula_refusal refusal;
    start(&file, &refusal);
    naula_memory_fail_at(0);
    CHECK(naula_repo_file_parse(fixture->bytes, fixture->length, &file, &refusal) == NAULA_OK);
    uint64_t attempts = naula_memory_attempts();
    write_fails_cleanly_at_every_allocation(&file, label);
    naula_repo_file_release(&file);
    for (uint64_t attempt = 1; attempt <= attempts; attempt++) {
        start(&file, &refusal);
        naula_memory_fail_at(attempt);
        naula_status status = naula_repo_file_parse(fixture->bytes, fixture->length, &file, &refusal);
        naula_memory_fail_at(0);
        if (status != NAULA_OUT_OF_MEMORY || file.name != NULL || file.homes != NULL || file.org != NULL) {
            fprintf(stderr, "%s: failing allocation %llu answered %d\n", label, (unsigned long long)attempt, (int)status);
            check_failures++;
        }
    }
}

static void out_of_memory_is_answered_at_every_allocation(void) {
    for (size_t index = 0; index < VALID_FIXTURE_COUNT; index++) {
        file_bytes fixture = read_fixture(VALID_FIXTURES[index]);
        parse_fails_cleanly_at_every_allocation(&fixture, VALID_FIXTURES[index]);
        free(fixture.bytes);
    }
}

#define MEMBER_OF_HEAD FILE_HEAD GITHUB_HOME ", \"org\": { \"memberOf\": "

static void a_member_of_out_of_shape_is_refused(void) {
    expect_text_refused(MEMBER_OF_HEAD "{ \"id\": \"git:" HEX40 "/docs\", \"at\": [ " PLACE("1") " ] } } }",
                        "org.memberOf.id", "a memberOf with a segment");
    expect_text_refused(MEMBER_OF_HEAD "{ \"id\": " GIT_ID " } } }", "org.memberOf.at", "a memberOf with no at");
    expect_text_refused(MEMBER_OF_HEAD "\"git:" HEX40 "\" } }", "org.memberOf", "a memberOf that is text");
    expect_text_refused(MEMBER_OF_HEAD "{ \"id\": " GIT_ID ", \"at\": [ " PLACE("1") " ] }, \"accounts\": [] } }",
                        "org: \"accounts\"", "a memberOf beside accounts");
    expect_text_accepted(MEMBER_OF_HEAD "{ \"url\": \"https://github.com/intisy/docs\" } } }", "a memberOf by url");
}

static void write_refuses_a_declaration_beside_a_member_of(void) {
    naula_repo_file declared;
    naula_repo_file member;
    naula_refusal refusal;
    if (parse_fixture("valid-org", &declared, &refusal) != NAULA_OK) {
        check_failures++;
        return;
    }
    if (parse_fixture("valid-member-of", &member, &refusal) != NAULA_OK) {
        check_failures++;
        naula_repo_file_release(&declared);
        return;
    }
    declared.member_of = member.member_of;
    char *json = NULL;
    size_t length = 0;
    CHECK(naula_repo_file_write(&declared, &json, &length) == NAULA_REFUSED && json == NULL);
    declared.member_of = NULL;
    naula_repo_file_release(&member);
    naula_repo_file_release(&declared);
}


static void repo_file_without_homes_parses(void) {
    naula_repo_file file;
    naula_refusal refusal;
    if (parse_fixture("derived-homes", &file, &refusal) != NAULA_OK) {
        check_failures++;
        return;
    }
    CHECK(file.home_count == 0 && file.homes == NULL && file.id == NULL);
    check_text(file.name, "library", "the name");
    naula_repo_file_release(&file);
}

static void import_name_defaults_to_name(void) {
    naula_repo_file file;
    naula_refusal refusal;
    if (parse_fixture("derived-import-name", &file, &refusal) != NAULA_OK) {
        check_failures++;
        return;
    }
    CHECK(file.import_name == NULL);
    check_text(naula_repo_file_import_name(&file), "claude-code-proxy", "the defaulted import name");
    file.import_name = "old-proxy";
    check_text(naula_repo_file_import_name(&file), "old-proxy", "a stated import name");
    file.import_name = NULL;
    naula_repo_file_release(&file);
}

static void dependency_import_name_is_refused(void) {
    const char *text = "{\"format\":4,\"name\":\"a\",\"dependencies\":[{\"id\":\"git:" HEX40 "\",\"at\":[" PLACE("1") "],"
                       "\"importName\":\"b\",\"commit\":\"" HEX40 "\"}]}";
    naula_repo_file file;
    naula_refusal refusal;
    CHECK(parse_text(text, &file, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "repo-file-invalid", "the code");
    CHECK(strstr(refusal.detail, "dependencies[0].importName") != NULL);
    CHECK(refusal.fix != NULL && strstr(refusal.fix, "at commit") != NULL);
    naula_dependency *dependency = NULL;
    CHECK(parse_fixture("dependency-without-import-name", &file, &refusal) == NAULA_OK);
    dependency = file.dependency_count == 2 ? &file.dependencies[0] : NULL;
    CHECK(dependency != NULL && dependency->path == NULL);
    naula_repo_file_release(&file);
}

static void expect_account(const naula_org_declaration *org, size_t index, const char *account, int stated,
                           const char *label) {
    size_t count = 0;
    const naula_placement *placements = naula_org_placements(org, &count);
    CHECK(index < org->account_count && count == org->account_count);
    if (index < org->account_count && index < count) {
        check_text(org->accounts[index].account, account, label);
        CHECK(placements[index].account_stated == stated && placements[index].account_index == index);
        CHECK(placements[index].in_parent == 0 && placements[index].rename == 0);
    }
}

static void account_defaults_to_the_org_name(void) {
    naula_repo_file file;
    naula_refusal refusal;
    if (parse_fixture("org-account-defaulted", &file, &refusal) != NAULA_OK) {
        check_failures++;
        return;
    }
    expect_account(file.org, 0, "intisy", 0, "a defaulted account");
    expect_account(file.org, 1, "intisy-archive", 1, "a second account, stated");
    expect_account(file.org, 2, "intisy", 0, "a defaulted account on another host");
    check_text(file.org->accounts[2].host, "codeberg.org", "its host");
    naula_repo_file_release(&file);
    const char *text = "{\"format\":4,\"name\":\"a\",\"org\":{\"name\":\"x\",\"accounts\":[{\"account\":\"x\"}]}}";
    CHECK(parse_text(text, &file, &refusal) == NAULA_REFUSED);
    text = "{\"format\":4,\"name\":\"a\",\"org\":{\"name\":\"x\",\"accounts\":[{\"provider\":\"web\",\"domain\":\"x.dev\"}]}}";
    CHECK(parse_text(text, &file, &refusal) == NAULA_REFUSED);
}

static void a_placement_states_how_a_change_of_its_account_moves_the_repos(void) {
    naula_repo_file file;
    naula_refusal refusal;
    const char *text = "{\"format\":4,\"name\":\"a\",\"org\":{\"name\":\"x\",\"accounts\":[{\"provider\":\"github\","
                       "\"rename\":\"transfer\"},{\"provider\":\"gitea\",\"host\":\"codeberg.org\",\"rename\":"
                       "\"account\"},{\"provider\":\"forgejo\",\"host\":\"git.example\"}]}}";
    CHECK(parse_text(text, &file, &refusal) == NAULA_OK);
    size_t count = 0;
    const naula_placement *placements = naula_org_placements(file.org, &count);
    CHECK(count == 3);
    if (count == 3) {
        CHECK(placements[0].rename == NAULA_PLACEMENT_RENAME_TRANSFER);
        CHECK(placements[1].rename == NAULA_PLACEMENT_RENAME_ACCOUNT);
        CHECK(placements[2].rename == NAULA_PLACEMENT_RENAME_DEFAULT);
    }
    char *written = NULL;
    size_t length = 0;
    CHECK(naula_repo_file_write(&file, &written, &length) == NAULA_OK);
    CHECK(written != NULL && strstr(written, "\"rename\": \"transfer\"") != NULL &&
          strstr(written, "\"rename\": \"account\"") != NULL);
    naula_memory_release(written);
    naula_repo_file_release(&file);
    text = "{\"format\":4,\"name\":\"a\",\"org\":{\"name\":\"x\",\"accounts\":[{\"provider\":\"github\",\"rename\":"
           "\"move\"}]}}";
    CHECK(parse_text(text, &file, &refusal) == NAULA_REFUSED);
    CHECK(strstr(refusal.detail, "rename") != NULL);
}

static void suborg_account_defaults_to_its_key(void) {
    naula_repo_file file;
    naula_refusal refusal;
    if (parse_fixture("org-account-defaulted", &file, &refusal) != NAULA_OK) {
        check_failures++;
        return;
    }
    CHECK(file.org->suborg_count == 2);
    if (file.org->suborg_count == 2) {
        expect_account(&file.org->suborgs[0], 0, "intisy-compose", 1, "a forced spelling");
        expect_account(&file.org->suborgs[1], 0, "forebay", 0, "the sub-org's key");
    }
    naula_repo_file_release(&file);
}

static void expect_home(const naula_home *home, const char *provider, const char *host, const char *account,
                        const char *label) {
    CHECK(home->kind == NAULA_HOME_PROVIDER && home->domain == NULL && home->url == NULL);
    check_text(home->provider, provider, label);
    CHECK((home->host == NULL) == (host == NULL));
    if (host != NULL && home->host != NULL) {
        check_text(home->host, host, label);
    }
    check_text(home->account, account, label);
}

static void homes_derive_from_the_org_placements_in_order(void) {
    naula_repo_file file;
    naula_refusal refusal;
    if (parse_fixture("org-account-defaulted", &file, &refusal) != NAULA_OK) {
        check_failures++;
        return;
    }
    const naula_org_declaration *levels[] = {file.org};
    naula_org_chain chain = {sizeof chain, levels, 1};
    naula_home *homes = NULL;
    size_t count = 0;
    CHECK(naula_homes_derive(&chain, "library", &homes, &count, &refusal) == NAULA_OK);
    CHECK(count == 2);
    if (count == 2) {
        expect_home(&homes[0], "github", NULL, "intisy", "the first placement");
        expect_home(&homes[1], "forgejo", "codeberg.org", "intisy", "the next provider's placement");
        CHECK(naula_homes_equal(homes, count, homes, count));
        naula_home swapped[2] = {homes[1], homes[0]};
        CHECK(naula_homes_equal(swapped, 2, homes, count));
        CHECK(!naula_homes_equal(homes, 1, homes, count));
        naula_home twice[2] = {homes[0], homes[0]};
        CHECK(!naula_homes_equal(twice, 2, homes, count));
    }
    naula_homes_release(homes, count);
    const naula_org_declaration *suborg[] = {&file.org->suborgs[1], file.org};
    chain.levels = suborg;
    chain.level_count = 2;
    CHECK(naula_homes_derive(&chain, "proxy", &homes, &count, &refusal) == NAULA_OK && count == 1);
    if (count == 1) {
        expect_home(&homes[0], "github", NULL, "forebay", "a sub-org's own placement");
    }
    naula_homes_release(homes, count);
    chain.level_count = 0;
    CHECK(naula_homes_derive(&chain, "proxy", &homes, &count, &refusal) == NAULA_REFUSED && count == 0);
    check_text(refusal.code, "homes-underivable", "no org");
    naula_repo_file_release(&file);
}

static void registries_inherit_from_the_org_chain(void) {
    naula_repo_file declaring;
    naula_repo_file member;
    naula_refusal refusal;
    if (parse_fixture("org-registries", &declaring, &refusal) != NAULA_OK) {
        check_failures++;
        return;
    }
    check_text(naula_org_registry_npm(declaring.org), "spisor", "the org's npm scope");
    check_text(naula_org_registry_maven(declaring.org), "com.spisor", "the org's maven group");
    const naula_org_declaration *levels[] = {&declaring.org->suborgs[0], declaring.org};
    naula_org_chain chain = {sizeof chain, levels, 2};
    const char *npm = NULL;
    const char *maven = NULL;
    CHECK(parse_fixture("derived-homes", &member, &refusal) == NAULA_OK);
    naula_registries_inherit(&member, &chain, &npm, &maven);
    check_text(npm, "forebay", "the nearest level's scope");
    check_text(maven, "com.spisor", "the group from the level above");
    member.registry_maven = "com.example";
    naula_registries_inherit(&member, &chain, &npm, &maven);
    check_text(maven, "com.example", "the repo's own group first");
    member.registry_maven = NULL;
    chain.level_count = 0;
    naula_registries_inherit(&member, &chain, &npm, &maven);
    CHECK(npm == NULL && maven == NULL);
    naula_repo_file_release(&member);
    naula_repo_file_release(&declaring);
}

static void rules_name_a_file_in_another_repo(void) {
    naula_repo_file file;
    naula_refusal refusal;
    if (parse_fixture("rules-in-another-repo", &file, &refusal) != NAULA_OK) {
        check_failures++;
        return;
    }
    check_text(file.org->rules, "RULES.md", "the path");
    const naula_reference *repo = naula_org_rules_repo(file.org);
    CHECK(repo != NULL && repo->at_count == 1);
    check_text(repo == NULL ? NULL : repo->id, "git:8cd1eb2f40e5c0c2a4e3a1f0b6d7c8e9f0a1b2c3", "the repo");
    check_text(file.org->suborgs[0].rules, "forebay/CLAUDE.md", "the sub-org's path");
    CHECK(naula_org_rules_repo(&file.org->suborgs[0]) != NULL);
    naula_repo_file_release(&file);
    const char *text = "{\"format\":4,\"name\":\"a\",\"org\":{\"name\":\"x\",\"rules\":{\"path\":\"RULES.md\"}}}";
    CHECK(parse_text(text, &file, &refusal) == NAULA_REFUSED);
    text = "{\"format\":4,\"name\":\"a\",\"org\":{\"name\":\"x\",\"rules\":{\"repo\":{\"id\":\"local:x\"},\"path\":\"R\"}}}";
    CHECK(parse_text(text, &file, &refusal) == NAULA_REFUSED);
}

static void a_defaulted_import_name_must_be_import_shaped(void) {
    naula_repo_file file;
    naula_refusal refusal;
    CHECK(parse_text("{\"format\":4,\"name\":\"Foo_Bar\"}", &file, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "repo-file-invalid", "the code");
    CHECK(strstr(refusal.detail, "name") != NULL && strstr(refusal.detail, "Foo_Bar") != NULL);
    CHECK(refusal.fix != NULL && strstr(refusal.fix, "\"importName\"") != NULL);
    CHECK(parse_text("{\"format\":4,\"name\":\"Foo_Bar\",\"importName\":\"foo-bar\"}", &file, &refusal) == NAULA_OK);
    naula_repo_file_release(&file);
    CHECK(parse_text("{\"format\":4,\"name\":\"api.http\"}", &file, &refusal) == NAULA_OK);
    naula_repo_file_release(&file);
}

static void accounts_compare_ignoring_case(void) {
    naula_home lower = {sizeof lower, NAULA_HOME_PROVIDER, "github", NULL, "alpha", NULL, NULL};
    naula_home upper = {sizeof upper, NAULA_HOME_PROVIDER, "github", NULL, "Alpha", NULL, NULL};
    naula_home other = {sizeof other, NAULA_HOME_PROVIDER, "gitea", NULL, "alpha", NULL, NULL};
    naula_home hosted = {sizeof hosted, NAULA_HOME_PROVIDER, "github", "GitHub.example", "alpha", NULL, NULL};
    naula_home hosted_lower = {sizeof hosted_lower, NAULA_HOME_PROVIDER, "github", "github.example", "ALPHA", NULL, NULL};
    CHECK(naula_home_same_account(&lower, &upper));
    CHECK(!naula_home_same_account(&lower, &other));
    CHECK(naula_home_same_account(&hosted, &hosted_lower));
    CHECK(!naula_home_same_account(&lower, &hosted));
    CHECK(naula_homes_equal(&lower, 1, &upper, 1));
}

static void the_versions_fixture_reads_standards_implements_and_pinned(void) {
    naula_repo_file file;
    naula_refusal refusal;
    if (parse_fixture("versions", &file, &refusal) != NAULA_OK) {
        check_failures++;
        return;
    }
    size_t count = 0;
    const naula_implementation *implementations = naula_repo_file_implementations(&file, &count);
    CHECK(count == 2 && implementations != NULL);
    if (count == 2 && implementations != NULL) {
        check_text(implementations[0].reference.id, "git:dd92836cca7c292258635112ecfe1acb7b4f6ecd", "standards' id");
        CHECK(implementations[0].reference.at_count == 1 && implementations[0].reference.at[0].number == 1222336612);
        CHECK(implementations[0].standard_count == 3 && implementations[1].standard_count == 1);
    }
    CHECK(file.dependency_count == 1);
    check_text(file.dependency_count == 1 ? naula_dependency_pinned(&file.dependencies[0]) : NULL, "ORG-11",
               "pinned dependency");
    naula_repo_file_release(&file);
    naula_repo_file valid;
    if (parse_fixture("valid", &valid, &refusal) == NAULA_OK) {
        CHECK(naula_repo_file_standards(&valid, &count) == NULL && count == 0);
        CHECK(naula_repo_file_implementations(&valid, &count) == NULL && count == 0);
        CHECK(naula_dependency_pinned(&valid.dependencies[0]) == NULL);
        naula_repo_file_release(&valid);
    }
}

#define NAMED_HEAD "{ \"format\": 4, \"name\": \"a\", \"importName\": \"a\", " GITHUB_HOME
#define OWNED(name, extra) "{ \"name\": \"" name "\", \"version\": 2, \"oldest\": 1" extra " }"
#define STANDARDS(entries) NAMED_HEAD ", \"standards\": [ " entries " ] }"
#define ITEM(name, extra) "{ \"name\": \"" name "\"" extra " }"
#define ENTRY(id, items) "{ \"id\": " id ", \"at\": [ " PLACE("1") " ], \"standards\": [ " items " ] }"
#define IMPLEMENTS(entries) NAMED_HEAD ", \"implements\": [ " entries " ] }"
#define OTHER_ID "\"git:4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f\""

static void a_file_reads_named_standards(void) {
    naula_repo_file file;
    naula_refusal refusal;
    if (parse_text(STANDARDS(OWNED("docs", ", \"required\": true") ", " OWNED("builds", ", \"retired\": \"S-160\"")),
                   &file, &refusal) != NAULA_OK) {
        fprintf(stderr, "named standards: %s\n", refusal.detail);
        check_failures++;
        return;
    }
    size_t count = 0;
    const naula_owned_standard *standards = naula_repo_file_standards(&file, &count);
    CHECK(file.format == 4 && count == 2 && standards != NULL);
    if (count == 2 && standards != NULL) {
        check_text(standards[0].name, "docs", "first standard");
        CHECK(standards[0].version == 2 && standards[0].oldest == 1 && standards[0].required == 1);
        CHECK(standards[0].retired == NULL);
        check_text(standards[1].name, "builds", "second standard");
        CHECK(standards[1].required == 0);
        check_text(standards[1].retired, "S-160", "retired standard");
    }
    naula_repo_file_release(&file);
}

static void a_implements_nests_names_under_one_id(void) {
    naula_repo_file file;
    naula_refusal refusal;
    const char *text = IMPLEMENTS(ENTRY(GIT_ID, ITEM("docs", ", \"version\": 1") ", "
                                                ITEM("versions", ", \"version\": 3, \"pinned\": \"ORG-11\"")));
    if (parse_text(text, &file, &refusal) != NAULA_OK) {
        fprintf(stderr, "nested implements: %s\n", refusal.detail);
        check_failures++;
        return;
    }
    size_t count = 0;
    const naula_implementation *entries = naula_repo_file_implementations(&file, &count);
    CHECK(count == 1 && entries != NULL && entries[0].standard_count == 2);
    if (count == 1 && entries != NULL && entries[0].standard_count == 2) {
        check_text(entries[0].reference.id, "git:" HEX40, "the standards' repo");
        CHECK(entries[0].reference.at_count == 1);
        check_text(entries[0].standards[0].name, "docs", "first name");
        CHECK(entries[0].standards[0].version == 1 && entries[0].standards[0].pinned == NULL);
        check_text(entries[0].standards[1].name, "versions", "second name");
        CHECK(entries[0].standards[1].version == 3 && entries[0].standards[1].waived == NULL);
        check_text(entries[0].standards[1].pinned, "ORG-11", "pinned item");
    }
    naula_repo_file_release(&file);
}

static void an_implemented_item_may_be_waived_instead_of_versioned(void) {
    naula_repo_file file;
    naula_refusal refusal;
    if (parse_text(IMPLEMENTS(ENTRY(GIT_ID, ITEM("builds", ", \"waived\": \"client work: follows the client's stack\""))),
                   &file, &refusal) != NAULA_OK) {
        fprintf(stderr, "waived item: %s\n", refusal.detail);
        check_failures++;
    } else {
        size_t count = 0;
        const naula_implementation *entries = naula_repo_file_implementations(&file, &count);
        CHECK(count == 1 && entries[0].standard_count == 1 && entries[0].standards[0].version == 0);
        check_text(entries[0].standards[0].waived, "client work: follows the client's stack", "waiver");
        naula_repo_file_release(&file);
    }
    expect_text_refused(IMPLEMENTS(ENTRY(GIT_ID, ITEM("builds", ", \"version\": 1, \"waived\": \"x\""))),
                        "implements[0].standards[0]", "a waived item with a version");
    expect_text_refused(IMPLEMENTS(ENTRY(GIT_ID, ITEM("builds", ""))), "implements[0].standards[0]",
                        "an item neither versioned nor waived");
    expect_text_refused(IMPLEMENTS(ENTRY(GIT_ID, ITEM("builds", ", \"waived\": \"x\", \"pinned\": \"S-1\""))),
                        "implements[0].standards[0]", "a waived item held by a pin");
    expect_text_refused(IMPLEMENTS(ENTRY(GIT_ID, ITEM("builds", ", \"waived\": \"\""))),
                        "implements[0].standards[0].waived", "an empty waiver");
    expect_text_refused(IMPLEMENTS(ENTRY(GIT_ID, ITEM("builds", ", \"waived\": \"a\\nb\""))),
                        "implements[0].standards[0].waived", "a waiver of two lines");
}

#define TEXT_10 "abcdefghij"
#define TEXT_150 TEXT_10 TEXT_10 TEXT_10 TEXT_10 TEXT_10 TEXT_10 TEXT_10 TEXT_10 TEXT_10 TEXT_10 TEXT_10 TEXT_10 \
    TEXT_10 TEXT_10 TEXT_10
#define WAIVED(text) IMPLEMENTS(ENTRY(GIT_ID, ITEM("builds", ", \"waived\": \"" text "\"")))

static void a_waiver_longer_than_160_is_refused(void) {
    expect_text_accepted(WAIVED(TEXT_150 TEXT_10), "a waiver of 160 characters");
    expect_text_accepted(WAIVED(TEXT_150 "abcdefghi\xc3\xa9"), "a waiver of 160 characters in more bytes");
    expect_text_refused(WAIVED(TEXT_150 TEXT_10 "x"), "implements[0].standards[0].waived", "a waiver of 161");
    expect_text_refused(WAIVED(TEXT_150 TEXT_10 "\xc3\xa9"), "implements[0].standards[0].waived",
                        "a waiver of 161 characters");
}

static void a_duplicate_standard_name_is_refused(void) {
    expect_text_refused(STANDARDS(OWNED("docs", "") ", " OWNED("docs", "")), "standards[1].name",
                        "one name owned twice");
}

static void a_duplicate_implements_id_is_refused(void) {
    expect_text_refused(IMPLEMENTS(ENTRY(GIT_ID, ITEM("docs", ", \"version\": 1")) ", "
                                   ENTRY(GIT_ID, ITEM("builds", ", \"version\": 1"))),
                        "implements[1].id", "one repo of standards named twice");
}

static void a_name_twice_in_one_entry_is_refused(void) {
    expect_text_refused(IMPLEMENTS(ENTRY(GIT_ID, ITEM("docs", ", \"version\": 1") ", " ITEM("docs", ", \"version\": 2"))),
                        "implements[0].standards[1].name", "one name implemented twice in an entry");
    expect_text_accepted(IMPLEMENTS(ENTRY(GIT_ID, ITEM("docs", ", \"version\": 1")) ", "
                                    ENTRY(OTHER_ID, ITEM("docs", ", \"version\": 1"))),
                         "one name in two repos of standards");
}

static void expect_format_refused(const char *text, const char *label) {
    naula_repo_file file;
    naula_refusal refusal;
    naula_status status = parse_past_text(text, &file, &refusal);
    CHECK(status == NAULA_REFUSED);
    if (status == NAULA_OK) {
        naula_repo_file_release(&file);
        fprintf(stderr, "%s: accepted\n", label);
        return;
    }
    check_text(refusal.code, "repo-file-format", label);
    check_text(refusal.fix, "set \"format\" to 3 and write \"standards\" as a list", label);
}

#define FORMAT_TWO_HEAD "{ \"format\": 2, \"name\": \"a\", \"importName\": \"a\", " GITHUB_HOME

static void a_format_two_file_with_standard_is_refused_with_the_move(void) {
    expect_format_refused(FORMAT_TWO_HEAD ", \"standard\": { \"version\": 7, \"oldest\": 6 } }", "format 2 standard");
    expect_format_refused(FORMAT_TWO_HEAD ", \"implements\": [ { \"id\": " GIT_ID ", \"at\": [ \"github:1\" ], "
                                          "\"version\": 1 } ] }",
                          "format 2 implements");
    expect_format_refused(FORMAT_TWO_HEAD ", \"standards\": [ " OWNED("docs", "") " ] }", "format 2 standards");
    expect_format_refused("{ \"format\": 2, \"name\": \"docs\", \"org\": { \"name\": \"x\", \"suborgs\": { \"y\": { "
                          "\"standards\": [ { \"id\": " GIT_ID ", \"at\": [ \"github:1\" ] } ] } } } }",
                          "format 2 standards in a sub-org");
}

static void a_format_two_file_without_standards_still_reads(void) {
    naula_repo_file file;
    naula_refusal refusal;
    if (parse_past_text(FORMAT_TWO_HEAD " }", &file, &refusal) != NAULA_OK) {
        fprintf(stderr, "format 2: %s\n", refusal.detail);
        check_failures++;
        return;
    }
    CHECK(file.format == 2);
    char *json = NULL;
    size_t length = 0;
    CHECK(naula_repo_file_write(&file, &json, &length) == NAULA_OK);
    CHECK(json != NULL && strncmp(json, "{\n  \"format\": 4,\n", 17) == 0);
    naula_memory_release(json);
    naula_repo_file_release(&file);
}

static void an_org_reads_its_required_standards_repos(void) {
    naula_repo_file file;
    naula_refusal refusal;
    if (parse_fixture("valid-org", &file, &refusal) != NAULA_OK) {
        check_failures++;
        return;
    }
    size_t count = 0;
    const naula_reference *repos = naula_org_standards(file.org, &count);
    CHECK(count == 1 && repos != NULL);
    if (count == 1 && repos != NULL) {
        check_text(repos[0].id, "git:dd92836cca7c292258635112ecfe1acb7b4f6ecd", "required standards repo");
        CHECK(repos[0].at_count == 1 && repos[0].at[0].number == 1222336612);
    }
    repos = file.org->suborg_count == 1 ? naula_org_standards(&file.org->suborgs[0], &count) : NULL;
    CHECK(count == 1 && repos != NULL);
    naula_repo_file_release(&file);
    const char *org_head = "{ \"format\": 4, \"name\": \"docs\", \"org\": { \"name\": \"x\", \"standards\": ";
    char text[1024];
    snprintf(text, sizeof text, "%s[] } }", org_head);
    expect_text_refused(text, "org.standards", "an empty list of standards repos");
    snprintf(text, sizeof text, "%s[ { \"id\": %s } ] } }", org_head, GIT_ID);
    expect_text_refused(text, "org.standards[0].at", "a standards repo with no at");
    snprintf(text, sizeof text, "%s[ { \"url\": \"https://github.com/a/b\" } ] } }", org_head);
    expect_text_refused(text, "org.standards[0]", "a standards repo by url");
    snprintf(text, sizeof text, "%s[ { \"id\": %s, \"at\": [ " PLACE("1") " ] }, { \"id\": %s, \"at\": [ " PLACE("2") " ] } ] } }",
             org_head, GIT_ID, GIT_ID);
    expect_text_refused(text, "org.standards[1].id", "one standards repo required twice");
}

static void expect_places_refused(const char *places, const char *label) {
    char text[1024];
    snprintf(text, sizeof text,
             "{ \"format\": 4, \"name\": \"a\", \"dependencies\": [ { \"id\": %s, \"at\": [ %s ], \"commit\": \"%s\" } ] }", GIT_ID,
             places, "56c4a516ff1efb3ff2802f1122a14c52eb7458cf");
    expect_text_refused(text, "dependencies[0].at[1]", label);
}

static void a_place_is_listed_once(void) {
    expect_places_refused("{ \"url\": \"https://h/a\", \"number\": \"github:1\" }, "
                          "{ \"url\": \"https://h/b\", \"number\": \"github:1\" }", "a number twice");
    expect_places_refused("{ \"url\": \"https://h/a\", \"number\": \"github:1\" }, { \"url\": \"https://h/a\" }",
                          "an address twice");
    expect_places_refused("{ \"url\": \"https://h/a\", \"domain\": \"h.dev\" }, "
                          "{ \"url\": \"https://h/b\", \"domain\": \"h.dev\" }", "a domain twice");
}

static void a_file_writes_back_byte_equal(void) {
    file_bytes fixture = read_fixture("versions");
    naula_repo_file file;
    naula_refusal refusal;
    start(&file, &refusal);
    if (naula_repo_file_parse(fixture.bytes, fixture.length, &file, &refusal) != NAULA_OK) {
        fprintf(stderr, "versions: %s\n", refusal.detail);
        check_failures++;
        free(fixture.bytes);
        return;
    }
    char *json = NULL;
    size_t length = 0;
    CHECK(naula_repo_file_write(&file, &json, &length) == NAULA_OK);
    CHECK(json != NULL && length == fixture.length && memcmp(json, fixture.bytes, length) == 0);
    naula_memory_release(json);
    naula_repo_file_release(&file);
    free(fixture.bytes);
}

/** A place it holds has no address, which this format has no form for. */
static void a_rich_format_two_file_is_read_and_never_written(void) {
    file_bytes fixture = read_fixture("format-two-rich");
    naula_repo_file file;
    naula_refusal refusal;
    start(&file, &refusal);
    if (fixture.bytes == NULL ||
        naula_repo_file_parse_past(fixture.bytes, fixture.length, &file, &refusal) != NAULA_OK) {
        fprintf(stderr, "format-two-rich: %s\n", refusal.detail);
        check_failures++;
        free(fixture.bytes);
        return;
    }
    CHECK(file.format == 2 && file.org != NULL && file.dependency_count == 2 && naula_org_naming(file.org) != NULL);
    char *json = NULL;
    size_t length = 0;
    CHECK(naula_repo_file_write(&file, &json, &length) == NAULA_REFUSED && json == NULL);
    naula_repo_file_release(&file);
    free(fixture.bytes);
}

static void expect_write_refused(const naula_repo_file *file, const char *label) {
    char *json = NULL;
    size_t length = 0;
    naula_status status = naula_repo_file_write(file, &json, &length);
    if (status != NAULA_REFUSED || json != NULL) {
        fprintf(stderr, "%s: write answered %d\n", label, (int)status);
        check_failures++;
    }
    naula_memory_release(json);
}

static void write_refuses_standards_the_parser_refuses(void) {
    naula_repo_file file;
    naula_refusal refusal;
    if (parse_fixture("versions", &file, &refusal) != NAULA_OK) {
        check_failures++;
        return;
    }
    naula_implemented_standard *pinned = &file.implementations[0].standards[1];
    char *waiver = pinned->waived;
    pinned->waived = "does not fit";
    expect_write_refused(&file, "an item both waived and pinned");
    pinned->waived = waiver;
    size_t count = file.implementations[1].standard_count;
    file.implementations[1].standard_count = 0;
    expect_write_refused(&file, "an implements entry naming no standard");
    file.implementations[1].standard_count = count;
    naula_repo_file_release(&file);
}

static void owned_and_implemented_standards_out_of_shape_are_refused(void) {
    expect_text_refused(STANDARDS(""), "standards", "an empty standards");
    expect_text_refused(STANDARDS("{ \"name\": \"docs\", \"version\": 6, \"oldest\": 7 }"), "standards[0].oldest",
                        "an oldest above the version");
    expect_text_refused(STANDARDS("{ \"name\": \"docs\", \"version\": 0, \"oldest\": 0 }"), "standards[0].version",
                        "a version below one");
    expect_text_refused(STANDARDS("{ \"name\": \"docs\", \"version\": 1.5, \"oldest\": 1 }"), "standards[0].version",
                        "a version that is no whole number");
    expect_text_refused(STANDARDS("{ \"name\": \"docs\", \"version\": 7 }"), "standards[0].oldest",
                        "a standard without its oldest");
    expect_text_refused(STANDARDS("{ \"version\": 7, \"oldest\": 6 }"), "standards[0].name", "a standard with no name");
    expect_text_refused(STANDARDS(OWNED("Docs", "")), "standards[0].name", "a name out of the import grammar");
    expect_text_refused(STANDARDS(OWNED("docs", ", \"required\": false")), "standards[0].required",
                        "required written false");
    expect_text_refused(STANDARDS(OWNED("docs", ", \"retired\": \"until later\"")), "standards[0].retired",
                        "a retirement naming no task");
    expect_text_refused(NAMED_HEAD ", \"standard\": { \"version\": 7, \"oldest\": 6 } }", "\"standard\"",
                        "the one-object standard in a current file");
    expect_text_refused(IMPLEMENTS(""), "implements", "an empty implements");
    expect_text_refused(IMPLEMENTS(ENTRY(GIT_ID, "")), "implements[0].standards", "an entry naming no standard");
    expect_text_refused(IMPLEMENTS("{ \"id\": " GIT_ID ", \"standards\": [ " ITEM("docs", ", \"version\": 1") " ] }"),
                        "implements[0].at", "an entry with no at");
    expect_text_refused(IMPLEMENTS(ENTRY("\"local:b\"", ITEM("docs", ", \"version\": 1"))), "implements[0].id",
                        "an entry of a local repo");
    expect_text_refused(IMPLEMENTS(ENTRY("\"git:" HEX40 "/kit\"", ITEM("docs", ", \"version\": 1"))),
                        "implements[0].id", "an entry of a part of a repo");
    expect_text_refused(IMPLEMENTS("{ \"id\": " GIT_ID ", \"at\": [ " PLACE("1") " ], \"version\": 1 }"),
                        "implements[0]", "the format 2 entry in a current file");
    expect_text_refused(IMPLEMENTS(ENTRY(GIT_ID, ITEM("docs", ", \"version\": 0"))),
                        "implements[0].standards[0].version", "an item of version zero");
    expect_text_refused(IMPLEMENTS(ENTRY(GIT_ID, ITEM("docs", ", \"version\": 1, \"pinned\": \"until later\""))),
                        "implements[0].standards[0].pinned", "a task id with a space");
    expect_text_refused(NAMED_HEAD ", \"dependencies\": [ { \"id\": " GIT_ID ", \"at\": [ " PLACE("1") " ], "
                                          "\"commit\": \"" HEX40 "\", \"pinned\": true } ] }",
                        "dependencies[0].pinned", "a pinned that is no text");
}

static void expect_past_refused(const char *text, const char *format) {
    naula_repo_file file;
    naula_refusal refusal;
    CHECK(parse_text(text, &file, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "repo-file-format-past", format);
    CHECK(strstr(refusal.detail, format) != NULL && strstr(refusal.fix, "naula update --addresses") != NULL);
}

#define PAST(format) "{ \"format\": " format ", \"name\": \"a\", \"dependencies\": [ { \"id\": " GIT_ID ", \"at\": [ " \
                     "\"github:1\", \"web:naula.dev\" ], \"commit\": \"" HEX40 "\" } ] }"

static void the_old_form_is_read_in_a_past_file_only(void) {
    expect_past_refused("{ \"format\": 2, \"name\": \"a\" }", "format 2");
    expect_past_refused("{ \"format\": 3, \"name\": \"a\" }", "format 3");
    expect_past_refused(PAST("3"), "format 3");
    naula_repo_file file;
    naula_refusal refusal;
    CHECK(parse_past_text(PAST("3"), &file, &refusal) == NAULA_OK);
    if (file.dependency_count == 1) {
        const naula_reference *reference = &file.dependencies[0].reference;
        CHECK(file.format == 3 && reference->at_count == 2 && reference->at[0].number == 1 && reference->at[0].url == NULL);
    }
    naula_repo_file_release(&file);
    expect_text_refused(PAST("4"), "dependencies[0].at[0]", "text in a format 4 file");
    CHECK(parse_past_text(PAST("4"), &file, &refusal) == NAULA_REFUSED);
    CHECK(parse_past_text("{ \"format\": 3, \"name\": \"a\", \"dependencies\": [ { \"id\": " GIT_ID ", \"at\": [ " PLACE("1")
                          " ], \"commit\": \"" HEX40 "\" } ] }", &file, &refusal) == NAULA_REFUSED);
    CHECK(parse_past_text("{ \"format\": 5, \"name\": \"a\" }", &file, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "repo-file-format", "a format of the future");
}

static void a_place_keeps_its_address_beside_its_number(void) {
    naula_repo_file file;
    naula_refusal refusal;
    CHECK(parse_text("{ \"format\": 4, \"name\": \"a\", \"dependencies\": [ { \"id\": " GIT_ID ", \"at\": [ " PLACE("7")
                     ", { \"url\": \"https://naula.dev/a.git\", \"domain\": \"naula.dev\" }, { \"url\": "
                     "\"ssh://git@h/a\" } ], \"commit\": \"" HEX40 "\" } ] }", &file, &refusal) == NAULA_OK);
    if (file.dependency_count != 1 || file.dependencies[0].reference.at_count != 3) {
        check_failures++;
        return;
    }
    const naula_place *at = file.dependencies[0].reference.at;
    CHECK(at[0].kind == NAULA_HOME_PROVIDER && at[1].kind == NAULA_HOME_WEB && at[2].kind == NAULA_HOME_URL);
    check_text(at[0].url, "https://github.com/x/r7", "the address beside a number");
    check_text(at[1].url, "https://naula.dev/a.git", "the address beside a domain");
    char *text = naula_place_text(&at[0]);
    check_text(text, "github:7", "a place is known by its number, so the cache's key stays");
    naula_memory_release(text);
    naula_repo_file_release(&file);
}

int main(void) {
    naula_json_use_allocator();
    every_valid_fixture_parses();
    the_valid_fixture_reads_every_member();
    the_fork_fixture_states_its_own_id();
    the_org_fixture_reads_its_declaration();
    the_org_fixture_reads_its_naming();
    the_org_fixture_reads_its_adoption_and_incoming();
    an_org_states_its_visibility_and_resources();
    the_top_org_fixture_holds_orgs();
    the_member_of_fixture_confirms_an_org();
    a_local_repo_needs_no_home();
    org_without_rules_parses_with_rules_null();
    url_dependency_parses_with_url_set();
    refused_fixtures_name_the_member();
    members_out_of_shape_are_refused();
    dependencies_out_of_shape_are_refused();
    org_declarations_out_of_shape_are_refused();
    parse_never_answers_not_found();
    a_file_struct_smaller_than_its_first_shape_is_refused();
    write_then_parse_is_identity();
    write_is_byte_stable();
    format_one_reads_paths_and_github_ids();
    format_one_keeps_hosts_and_projects();
    bytes_not_held_to_json_are_malformed();
    paths_git_or_windows_cannot_hold_are_refused();
    a_number_that_is_not_finite_is_refused_in_access();
    a_home_written_twice_over_is_refused();
    a_local_parent_or_hold_is_refused();
    a_parent_or_hold_naming_a_part_of_a_repo_is_refused();
    references_by_url_or_local_id();
    a_url_out_of_shape_is_named_by_its_member_alone();
    write_refuses_a_struct_smaller_than_its_first_shape();
    format_one_reads_a_forge_id_from_the_left();
    a_member_of_out_of_shape_is_refused();
    write_refuses_a_declaration_beside_a_member_of();
    repo_file_without_homes_parses();
    import_name_defaults_to_name();
    dependency_import_name_is_refused();
    account_defaults_to_the_org_name();
    a_placement_states_how_a_change_of_its_account_moves_the_repos();
    suborg_account_defaults_to_its_key();
    homes_derive_from_the_org_placements_in_order();
    registries_inherit_from_the_org_chain();
    rules_name_a_file_in_another_repo();
    a_defaulted_import_name_must_be_import_shaped();
    accounts_compare_ignoring_case();
    the_versions_fixture_reads_standards_implements_and_pinned();
    a_file_reads_named_standards();
    a_implements_nests_names_under_one_id();
    an_implemented_item_may_be_waived_instead_of_versioned();
    a_waiver_longer_than_160_is_refused();
    a_duplicate_standard_name_is_refused();
    a_duplicate_implements_id_is_refused();
    a_name_twice_in_one_entry_is_refused();
    a_format_two_file_with_standard_is_refused_with_the_move();
    a_format_two_file_without_standards_still_reads();
    an_org_reads_its_required_standards_repos();
    a_place_is_listed_once();
    a_file_writes_back_byte_equal();
    a_rich_format_two_file_is_read_and_never_written();
    write_refuses_standards_the_parser_refuses();
    owned_and_implemented_standards_out_of_shape_are_refused();
    out_of_memory_is_answered_at_every_allocation();
    the_old_form_is_read_in_a_past_file_only();
    a_place_keeps_its_address_beside_its_number();
    return check_summary("repo_file_test");
}
