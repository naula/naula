#include <stdio.h>
#include <string.h>

#include "check.h"
#include "cli_fixture.h"
#include "naula/json.h"

/**
 * What an address in `at` is believed for: the bytes of a pinned commit from anywhere, and a newer commit only where its
 * provider confirms the number, or a person says yes to that one commit.
 */

#define OWN_ADDRESS "https://forge.invalid/n/201"
#define MIRROR "https://mirror.invalid/lib"
#define OTHER_MIRROR "https://other.invalid/lib.git"
#define ALONE(address) "{\"url\":\"" address "\"}"
#define WITH_NUMBER(address) "{\"url\":\"" address "\",\"number\":\"forge:201\"}"

typedef struct pinned_app {
    char folder[1024];
    char root[65];
    char pin[65];
} pinned_app;

static void serve_at(const char *address, const char *folder) {
    forge_address *entry = &here.addresses[here.address_count++];
    snprintf(entry->address, sizeof entry->address, "%s", address);
    path_in(entry->path, folder);
}

static void write_app(const pinned_app *app, const char *head, const char *at, const char *path) {
    char text[TEXT_SIZE];
    char file[1100];
    snprintf(text, sizeof text,
             "{\"format\":%s,\"name\":\"app\",\"homes\":[{\"provider\":\"forge\",\"account\":\"gamma\"}],\"dependencies\":["
             "{\"id\":\"git:%s\",\"at\":[%s],\"commit\":\"%s\"%s}]}\n",
             head, app->root, at, app->pin, path);
    snprintf(file, sizeof file, "%s/repo.json", app->folder);
    write_text(file, text);
}

