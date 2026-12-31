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

#define OTHER_NAME "https://forge.invalid/alpha/old"
#define SECRET_NAME "https://forge.invalid/alpha/secretname"

/** Another repository of the other object format, with a tag named like the pin on a commit of its own. */
static void make_other_format(const char *pin) {
    char folder[1024];
    path_in(folder, "other-format");
    git(NULL, "init", "--quiet", "--object-format=sha256", folder, NULL);
    commit_file("other-format", "payload.txt", "not alpha's\n");
    git(folder, "tag", pin, NULL);
}

static void what_was_checked_is_what_is_checked_out(void) {
    start_case();
    pinned_app app;
    char lib[1024];
    char other[1024];
    char variable[2200];
    make_app(&app, WITH_NUMBER(OWN_ADDRESS));
    write_app(&app, "4", WITH_NUMBER(OWN_ADDRESS), ",\"path\":\"siblings/lib\"");
    make_other_format(app.pin);
    path_in(lib, "lib");
    path_in(other, "other-format");
    snprintf(variable, sizeof variable, "NAULA_TEST_SWAPS_AFTER_FETCH=%s|%s", lib, other);
    here.environment[0] = variable;
    expect_exit(naula("siblings", "--repo", app.folder, NULL), 0, "a server that answers another repo from now on");
    expect_checked_out(&app);
    char path[1100];
    naula_run_result origin;
    snprintf(path, sizeof path, "%s/siblings/lib", app.folder);
    const char *asked[] = {"git", "remote", "get-url", "origin", NULL};
    CHECK(run_in(path, asked, NULL, &origin) && strstr(origin.output, "/lib") != NULL);
    naula_run_result_release(&origin);
}

static void expect_a_strangers_pin_refused(const pinned_app *app, const char *label) {
    char before[TEXT_SIZE];
    read_app(app, before);
    expect_exit(naula("check", "--repo", app->folder, NULL), 1, label);
    expect_output("error commit-not-on-home: dependencies[0]", 1, label);
    expect_exit(naula("update", "--repo", app->folder, NULL), 1, "an update beside it");
    expect_output("commit-not-on-home", 1, "why");
    expect_exit(naula("adopt", "--repo", app->folder, NULL), 1, "adopt of it");
    expect_output("commit-not-on-home", 1, "why");
    expect_unchanged(app, before, "no writer keeps it");
}

static void a_strangers_commit_is_an_error_where_the_number_answers(void) {
    start_case();
    pinned_app app;
    make_app(&app, WITH_NUMBER(OWN_ADDRESS));
    make_takeover(app.pin);
    serve_at(MIRROR, "evil");
    write_app(&app, "4", ALONE(MIRROR) "," WITH_NUMBER(OWN_ADDRESS), "");
    expect_a_strangers_pin_refused(&app, "a fork beside the true address");
    write_app(&app, "4", WITH_NUMBER(MIRROR), "");
    expect_a_strangers_pin_refused(&app, "a fork's address with the true number");
    write_app(&app, "4", WITH_NUMBER(OWN_ADDRESS), "");
    expect_a_strangers_pin_refused(&app, "the true address alone");
}

static void a_pin_no_host_answers_for_is_said_to_be_unchecked(void) {
    start_case();
    pinned_app app;
    make_app(&app, ALONE(MIRROR) "," WITH_NUMBER(OWN_ADDRESS));
    make_takeover(app.pin);
    serve_at(MIRROR, "evil");
    write_app(&app, "4", ALONE(MIRROR) "," WITH_NUMBER(OWN_ADDRESS), "");
    served(201)->timed_out = 1;
    expect_exit(naula("check", "--repo", app.folder, NULL), 0, "a host that is silent");
    expect_output("warning pin-unchecked: dependencies[0]", 1, "what was not checked is said");
}

static void every_writer_asks_whether_a_url_is_private(void) {
    start_case();
    pinned_app app;
    char before[TEXT_SIZE];
    char file[1100];
    char url[1100];
    make_app(&app, ALONE("https://forge.invalid/alpha/lib"));
    snprintf(served(201)->address, sizeof served(201)->address, "%s", "https://forge.invalid/alpha/lib");
    served(201)->is_private = 1;
    clone_app(&app);
    read_app(&app, before);
    expect_exit(naula("adopt", "--repo", app.folder, NULL), 1, "adopt of a file that holds one");
    expect_output("private-address", 1, "why");
    expect_unchanged(&app, before, "nothing is written");
    snprintf(file, sizeof file, "%s/repo.json", app.folder);
    write_text(file, "{\"format\":4,\"name\":\"app\",\"homes\":[{\"provider\":\"forge\",\"account\":\"gamma\"}]}\n");
    read_app(&app, before);
    forge_url("lib", url);
    expect_exit(naula("add", url, "--repo", app.folder, NULL), 1, "a private repo by its url");
    expect_output("private-address", 1, "why");
    expect_output("add ", 0, "nothing says it was added");
    expect_unchanged(&app, before, "nothing is written");
    expect_exit(naula("add", "forge:201", "--repo", app.folder, NULL), 1, "the same by its number");
    expect_output("private-address", 1, "why");
    expect_output("add git:", 0, "nor does this");
    expect_unchanged(&app, before, "nor is that");
}