/** `lib` of alpha as 201, pinned at its tip by `app` with `at`. */
static void make_app(pinned_app *app, const char *at) {
    char lib[1024];
    char file[TEXT_SIZE];
    app_file(file, "lib", "alpha", NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("lib", files);
    serve(201, "alpha", "lib", "lib", NULL);
    path_in(lib, "lib");
    root_commit(lib, app->root);
    revision(lib, "HEAD", app->pin);
    const char *app_files[] = {"readme.txt", "app\n", NULL};
    make_repo("app", app_files);
    path_in(app->folder, "app");
    write_app(app, "4", at, "");
    git(app->folder, "add", "-A", NULL);
    git(app->folder, "commit", "--quiet", "-m", "pin lib", NULL);
}

static void read_app(const pinned_app *app, char text[TEXT_SIZE]) {
    char file[1100];
    snprintf(file, sizeof file, "%s/repo.json", app->folder);
    read_text(file, text, TEXT_SIZE);
}

static void expect_unchanged(const pinned_app *app, const char *before, const char *label) {
    char after[TEXT_SIZE];
    read_app(app, after);
    check_text(after, before, label);
}

static void expect_checked_out(const pinned_app *app) {
    char path[1100];
    char tip[65];
    snprintf(path, sizeof path, "%s/siblings/lib", app->folder);
    revision(path, "HEAD", tip);
    check_text(tip, app->pin, "the pinned commit is checked out");
}

/** `lib`'s whole history with one commit more on it, as anyone can publish it. */
static void make_takeover(char tip[65]) {
    char evil[1024];
    char lib[1024];
    path_in(lib, "lib");
    path_in(evil, "evil");
    git(NULL, "clone", "--quiet", lib, evil, NULL);
    commit_file("evil", "payload.txt", "not alpha's\n");
    revision(evil, "HEAD", tip);
}

static void a_pin_comes_from_an_address_and_no_host_is_asked(void) {
    start_case();
    pinned_app app;
    char reads[1100];
    char variable[1200];
    make_app(&app, ALONE(MIRROR));
    serve_at(MIRROR, "lib");
    path_in(reads, "reads.txt");
    snprintf(variable, sizeof variable, "NAULA_TEST_FORGE_READS=%s", reads);
    here.environment[0] = variable;
    expect_exit(naula("siblings", "--repo", app.folder, NULL), 0, "a pin at an address alone");
    expect_checked_out(&app);
    CHECK(!exists(reads));
}

static void a_mirror_that_lacks_the_pin_is_passed_over(void) {
    start_case();
    pinned_app app;
    make_app(&app, ALONE(MIRROR) "," WITH_NUMBER(OWN_ADDRESS));
    bare_clone("lib", "mirror.git");
    serve_at(MIRROR, "mirror.git");
    commit_file("lib", "later.txt", "later\n");
    char lib[1024];
    path_in(lib, "lib");
    revision(lib, "HEAD", app.pin);
    write_app(&app, "4", ALONE(MIRROR) "," WITH_NUMBER(OWN_ADDRESS), "");
    expect_exit(naula("siblings", "--repo", app.folder, NULL), 0, "a mirror that lags");
    expect_output("note: " MIRROR " does not hold", 1, "the mirror that lags is named");
    expect_checked_out(&app);
}

static void a_pin_no_address_has_is_refused(void) {
    start_case();
    pinned_app app;
    make_app(&app, ALONE(MIRROR) "," ALONE(OTHER_MIRROR));
    expect_exit(naula("siblings", "--repo", app.folder, NULL), 1, "no address answers");
    expect_output("pin-unserved", 1, "why");
    expect_output("note: " MIRROR " did not answer", 1, "the first address is named");
    expect_output("note: " OTHER_MIRROR " did not answer", 1, "and the second");
}

static void a_pin_of_a_renamed_repo_is_found_by_its_number(void) {
    start_case();
    pinned_app app;
    make_app(&app, WITH_NUMBER("https://forge.invalid/alpha/old"));
    expect_exit(naula("siblings", "--repo", app.folder, NULL), 0, "an address that is gone beside a number");
    expect_checked_out(&app);
}

static void a_new_owner_of_a_deleted_name_is_never_followed(void) {
    start_case();
    pinned_app app;
    char tip[65];
    char before[TEXT_SIZE];
    make_app(&app, WITH_NUMBER(OWN_ADDRESS));
    make_takeover(tip);
    served(201)->gone = 1;
    serve_at(OWN_ADDRESS, "evil");
    read_app(&app, before);
    expect_exit(naula("update", "--repo", app.folder, NULL), 1, "a name someone else holds now");
    expect_output("someone else may hold its name", 1, "what may have happened");
    expect_output("--accept-commit", 0, "no yes is offered");
    expect_unchanged(&app, before, "nothing of the new owner is taken");
    expect_exit(naula("update", "--repo", app.folder, "--accept-commit", tip, NULL), 1, "a yes nobody asked for");
    expect_output("commit-not-offered", 1, "why the yes is refused");
    expect_unchanged(&app, before, "nor with a yes");
    expect_exit(naula("siblings", "--repo", app.folder, NULL), 0, "the pinned commit is still the pinned bytes");
    expect_checked_out(&app);
}

static void two_addresses_that_agree_are_no_proof(void) {
    start_case();
    pinned_app app;
    char tip[65];
    char before[TEXT_SIZE];
    make_app(&app, ALONE(MIRROR) "," ALONE(OTHER_MIRROR));
    make_takeover(tip);
    serve_at(MIRROR, "evil");
    serve_at(OTHER_MIRROR, "evil");
    read_app(&app, before);
    expect_exit(naula("update", "--repo", app.folder, NULL), 1, "two addresses of one attacker");
    expect_output("cannot tell whether its owner is still the same", 1, "agreement is no proof");
    expect_output(tip, 1, "the commit is shown whole");
    expect_unchanged(&app, before, "nothing is taken");
}

static void an_address_without_a_number_waits_for_a_yes(void) {
    start_case();
    pinned_app app;
    char tip[65];
    char lib[1024];
    char text[TEXT_SIZE];
    make_app(&app, ALONE(MIRROR));
    serve_at(MIRROR, "lib");
    expect_exit(naula("update", "--repo", app.folder, NULL), 0, "nothing is newer");
    expect_output("current ", 1, "the pin is the newest");
    commit_file("lib", "later.txt", "later\n");
    path_in(lib, "lib");
    revision(lib, "HEAD", tip);
    expect_exit(naula("update", "--repo", app.folder, NULL), 1, "a newer commit nobody confirms");
    expect_output("--accept-commit", 1, "how to say yes");
    expect_exit(naula("update", "--repo", app.folder, "--accept-commit", tip, NULL), 0, "the person's yes");
    read_app(&app, text);
    expect_text(text, tip, 1, "the accepted commit is pinned");
}

static void a_yes_covers_one_commit_and_no_other(void) {
    start_case();
    pinned_app app;
    char lib[1024];
    char accepted[65];
    char beside[65];
    char before[TEXT_SIZE];
    make_app(&app, ALONE(MIRROR));
    serve_at(MIRROR, "lib");
    path_in(lib, "lib");
    git(lib, "checkout", "--quiet", "--orphan", "aside", NULL);
    commit_file("lib", "aside.txt", "aside\n");
    revision(lib, "HEAD", beside);
    git(lib, "checkout", "--quiet", "main", NULL);
    commit_file("lib", "later.txt", "later\n");
    revision(lib, "HEAD", accepted);
    read_app(&app, before);
    expect_exit(naula("update", "--repo", app.folder, "--accept-commit", beside, NULL), 1, "a commit without the pin");
    expect_output("commit-not-offered", 1, "why");
    expect_unchanged(&app, before, "nothing is taken with another commit's yes");
    char shortened[13];
    snprintf(shortened, sizeof shortened, "%.12s", accepted);
    expect_exit(naula("update", "--repo", app.folder, "--accept-commit", shortened, NULL), 2, "a shortened commit");
    expect_unchanged(&app, before, "a yes names the whole commit");
}

static void a_number_that_answers_another_address_is_followed(void) {
    start_case();
    pinned_app app;
    char text[TEXT_SIZE];
    make_app(&app, WITH_NUMBER("https://forge.invalid/alpha/old"));
    snprintf(served(201)->address, sizeof served(201)->address, "%s", "https://forge.invalid/alpha/lib");
    expect_exit(naula("check", "--repo", app.folder, NULL), 0, "an address that moved");
    expect_output("warning address-moved: dependencies[0]", 1, "check says where it is now");
    expect_exit(naula("update", "--repo", app.folder, NULL), 0, "the number answers another address");
    expect_output("readdress ", 1, "the line says so");
    read_app(&app, text);
    expect_text(text, "https://forge.invalid/alpha/lib", 1, "the new address is written");
    expect_text(text, "https://forge.invalid/alpha/old", 0, "the old one is gone");
    expect_text(text, "\"forge:201\"", 1, "the number stays");
}

static void another_repo_at_the_written_address_is_an_error(void) {
    start_case();
    pinned_app app;
    make_app(&app, WITH_NUMBER("https://forge.invalid/alpha/lib"));
    char tip[65];
    make_takeover(tip);
    snprintf(served(201)->name, sizeof served(201)->name, "%s", "moved");
    snprintf(served(201)->address, sizeof served(201)->address, "%s", "https://forge.invalid/alpha/moved");
    serve(299, "alpha", "lib", "evil", NULL);
    snprintf(served(299)->address, sizeof served(299)->address, "%s", "https://forge.invalid/alpha/lib");
    expect_exit(naula("check", "--repo", app.folder, NULL), 1, "someone else at the written address");
    expect_output("error address-mismatch: dependencies[0]", 1, "check names it");
}

/** `app` served as 301 and cloned, so its own remote tells whether it is public. */
static void clone_app(pinned_app *app) {
    char origin[1024];
    serve(301, "gamma", "app", "app", NULL);
    write_forge();
    forge_url("app", origin);
    path_in(app->folder, "local");
    git(NULL, "clone", "--quiet", origin, app->folder, NULL);
}

static void a_private_repos_address_never_enters_a_public_file(void) {
    start_case();
    pinned_app app;
    char before[TEXT_SIZE];
    make_app(&app, WITH_NUMBER(OWN_ADDRESS));
    served(201)->is_private = 1;
    clone_app(&app);
    expect_exit(naula("check", "--repo", app.folder, NULL), 1, "a private address in a public file");
    expect_output("error private-address: dependencies[0]", 1, "the entry is named");
    expect_output(OWN_ADDRESS, 0, "the address is not");
    commit_file("lib", "later.txt", "later\n");
    read_app(&app, before);
    expect_exit(naula("update", "--repo", app.folder, NULL), 1, "an update of it");
    expect_output("private-address", 1, "a writer refuses too");
    expect_unchanged(&app, before, "nothing is written");
    served(301)->is_private = 1;
    expect_exit(naula("check", "--repo", app.folder, NULL), 0, "a private file may name it");
    expect_output("private-address", 0, "nothing is said then");
}

static void a_public_repo_of_an_unknown_home_is_only_warned(void) {
    start_case();
    pinned_app app;
    make_app(&app, WITH_NUMBER(OWN_ADDRESS));
    served(201)->is_private = 1;
    expect_exit(naula("check", "--repo", app.folder, NULL), 0, "a file whose repo has no remote yet");
    expect_output("warning private-address: dependencies[0]", 1, "the entry is named before it is published");
    expect_output(OWN_ADDRESS, 0, "without its address");
}

static void the_old_form_is_refused_in_a_repos_own_file(void) {
    start_case();
    pinned_app app;
    char before[TEXT_SIZE];
    static const char *const commands[] = {"siblings", "check", "update"};
    make_app(&app, WITH_NUMBER(OWN_ADDRESS));
    write_app(&app, "3", "\"forge:201\"", "");
    read_app(&app, before);
    for (size_t index = 0; index < sizeof commands / sizeof commands[0]; index++) {
        expect_exit(naula(commands[index], "--repo", app.folder, NULL), 1, commands[index]);
        expect_output("repo-file-format-past", 1, commands[index]);
        expect_output("naula update --addresses", 1, "what to run");
    }
    write_app(&app, "4", "\"forge:201\"", "");
    expect_exit(naula("siblings", "--repo", app.folder, NULL), 1, "text in a format 4 at");
    expect_output("dependencies[0].at[0]", 1, "the place is named");
}

static void the_old_form_is_read_in_a_past_commit(void) {
    start_case();
    pinned_app app;
    char lib[1024];
    make_app(&app, WITH_NUMBER(OWN_ADDRESS));
    commit_file("lib", "repo.json",
                "{\"format\":3,\"name\":\"lib\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"}]}\n");
    path_in(lib, "lib");
    revision(lib, "HEAD", app.pin);
    write_app(&app, "4", WITH_NUMBER(OWN_ADDRESS), "");
    expect_exit(naula("siblings", "--repo", app.folder, NULL), 0, "a pin whose own file is of format 3");
    expect_checked_out(&app);
    commit_file("lib", "later.txt", "later\n");
    expect_exit(naula("update", "--repo", app.folder, NULL), 0, "an update from it");
    expect_output("update lib ", 1, "its old file gives the name");
}