static void a_private_repos_new_name_is_never_printed(void) {
    start_case();
    pinned_app app;
    char before[TEXT_SIZE];
    make_app(&app, WITH_NUMBER(OTHER_NAME));
    served(201)->is_private = 1;
    snprintf(served(201)->address, sizeof served(201)->address, "%s", SECRET_NAME);
    clone_app(&app);
    read_app(&app, before);
    expect_exit(naula("update", "--repo", app.folder, NULL), 1, "a private dependency that was renamed");
    expect_output("private-address", 1, "why");
    expect_output("secretname", 0, "the new name stays private");
    expect_unchanged(&app, before, "nothing is written");
    served(301)->timed_out = 1;
    expect_exit(naula("update", "--repo", app.folder, NULL), 1, "whether this repo is public is unknown");
    expect_output("private-address", 1, "a writer refuses then too");
    expect_output("secretname", 0, "the name is in no line of it");
    expect_unchanged(&app, before, "nothing is written then either");
    served(301)->timed_out = 0;
    served(301)->is_private = 1;
    expect_exit(naula("update", "--repo", app.folder, NULL), 0, "a private repo may hold it");
    expect_output("secretname", 0, "a log may be public all the same");
    read_app(&app, before);
    expect_text(before, SECRET_NAME, 1, "it is written");
}

static void one_public_home_makes_the_repo_public(void) {
    start_case();
    pinned_app app;
    char text[TEXT_SIZE];
    char file[1100];
    make_app(&app, WITH_NUMBER(OWN_ADDRESS));
    serve(302, "delta", "app", "app", NULL);
    served(201)->is_private = 1;
    clone_app(&app);
    served(301)->is_private = 1;
    snprintf(file, sizeof file, "%s/repo.json", app.folder);
    snprintf(text, sizeof text,
             "{\"format\":4,\"name\":\"app\",\"homes\":[{\"provider\":\"forge\",\"account\":\"gamma\"},"
             "{\"provider\":\"forge\",\"account\":\"delta\"}],\"dependencies\":[{\"id\":\"git:%s\",\"at\":["
             WITH_NUMBER(OWN_ADDRESS) "],\"commit\":\"%s\"}]}\n", app.root, app.pin);
    write_text(file, text);
    expect_exit(naula("check", "--repo", app.folder, NULL), 1, "a private origin beside a public home");
    expect_output("error private-address: dependencies[0]", 1, "its file is public there");
    expect_exit(naula("update", "--repo", app.folder, NULL), 1, "a writer");
    expect_output("this repo is public", 1, "says the same");
}

static void a_private_address_is_found_without_its_number(void) {
    start_case();
    pinned_app app;
    char text[TEXT_SIZE];
    char file[1100];
    make_app(&app, ALONE("https://forge.invalid/alpha/lib"));
    snprintf(served(201)->address, sizeof served(201)->address, "%s", "https://forge.invalid/alpha/lib");
    served(201)->is_private = 1;
    clone_app(&app);
    expect_exit(naula("check", "--repo", app.folder, NULL), 1, "an address alone");
    expect_output("error private-address: dependencies[0].at[0]", 1, "it is asked for by its name");
    snprintf(file, sizeof file, "%s/repo.json", app.folder);
    snprintf(text, sizeof text,
             "{\"format\":4,\"name\":\"app\",\"homes\":[{\"provider\":\"forge\",\"account\":\"gamma\"}],"
             "\"dependencies\":[{\"url\":\"https://forge.invalid/alpha/lib\",\"path\":\"siblings/lib\",\"commit\":\"%s\"}]}\n",
             app.pin);
    write_text(file, text);
    expect_exit(naula("check", "--repo", app.folder, NULL), 1, "a dependency by url");
    expect_output("error private-address: dependencies[0] ", 1, "so is that one");
}

static void a_repo_the_credential_does_not_see_is_said_to_be_unchecked(void) {
    start_case();
    pinned_app app;
    char text[TEXT_SIZE];
    char file[1100];
    make_app(&app, WITH_NUMBER(OWN_ADDRESS));
    clone_app(&app);
    served(201)->gone = 1;
    naula("check", "--repo", app.folder, NULL);
    expect_output("warning private-unchecked: dependencies[0].at[0]", 1, "a dependency");
    snprintf(file, sizeof file, "%s/repo.json", app.folder);
    snprintf(text, sizeof text,
             "{\"format\":4,\"name\":\"app\",\"homes\":[{\"provider\":\"forge\",\"account\":\"gamma\"}],\"org\":{"
             "\"name\":\"gamma\",\"accounts\":[{\"provider\":\"forge\",\"account\":\"gamma\"}],\"rules\":\"R.md\","
             "\"hold\":[{\"id\":\"git:%s\",\"at\":[" WITH_NUMBER(SECRET_NAME) "]}]}}\n", app.root);
    write_text(file, text);
    naula("check", "--repo", app.folder, NULL);
    expect_output("warning private-unchecked: org.hold[0].at[0]", 1, "an org it holds");
    expect_output("secretname", 0, "without the address");
}

static void one_home_is_listed_once(void) {
    start_case();
    pinned_app app;
    char lib[1024];
    char text[TEXT_SIZE];
    make_app(&app, WITH_NUMBER(OWN_ADDRESS));
    commit_file("lib", "repo.json",
                "{\"format\":4,\"name\":\"lib\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"},"
                "{\"provider\":\"forge\",\"account\":\"beta\"}]}\n");
    path_in(lib, "lib");
    revision(lib, "HEAD", app.pin);
    bare_clone("lib", "second.git");
    serve(202, "beta", "lib", "second.git", NULL);
    write_app(&app, "4", WITH_NUMBER(OWN_ADDRESS) "," ALONE("https://forge.invalid/n/202"), "");
    expect_exit(naula("update", "--repo", app.folder, NULL), 0, "a home given by its address alone");
    read_app(&app, text);
    expect_text(text, "\"forge:202\"", 1, "its number is written");
    char *first = strstr(text, "https://forge.invalid/n/202");
    CHECK(first != NULL && strstr(first + 1, "https://forge.invalid/n/202") == NULL);
    write_app(&app, "4", WITH_NUMBER(OWN_ADDRESS) "," WITH_NUMBER(OTHER_NAME), "");
    expect_exit(naula("check", "--repo", app.folder, NULL), 1, "one number twice");
    expect_output("dependencies[0].at[1]", 1, "the second is named");
}

static void a_number_that_moves_to_an_address_listed_already_leaves_one_entry(void) {
    start_case();
    pinned_app app;
    char text[TEXT_SIZE];
    make_app(&app, WITH_NUMBER(OTHER_NAME) "," ALONE("https://forge.invalid/alpha/lib"));
    snprintf(served(201)->address, sizeof served(201)->address, "%s", "https://forge.invalid/alpha/lib");
    expect_exit(naula("update", "--repo", app.folder, NULL), 0, "the number answers the other entry's address");
    read_app(&app, text);
    char *first = strstr(text, "https://forge.invalid/alpha/lib");
    CHECK(first != NULL && strstr(first + 1, "https://forge.invalid/alpha/lib") == NULL);
    expect_text(text, "\"forge:201\"", 1, "with its number");
    expect_exit(naula("check", "--repo", app.folder, NULL), 0, "and the file is read");
}

static void offline_reaches_no_address(void) {
    start_case();
    pinned_app app;
    char path[1100];
    char mirror[1024];
    make_app(&app, ALONE(MIRROR));
    bare_clone("lib", "mirror.git");
    serve_at(MIRROR, "mirror.git");
    snprintf(path, sizeof path, "%s/siblings", app.folder);
    expect_exit(naula("siblings", "--offline", "--repo", app.folder, NULL), 1, "a pin never fetched");
    expect_output("offline", 1, "why");
    CHECK(!exists(path));
    expect_exit(naula("siblings", "--repo", app.folder, NULL), 0, "fetched once");
    remove_folder(path);
    path_in(mirror, "mirror.git");
    remove_folder(mirror);
    expect_exit(naula("siblings", "--offline", "--repo", app.folder, NULL), 0, "from what was fetched");
    expect_checked_out(&app);
}

static void a_pin_every_address_denies_is_an_error(void) {
    start_case();
    pinned_app app;
    make_app(&app, ALONE(MIRROR));
    serve_at(MIRROR, "lib");
    snprintf(app.pin, sizeof app.pin, "%s", "1111111111111111111111111111111111111111");
    write_app(&app, "4", ALONE(MIRROR), "");
    expect_exit(naula("check", "--repo", app.folder, NULL), 1, "its only address answers and has it not");
    expect_output("error pin-not-held: dependencies[0]", 1, "check says so");
    write_app(&app, "4", ALONE(MIRROR) "," ALONE(OTHER_MIRROR), "");
    expect_exit(naula("check", "--repo", app.folder, NULL), 0, "while another address is silent");
    expect_output("warning pin-unserved: dependencies[0]", 1, "that one may hold it");
}

static void a_commit_of_another_repo_is_refused_from_any_address(void) {
    start_case();
    pinned_app app;
    char reads[1100];
    char variable[1200];
    char stranger[1024];
    make_app(&app, ALONE(MIRROR));
    const char *files[] = {"readme.txt", "another repo\n", NULL};
    make_repo("stranger", files);
    path_in(stranger, "stranger");
    revision(stranger, "HEAD", app.pin);
    serve_at(MIRROR, "stranger");
    write_app(&app, "4", ALONE(MIRROR), "");
    expect_exit(naula("check", "--repo", app.folder, NULL), 1, "an address that serves a commit of another repo");
    expect_output("error commit-not-in-id: dependencies[0]", 1, "check says so");
    write_app(&app, "4", ALONE(MIRROR) "," WITH_NUMBER(OWN_ADDRESS), "");
    path_in(reads, "reads.txt");
    snprintf(variable, sizeof variable, "NAULA_TEST_FORGE_READS=%s", reads);
    here.environment[0] = variable;
    expect_exit(naula("siblings", "--repo", app.folder, NULL), 1, "siblings of it");
    expect_output("commit-not-in-id", 1, "why");
    CHECK(!exists(reads));
}