static void an_address_that_hides_something_never_reaches_git(void) {
    static const char *const bad[] = {"ext::sh -c touch% secret",         "-uploadpack=secret",
                                      "--upload-pack=secret",             "https://me:secret@host.invalid/a",
                                      "ssh://-oProxyCommand=secret/a",    "https://host.invalid/a\\nsecret",
                                      "https://host.invalid/a%0asecret",  "file:///secret",
                                      "http://host.invalid/secret",       "git@host.invalid:secret",
                                      "https://host.invalid/a?token=secret"};
    start_case();
    pinned_app app;
    make_app(&app, WITH_NUMBER(OWN_ADDRESS));
    for (size_t index = 0; index < sizeof bad / sizeof bad[0]; index++) {
        char at[256];
        snprintf(at, sizeof at, "{\"url\":\"%s\",\"number\":\"forge:201\"}", bad[index]);
        write_app(&app, "4", at, "");
        expect_exit(naula("siblings", "--repo", app.folder, NULL), 1, bad[index]);
        expect_output("dependencies[0].at[0]", 1, bad[index]);
        expect_output("secret", 0, "what may be a login is never printed");
    }
}

static void every_number_is_asked_for_its_address(void) {
    start_case();
    pinned_app app;
    char before[TEXT_SIZE];
    char text[TEXT_SIZE];
    make_app(&app, WITH_NUMBER(OWN_ADDRESS));
    write_app(&app, "3", "\"forge:201\"", "");
    read_app(&app, before);
    expect_exit(naula("update", "--addresses", "--dry-run", "--repo", app.folder, NULL), 0, "a dry run");
    expect_output(OWN_ADDRESS, 1, "the address is shown");
    expect_unchanged(&app, before, "a dry run writes nothing");
    expect_exit(naula("update", "--addresses", "--repo", app.folder, NULL), 0, "the addresses");
    read_app(&app, text);
    expect_text(text, "\"format\": 4", 1, "the file is of format 4");
    expect_text(text, "\"url\": \"" OWN_ADDRESS "\"", 1, "the address");
    expect_text(text, "\"number\": \"forge:201\"", 1, "beside its number");
    expect_text(text, app.pin, 1, "the pin stays");
    expect_exit(naula("siblings", "--repo", app.folder, NULL), 0, "the file is read");
}