/** `lib` pinned at its second commit from an address alone, so a commit can stand beside the pin. */
static void make_app_at_second(pinned_app *app) {
    char lib[1024];
    make_app(app, ALONE(MIRROR));
    serve_at(MIRROR, "lib");
    commit_file("lib", "second.txt", "second\n");
    path_in(lib, "lib");
    revision(lib, "HEAD", app->pin);
    write_app(app, "4", ALONE(MIRROR), "");
}

static void expect_no_use_of(const pinned_app *app, const char *commit, const char *label) {
    char before[TEXT_SIZE];
    read_app(app, before);
    expect_exit(naula("update", "--repo", app->folder, "--accept-commit", commit, NULL), 1, label);
    expect_output("commit-not-offered", 1, label);
    expect_unchanged(app, before, label);
}

static void a_yes_takes_only_a_later_commit_of_the_repo(void) {
    start_case();
    pinned_app app;
    char lib[1024];
    char commit[65];
    make_app_at_second(&app);
    path_in(lib, "lib");
    expect_no_use_of(&app, app.pin, "a yes to the pin itself");
    git(lib, "checkout", "--quiet", "-b", "beside", app.root, NULL);
    commit_file("lib", "beside.txt", "beside\n");
    revision(lib, "HEAD", commit);
    expect_no_use_of(&app, commit, "a yes to a commit that does not hold the pin");
    git(lib, "checkout", "--quiet", "--orphan", "stranger", NULL);
    commit_file("lib", "stranger.txt", "stranger\n");
    git(lib, "merge", "--quiet", "--no-edit", "--allow-unrelated-histories", "-X", "ours", "main", NULL);
    revision(lib, "HEAD", commit);
    expect_no_use_of(&app, commit, "a yes to another repo's commit that merged the pin");
}

static void a_yes_without_a_use_refuses_the_rest(void) {
    start_case();
    pinned_app app;
    char lib[1024];
    char later[65];
    char before[TEXT_SIZE];
    make_app(&app, ALONE(MIRROR));
    serve_at(MIRROR, "lib");
    commit_file("lib", "later.txt", "later\n");
    path_in(lib, "lib");
    revision(lib, "HEAD", later);
    read_app(&app, before);
    expect_exit(naula("update", "--repo", app.folder, "--accept-commit", later, "--accept-commit",
                      "1111111111111111111111111111111111111111", NULL), 1, "one yes too many");
    expect_output("commit-not-offered", 1, "the one without a use is named");
    expect_unchanged(&app, before, "nothing is written");
}

static void a_silent_address_leaves_the_update_open(void) {
    start_case();
    pinned_app app;
    make_app(&app, ALONE(MIRROR) "," ALONE(OTHER_MIRROR));
    serve_at(MIRROR, "lib");
    expect_exit(naula("update", "--repo", app.folder, NULL), 1, "one address is current and one is silent");
    expect_output("not every address of it answered", 1, "why");
}

static void a_number_of_a_provider_naula_lacks_confirms_nothing(void) {
    start_case();
    pinned_app app;
    char tip[65];
    make_app(&app, "{\"url\":\"" MIRROR "\",\"number\":\"nosuch:201\"}");
    make_takeover(tip);
    serve_at(MIRROR, "evil");
    expect_exit(naula("update", "--repo", app.folder, NULL), 1, "a number nobody can ask for");
    expect_output("cannot tell whether its owner is still the same", 1, "it waits for a yes");
}

static void a_domain_is_no_address_alone(void) {
    start_case();
    pinned_app app;
    make_app(&app, "{\"url\":\"" MIRROR "\",\"domain\":\"mirror.invalid\"}");
    serve_at(MIRROR, "lib");
    commit_file("lib", "later.txt", "later\n");
    naula("update", "--repo", app.folder, NULL);
    expect_output("--accept-commit", 0, "a domain is asked, so no yes is offered");
}

static void the_newest_commit_is_that_of_the_development_branch(void) {
    start_case();
    pinned_app app;
    char lib[1024];
    char tip[65];
    make_app(&app, ALONE(MIRROR));
    serve_at(MIRROR, "lib");
    path_in(lib, "lib");
    git(lib, "checkout", "--quiet", "-b", "development", NULL);
    commit_file("lib", "later.txt", "later\n");
    revision(lib, "HEAD", tip);
    git(lib, "checkout", "--quiet", "main", NULL);
    expect_exit(naula("update", "--repo", app.folder, NULL), 1, "a development branch ahead of HEAD");
    expect_output(tip, 1, "its commit is offered");
}

static void the_place_pushed_to_tells_whether_the_repo_is_public(void) {
    start_case();
    pinned_app app;
    make_app(&app, WITH_NUMBER(OWN_ADDRESS));
    served(201)->is_private = 1;
    clone_app(&app);
    serve(302, "gamma", "app-inside", "app", NULL);
    served(302)->is_private = 1;
    naula("check", "--repo", app.folder, "--home", "forge:302", "--ref", "refs/heads/main", NULL);
    expect_output("private-address", 0, "a push to the private home");
    naula("check", "--repo", app.folder, "--home", "forge:301", "--ref", "refs/heads/main", NULL);
    expect_output("error private-address: dependencies[0]", 1, "a push to the public one");
}

static void a_checkout_at_another_commit_is_not_taken_for_the_pin(void) {
    start_case();
    pinned_app app;
    char path[1100];
    make_app(&app, ALONE(MIRROR));
    serve_at(MIRROR, "lib");
    expect_exit(naula("siblings", "--repo", app.folder, NULL), 0, "a first checkout");
    expect_exit(naula("siblings", "--repo", app.folder, NULL), 0, "one that stands at the pin");
    snprintf(path, sizeof path, "%s/siblings/lib", app.folder);
    git(path, "commit", "--quiet", "--allow-empty", "-m", "beside the pin", NULL);
    expect_exit(naula("siblings", "--repo", app.folder, NULL), 1, "one that moved off it");
    expect_output("sibling-occupied", 1, "why");
}

/** `lib` private and renamed on its host since `app`, which is public, wrote its address down. */
static void make_app_of_a_renamed_private_lib(pinned_app *app) {
    make_app(app, WITH_NUMBER(OTHER_NAME));
    served(201)->is_private = 1;
    snprintf(served(201)->address, sizeof served(201)->address, "%s", SECRET_NAME);
    snprintf(served(201)->name, sizeof served(201)->name, "secretname");
    bare_clone("lib", "secretname");
    path_in(served(201)->path, "secretname");
}

static void no_refusal_tells_a_private_repos_new_name(void) {
    static const char *const commands[] = {"check", "siblings", "update", "adopt"};
    start_case();
    pinned_app app;
    make_app_of_a_renamed_private_lib(&app);
    clone_app(&app);
    snprintf(app.pin, sizeof app.pin, "%s", "1111111111111111111111111111111111111111");
    write_app(&app, "4", WITH_NUMBER(OTHER_NAME), ",\"path\":\"siblings/lib\"");
    for (size_t index = 0; index < sizeof commands / sizeof commands[0]; index++) {
        expect_exit(naula(commands[index], "--repo", app.folder, NULL), 1, commands[index]);
        expect_output("secretname", 0, commands[index]);
    }
    naula("siblings", "--repo", app.folder, NULL);
    expect_output("commit-not-on-home", 1, "why");
    expect_output(app.root, 1, "the dependency is named by its id");
    path_in(served(201)->path, "secretname-that-is-away");
    for (size_t index = 0; index < sizeof commands / sizeof commands[0]; index++) {
        naula(commands[index], "--repo", app.folder, NULL);
        expect_output("secretname", 0, "git's own words of a home that cannot be read");
    }
}

static void a_repo_no_provider_was_asked_of_is_only_warned(void) {
    start_case();
    pinned_app app;
    char file[1100];
    char text[TEXT_SIZE];
    make_app_of_a_renamed_private_lib(&app);
    snprintf(file, sizeof file, "%s/repo.json", app.folder);
    write_text(file, "{\"format\":4,\"name\":\"app\"}\n");
    expect_exit(naula("add", "forge:201", "--repo", app.folder, NULL), 0, "a repo without a remote");
    expect_output("warning private-address: dependencies[0].at[0]", 1, "is warned");
    write_text(file, "{\"format\":4,\"name\":\"app\"}\n");
    git(app.folder, "remote", "add", "origin", "ssh://git@own.example/app.git", NULL);
    expect_exit(naula("add", "forge:201", "--repo", app.folder, NULL), 0, "an origin whose host has no provider");
    expect_output("warning private-address: dependencies[0].at[0]", 1, "is warned too");
    snprintf(text, sizeof text,
             "{\"format\":4,\"name\":\"app\",\"dependencies\":[{\"id\":\"git:%s\",\"at\":[" WITH_NUMBER(OTHER_NAME)
             "],\"commit\":\"%s\"}]}\n", app.root, app.pin);
    write_text(file, text);
    expect_exit(naula("update", "--dry-run", "--repo", app.folder, NULL), 0, "an update that writes nothing");
    expect_exit(naula("update", "--repo", app.folder, NULL), 0, "an update");
    expect_output("warning private-address: dependencies[0].at[0]", 1, "is warned as well");
    expect_output("readdress ", 1, "the entry follows its number");
    expect_output("secretname", 0, "and the line leaves the name out");
    git(app.folder, "remote", "set-url", "origin", "https://forge.invalid/alpha/nowhere", NULL);
    expect_exit(naula("update", "--repo", app.folder, NULL), 1, "a host naula knows that does not show the repo");
    expect_output("private-address", 1, "may hide that it is public under another name");
    expect_output("the host of this repo knows no such repo", 1, "what the host answered");
    expect_output("create it there first, or correct the remote", 1, "with the way out");
    git(app.folder, "remote", "remove", "origin", NULL);
    write_text(file, "{\"format\":4,\"name\":\"app\",\"homes\":[{\"provider\":\"forge\",\"account\":\"gamma\"}]}\n");
    expect_exit(naula("add", "forge:201", "--repo", app.folder, NULL), 1, "a home stated where no repo is yet");
    expect_output("the host of this repo knows no such repo", 1, "the same is said of it");
    expect_output("create it there first, or correct the remote", 1, "with the same way out");
}