static void a_number_that_is_silent_leaves_the_old_form_whole(void) {
    start_case();
    pinned_app app;
    char before[TEXT_SIZE];
    make_app(&app, WITH_NUMBER(OWN_ADDRESS));
    write_app(&app, "3", "\"forge:201\",\"forge:202\"", "");
    read_app(&app, before);
    expect_exit(naula("update", "--addresses", "--repo", app.folder, NULL), 1, "a number nobody answers for");
    expect_output("address-unanswered", 1, "why");
    expect_output("forge:202", 1, "which one");
    expect_unchanged(&app, before, "nothing is written by half");
}

static void addresses_alone_pass_the_check_while_one_serves_the_pin(void) {
    start_case();
    pinned_app app;
    make_app(&app, ALONE(MIRROR));
    serve_at(MIRROR, "lib");
    expect_exit(naula("check", "--repo", app.folder, NULL), 0, "a dependency of an address alone");
    expect_output("note address-unconfirmed: dependencies[0]", 1, "what an address cannot say is said");
    here.address_count = 0;
    expect_exit(naula("check", "--repo", app.folder, NULL), 0, "while its address is silent");
    expect_output("warning pin-unserved: dependencies[0]", 1, "the silence is named");
}

static void a_private_home_is_never_offered(void) {
    start_case();
    pinned_app app;
    char before[TEXT_SIZE];
    make_app(&app, WITH_NUMBER(OWN_ADDRESS));
    commit_file("lib", "repo.json",
                "{\"format\":4,\"name\":\"lib\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"},"
                "{\"provider\":\"forge\",\"account\":\"beta\"}]}\n");
    char lib[1024];
    path_in(lib, "lib");
    revision(lib, "HEAD", app.pin);
    write_app(&app, "4", WITH_NUMBER(OWN_ADDRESS), "");
    bare_clone("lib", "second.git");
    serve(202, "beta", "lib", "second.git", NULL);
    served(202)->is_private = 1;
    read_app(&app, before);
    expect_exit(naula("check", "--repo", app.folder, NULL), 0, "a home that is private");
    expect_output("at-narrow", 0, "it is not asked for");
    expect_exit(naula("update", "--repo", app.folder, NULL), 0, "an update beside it");
    expect_unchanged(&app, before, "it is not written");
    served(202)->is_private = 0;
    expect_exit(naula("update", "--repo", app.folder, NULL), 0, "once it is public");
    expect_output("widen ", 1, "it is written");
}

static void add_and_adopt_write_and_read_the_present_form_only(void) {
    start_case();
    pinned_app app;
    char text[TEXT_SIZE];
    char file[1100];
    make_app(&app, WITH_NUMBER(OWN_ADDRESS));
    snprintf(file, sizeof file, "%s/repo.json", app.folder);
    write_text(file, "{\"format\":4,\"name\":\"app\",\"homes\":[{\"provider\":\"forge\",\"account\":\"gamma\"}]}\n");
    expect_exit(naula("add", "forge:201", "--repo", app.folder, NULL), 0, "a dependency by its number");
    read_app(&app, text);
    expect_text(text, "\"url\": \"" OWN_ADDRESS "\"", 1, "its address is written");
    expect_text(text, "\"number\": \"forge:201\"", 1, "beside its number");
    write_app(&app, "3", "\"forge:201\"", "");
    expect_exit(naula("adopt", "--repo", app.folder, NULL), 1, "adopt of the old form");
    expect_output("naula update --addresses", 1, "what to run in place of it");
}

static const struct {
    const char *name;
    void (*run)(void);
} tests[] = {
    {"a_pin_comes_from_an_address_and_no_host_is_asked", a_pin_comes_from_an_address_and_no_host_is_asked},
    {"a_mirror_that_lacks_the_pin_is_passed_over", a_mirror_that_lacks_the_pin_is_passed_over},
    {"a_pin_no_address_has_is_refused", a_pin_no_address_has_is_refused},
    {"a_pin_of_a_renamed_repo_is_found_by_its_number", a_pin_of_a_renamed_repo_is_found_by_its_number},
    {"a_new_owner_of_a_deleted_name_is_never_followed", a_new_owner_of_a_deleted_name_is_never_followed},
    {"two_addresses_that_agree_are_no_proof", two_addresses_that_agree_are_no_proof},
    {"an_address_without_a_number_waits_for_a_yes", an_address_without_a_number_waits_for_a_yes},
    {"a_yes_covers_one_commit_and_no_other", a_yes_covers_one_commit_and_no_other},
    {"a_number_that_answers_another_address_is_followed", a_number_that_answers_another_address_is_followed},
    {"another_repo_at_the_written_address_is_an_error", another_repo_at_the_written_address_is_an_error},
    {"a_private_repos_address_never_enters_a_public_file", a_private_repos_address_never_enters_a_public_file},
    {"a_public_repo_of_an_unknown_home_is_only_warned", a_public_repo_of_an_unknown_home_is_only_warned},
    {"the_old_form_is_refused_in_a_repos_own_file", the_old_form_is_refused_in_a_repos_own_file},
    {"the_old_form_is_read_in_a_past_commit", the_old_form_is_read_in_a_past_commit},
    {"an_address_that_hides_something_never_reaches_git", an_address_that_hides_something_never_reaches_git},
    {"every_number_is_asked_for_its_address", every_number_is_asked_for_its_address},
    {"a_number_that_is_silent_leaves_the_old_form_whole", a_number_that_is_silent_leaves_the_old_form_whole},
    {"addresses_alone_pass_the_check_while_one_serves_the_pin", addresses_alone_pass_the_check_while_one_serves_the_pin},
    {"a_private_home_is_never_offered", a_private_home_is_never_offered},
    {"add_and_adopt_write_and_read_the_present_form_only", add_and_adopt_write_and_read_the_present_form_only},
};

int main(int count, char **values) {
    naula_json_use_allocator();
    for (size_t index = 0; count == 2 && index < sizeof tests / sizeof tests[0]; index++) {
        if (strcmp(values[1], tests[index].name) == 0) {
            case_number = index;
            tests[index].run();
            naula_run_result_release(&here.last);
            check_failures += fixture_check_failures();
            return check_summary(values[1]);
        }
    }
    fprintf(stderr, "usage: address_test <test name>\n");
    return 2;
}