/** `lib` states its new name and a second home, which `is_silent` or else has no such repo. */
static void state_a_second_home(int is_silent) {
    commit_file("lib", "repo.json",
                "{\"format\":4,\"name\":\"secretname\",\"homes\":[{\"provider\":\"forge\",\"account\":\"alpha\"},"
                "{\"provider\":\"forge\",\"account\":\"secretacct\"}]}\n");
    if (is_silent) {
        bare_clone("lib", "second");
        serve(202, "secretacct", "secretname", "second", NULL);
        served(202)->timed_out = 1;
        served(202)->is_private = 1;
    }
    bare_clone("lib", "renamed");
    path_in(served(201)->path, "renamed");
}

static void expect_no_new_name(const char *command, const char *argument, const char *folder) {
    naula(command, argument, folder, NULL);
    expect_output("secretname", 0, command);
    expect_output("secretacct", 0, command);
}

static void expect_no_second_home_named(int is_silent) {
    static const char *const commands[] = {"check", "siblings", "update", "adopt"};
    for (int own_is_private = 0; own_is_private < 2; own_is_private++) {
        start_case();
        pinned_app app;
        make_app_of_a_renamed_private_lib(&app);
        clone_app(&app);
        served(301)->is_private = own_is_private;
        state_a_second_home(is_silent);
        write_app(&app, "4", WITH_NUMBER(OTHER_NAME), ",\"path\":\"siblings/lib\"");
        for (size_t index = 0; index < sizeof commands / sizeof commands[0]; index++) {
            expect_no_new_name(commands[index], "--repo", app.folder);
        }
        snprintf(app.pin, sizeof app.pin, "%s", "1111111111111111111111111111111111111111");
        write_app(&app, "4", WITH_NUMBER(OTHER_NAME), ",\"path\":\"siblings/again\"");
        expect_no_new_name("siblings", "--repo", app.folder);
        expect_output(is_silent ? "forge:0 home-unheard: " : "forge:0 unverifiable: ", 1, "its code and number are said");
        naula("add", "forge:201", "--repo", app.folder, NULL);
        expect_output("secretname", 0, "add");
        expect_output("secretacct", 0, "add");
    }
}

static void a_private_repos_second_home_is_never_named(void) {
    expect_no_second_home_named(0);
}

static void a_private_repos_silent_second_home_is_never_named(void) {
    expect_no_second_home_named(1);
}

static void a_private_repos_failed_run_is_told_without_its_address(void) {
    start_case();
    pinned_app app;
    make_app_of_a_renamed_private_lib(&app);
    clone_app(&app);
    served(301)->is_private = 1;
    snprintf(served(201)->checks, sizeof served(201)->checks, "%s",
             "{\"*\":[[{\"workflow\":\".github/workflows/test.yml\",\"branch\":\"main\",\"event\":\"push\","
             "\"state\":\"failed\",\"url\":\"" SECRET_NAME "/runs/1\"}]]}");
    commit_file("lib", ".github/workflows/test.yml", "on: push\n");
    bare_clone("lib", "newer");
    path_in(served(201)->path, "newer");
    naula("update", "--repo", app.folder, NULL);
    expect_output("did not pass CI (failed", 1, "that it failed is said");
    expect_output("secretname", 0, "where its host shows the run is not");
}

static void two_repos_of_one_private_account_are_told_without_it(void) {
    static const char *const commands[] = {"check", "siblings", "update"};
    start_case();
    pinned_app app;
    make_app_of_a_renamed_private_lib(&app);
    snprintf(served(201)->account, sizeof served(201)->account, "secretacct");
    clone_app(&app);
    bare_clone("lib", "twin");
    serve(202, "secretacct", "twin", "twin", NULL);
    served(202)->is_private = 1;
    snprintf(app.pin, sizeof app.pin, "%s", "1111111111111111111111111111111111111111");
    write_app(&app, "4", WITH_NUMBER(OTHER_NAME) ",{\"url\":\"https://forge.invalid/n/202\",\"number\":\"forge:202\"}",
              ",\"path\":\"siblings/lib\"");
    for (size_t index = 0; index < sizeof commands / sizeof commands[0]; index++) {
        expect_exit(naula(commands[index], "--repo", app.folder, NULL), 1, commands[index]);
        expect_output("secretacct", 0, commands[index]);
    }
    naula("siblings", "--repo", app.folder, NULL);
    expect_output("id-contested", 1, "why");
    expect_output("forge:202", 1, "the other repo goes by its number");
}

static void a_stamp_never_names_a_private_second_home(void) {
    start_case();
    pinned_app app;
    make_app(&app, WITH_NUMBER(OWN_ADDRESS));
    commit_file("app", "repo.json",
                "{\"format\":4,\"name\":\"app\",\"homes\":[{\"provider\":\"forge\",\"account\":\"gamma\"},"
                "{\"provider\":\"forge\",\"account\":\"delta\"}]}\n");
    clone_app(&app);
    bare_clone("app", "mirror");
    serve(302, "delta", "app", "mirror", NULL);
    served(302)->is_private = 1;
    git(app.folder, "config", "--add", "remote.origin.naula-at", "forge:301", NULL);
    git(app.folder, "config", "--add", "remote.origin.naula-at", "forge:302", NULL);
    expect_exit(naula("stamp", app.folder, NULL), 0, "both homes answer");
    snprintf(served(302)->account, sizeof served(302)->account, "secretacct");
    served(301)->timed_out = 1;
    expect_exit(naula("stamp", app.folder, NULL), 1, "no home to stamp");
    expect_output("forge:302 number-changed: ", 1, "the verdict is said");
    expect_output("secretacct", 0, "without the account its host has for it");
}

static void what_a_home_refused_is_said_of_an_unchecked_pin(void) {
    start_case();
    pinned_app app;
    make_app(&app, WITH_NUMBER(OWN_ADDRESS));
    served(201)->forbidden = 1;
    naula("adopt", "--repo", app.folder, NULL);
    expect_output("warning pin-unchecked: dependencies[0]", 1, "the pin was not checked");
    expect_output("could not be checked: unverifiable: forge:201: forbidden", 1, "for this reason");
    expect_output("answered, so", 0, "not for want of an answer");
}

static void a_rewritten_dependency_holds_up_no_other(void) {
    start_case();
    pinned_app app;
    char beside[1024];
    char root[65];
    char old[65];
    char new[65];
    char file[TEXT_SIZE];
    char path[1100];
    char text[TEXT_SIZE];
    make_app(&app, WITH_NUMBER(OWN_ADDRESS));
    app_file(file, "beside", "alpha", NULL);
    const char *files[] = {"repo.json", file, NULL};
    make_repo("beside", files);
    serve(202, "alpha", "beside", "beside", NULL);
    path_in(beside, "beside");
    root_commit(beside, root);
    revision(beside, "HEAD", old);
    commit_file("beside", "later.txt", "later\n");
    revision(beside, "HEAD", new);
    snprintf(path, sizeof path, "%s/repo.json", app.folder);
    snprintf(text, sizeof text,
             "{\"format\":4,\"name\":\"app\",\"homes\":[{\"provider\":\"forge\",\"account\":\"gamma\"}],\"dependencies\":["
             "{\"id\":\"git:%s\",\"at\":[" WITH_NUMBER(OTHER_NAME) "],\"commit\":\"1111111111111111111111111111111111111111\"},"
             "{\"id\":\"git:%s\",\"at\":[{\"url\":\"https://forge.invalid/n/202\",\"number\":\"forge:202\"}],\"commit\":\"%s\"}]}\n",
             app.root, root, old);
    write_text(path, text);
    expect_exit(naula("update", "--repo", app.folder, NULL), 1, "one of two whose pin is gone");
    snprintf(text, sizeof text, "left git:%s: commit-not-on-home", app.root);
    expect_output(text, 1, "it is named, and why");
    read_app(&app, text);
    expect_text(text, new, 1, "the other moves");
    expect_text(text, OTHER_NAME, 1, "nothing of the one left is changed");
    const char *third[] = {"readme.txt", "third\n", NULL};
    make_repo("third", third);
    serve(203, "alpha", "third", "third", NULL);
    expect_exit(naula("add", "forge:203", "--repo", app.folder, NULL), 0, "a dependency beside it");
    expect_output("warning commit-not-on-home: dependencies[0]", 1, "it is still told of");
}

static void a_folder_made_in_between_is_never_taken_away(void) {
    start_case();
    pinned_app app;
    char file[1100];
    char variable[1200];
    char text[TEXT_SIZE];
    make_app(&app, ALONE(MIRROR));
    serve_at(MIRROR, "lib");
    snprintf(file, sizeof file, "%s/siblings/lib/repo.json", app.folder);
    snprintf(variable, sizeof variable, "NAULA_TEST_SIBLING_MADE_FIRST=%s/siblings/lib", app.folder);
    here.environment[0] = variable;
    expect_exit(naula("siblings", "--repo", app.folder, NULL), 1, "a folder another program made first");
    expect_output("sibling-occupied", 1, "why");
    CHECK(exists(file));
    if (exists(file)) {
        read_text(file, text, sizeof text);
        expect_text(text, "another program's", 1, "it is as that program left it");
    }
}

static void files_a_dependency_brought_along_are_left_alone(void) {
    start_case();
    pinned_app app;
    char lib[1024];
    char inside[1024];
    char root[65];
    char tip[65];
    char file[1100];
    char text[TEXT_SIZE];
    make_app(&app, ALONE(MIRROR));
    serve_at(MIRROR, "lib");
    path_in(lib, "lib");
    path_in(inside, "lib/held");
    make_folder(inside);
    commit_file("lib", "held/own.txt", "lib's own\n");
    revision(lib, "HEAD", app.pin);
    const char *files[] = {"readme.txt", "inside\n", NULL};
    make_repo("inside", files);
    serve_at(OTHER_MIRROR, "inside");
    path_in(inside, "inside");
    root_commit(inside, root);
    revision(inside, "HEAD", tip);
    snprintf(file, sizeof file, "%s/repo.json", app.folder);
    snprintf(text, sizeof text,
             "{\"format\":4,\"name\":\"app\",\"homes\":[{\"provider\":\"forge\",\"account\":\"gamma\"}],\"dependencies\":["
             "{\"id\":\"git:%s\",\"at\":[" ALONE(MIRROR) "],\"commit\":\"%s\",\"path\":\"siblings/lib\"},"
             "{\"id\":\"git:%s\",\"at\":[" ALONE(OTHER_MIRROR) "],\"commit\":\"%s\",\"path\":\"siblings/lib/held\"}]}\n",
             app.root, app.pin, root, tip);
    write_text(file, text);
    expect_exit(naula("siblings", "--repo", app.folder, NULL), 1, "a place that holds the dependency's own files");
    expect_output("sibling-occupied", 1, "why");
    snprintf(file, sizeof file, "%s/siblings/lib/held/own.txt", app.folder);
    CHECK(exists(file));
}

static void an_ssh_url_dependency_never_reaches_git(void) {
    start_case();
    pinned_app app;
    char text[TEXT_SIZE];
    char file[1100];
    make_app(&app, ALONE(MIRROR));
    snprintf(file, sizeof file, "%s/repo.json", app.folder);
    snprintf(text, sizeof text,
             "{\"format\":4,\"name\":\"app\",\"homes\":[{\"provider\":\"forge\",\"account\":\"gamma\"}],"
             "\"dependencies\":[{\"url\":\"ssh://git@host.invalid/lib\",\"path\":\"siblings/lib\",\"commit\":\"%s\"}]}\n",
             app.pin);
    write_text(file, text);
    expect_exit(naula("siblings", "--repo", app.folder, NULL), 1, "a dependency by an ssh url");
    expect_output("clone-url-refused", 1, "why");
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
    {"what_was_checked_is_what_is_checked_out", what_was_checked_is_what_is_checked_out},
    {"a_strangers_commit_is_an_error_where_the_number_answers",
     a_strangers_commit_is_an_error_where_the_number_answers},
    {"a_pin_no_host_answers_for_is_said_to_be_unchecked", a_pin_no_host_answers_for_is_said_to_be_unchecked},
    {"every_writer_asks_whether_a_url_is_private", every_writer_asks_whether_a_url_is_private},
    {"a_private_repos_new_name_is_never_printed", a_private_repos_new_name_is_never_printed},
    {"one_public_home_makes_the_repo_public", one_public_home_makes_the_repo_public},
    {"a_private_address_is_found_without_its_number", a_private_address_is_found_without_its_number},
    {"a_repo_the_credential_does_not_see_is_said_to_be_unchecked",
     a_repo_the_credential_does_not_see_is_said_to_be_unchecked},
    {"one_home_is_listed_once", one_home_is_listed_once},
    {"a_number_that_moves_to_an_address_listed_already_leaves_one_entry",
     a_number_that_moves_to_an_address_listed_already_leaves_one_entry},
    {"offline_reaches_no_address", offline_reaches_no_address},
    {"a_pin_every_address_denies_is_an_error", a_pin_every_address_denies_is_an_error},
    {"a_commit_of_another_repo_is_refused_from_any_address",
     a_commit_of_another_repo_is_refused_from_any_address},
    {"a_yes_takes_only_a_later_commit_of_the_repo", a_yes_takes_only_a_later_commit_of_the_repo},
    {"a_yes_without_a_use_refuses_the_rest", a_yes_without_a_use_refuses_the_rest},
    {"a_silent_address_leaves_the_update_open", a_silent_address_leaves_the_update_open},
    {"a_number_of_a_provider_naula_lacks_confirms_nothing",
     a_number_of_a_provider_naula_lacks_confirms_nothing},
    {"a_domain_is_no_address_alone", a_domain_is_no_address_alone},
    {"the_newest_commit_is_that_of_the_development_branch",
     the_newest_commit_is_that_of_the_development_branch},
    {"the_place_pushed_to_tells_whether_the_repo_is_public",
     the_place_pushed_to_tells_whether_the_repo_is_public},
    {"a_checkout_at_another_commit_is_not_taken_for_the_pin", a_checkout_at_another_commit_is_not_taken_for_the_pin},
    {"no_refusal_tells_a_private_repos_new_name", no_refusal_tells_a_private_repos_new_name},
    {"a_repo_no_provider_was_asked_of_is_only_warned", a_repo_no_provider_was_asked_of_is_only_warned},
    {"a_private_repos_second_home_is_never_named", a_private_repos_second_home_is_never_named},
    {"a_private_repos_silent_second_home_is_never_named", a_private_repos_silent_second_home_is_never_named},
    {"a_private_repos_failed_run_is_told_without_its_address", a_private_repos_failed_run_is_told_without_its_address},
    {"two_repos_of_one_private_account_are_told_without_it", two_repos_of_one_private_account_are_told_without_it},
    {"a_stamp_never_names_a_private_second_home", a_stamp_never_names_a_private_second_home},
    {"what_a_home_refused_is_said_of_an_unchecked_pin", what_a_home_refused_is_said_of_an_unchecked_pin},
    {"a_rewritten_dependency_holds_up_no_other", a_rewritten_dependency_holds_up_no_other},
    {"a_folder_made_in_between_is_never_taken_away", a_folder_made_in_between_is_never_taken_away},
    {"files_a_dependency_brought_along_are_left_alone", files_a_dependency_brought_along_are_left_alone},
    {"an_ssh_url_dependency_never_reaches_git", an_ssh_url_dependency_never_reaches_git},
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
