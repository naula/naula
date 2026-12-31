#include <stdio.h>
#include <string.h>

#include "check.h"
#include "cJSON.h"
#include "naula/home.h"
#include "naula/json.h"
#include "naula/memory.h"

static naula_status parse_home(const char *json_text, naula_home *home, naula_refusal *refusal) {
    cJSON *json = cJSON_Parse(json_text);
    memset(home, 0, sizeof *home);
    home->size = sizeof *home;
    memset(refusal, 0, sizeof *refusal);
    refusal->size = sizeof *refusal;
    naula_status status = naula_home_from_json(json, home, refusal);
    cJSON_Delete(json);
    return status;
}

static naula_status parse_place(const char *text, naula_place *place, naula_refusal *refusal) {
    memset(place, 0, sizeof *place);
    place->size = sizeof *place;
    memset(refusal, 0, sizeof *refusal);
    refusal->size = sizeof *refusal;
    return naula_place_parse(text, place, refusal);
}

static void a_github_account_home_parses(void) {
    naula_home home;
    naula_refusal refusal;
    CHECK(parse_home("{ \"provider\": \"github\", \"account\": \"spisor\" }", &home, &refusal) == NAULA_OK);
    CHECK(home.kind == NAULA_HOME_PROVIDER && home.host == NULL);
    check_text(home.provider, "github", "provider");
    check_text(home.account, "spisor", "account");
    naula_home_release(&home);
}

static void a_forgejo_home_keeps_its_host(void) {
    naula_home home;
    naula_refusal refusal;
    CHECK(parse_home("{ \"provider\": \"forgejo\", \"host\": \"codeberg.org\", \"account\": \"spisor\" }", &home,
                     &refusal) == NAULA_OK);
    check_text(home.host, "codeberg.org", "host");
    naula_home_release(&home);
}

static void a_web_home_parses(void) {
    naula_home home;
    naula_refusal refusal;
    CHECK(parse_home("{ \"provider\": \"web\", \"domain\": \"naula.dev\" }", &home, &refusal) == NAULA_OK);
    CHECK(home.kind == NAULA_HOME_WEB);
    check_text(home.domain, "naula.dev", "domain");
    naula_home_release(&home);
}

static void a_url_home_parses(void) {
    naula_home home;
    naula_refusal refusal;
    CHECK(parse_home("{ \"url\": \"https://git.example.org/a/b.git\" }", &home, &refusal) == NAULA_OK);
    CHECK(home.kind == NAULA_HOME_URL && home.provider == NULL);
    check_text(home.url, "https://git.example.org/a/b.git", "url");
    naula_home_release(&home);
}

static void expect_home_refused(const char *json_text, const char *label) {
    naula_home home;
    naula_refusal refusal;
    CHECK(parse_home(json_text, &home, &refusal) == NAULA_REFUSED);
    if (check_text(refusal.code, "invalid_home", label)) {
        CHECK(refusal.fix != NULL && refusal.detail[0] != '\0');
    }
    CHECK(home.provider == NULL && home.account == NULL && home.domain == NULL && home.url == NULL);
}

static void homes_that_name_too_much_or_too_little_are_refused(void) {
    expect_home_refused("{ \"provider\": \"github\", \"account\": \"a\", \"url\": \"https://x.org/a/b.git\" }",
                        "account with url");
    expect_home_refused("{ \"url\": \"https://x.org/a/b.git\", \"provider\": \"github\" }", "url with provider");
    expect_home_refused("{ \"provider\": \"web\", \"domain\": \"naula.dev/docs\" }", "web domain with a path");
    expect_home_refused("{ \"provider\": \"web\", \"account\": \"a\", \"domain\": \"naula.dev\" }", "web with account");
    expect_home_refused("{ \"url\": \"http://git.example.org/a/b.git\" }", "http url");
    expect_home_refused("\"github:spisor\"", "string home");
    expect_home_refused("{ \"provider\": \"github\" }", "no account");
    expect_home_refused("{ \"account\": \"spisor\" }", "no provider");
    expect_home_refused("{ \"provider\": \"github\", \"account\": \"a/b\" }", "account with a slash");
    expect_home_refused("{ \"provider\": \"github\", \"account\": \"a\", \"number\": \"1\" }", "unknown member");
    expect_home_refused("{ \"provider\": \"github\", \"account\": 5 }", "account not a string");
}

static void a_home_struct_smaller_than_its_first_shape_is_refused(void) {
    naula_home home;
    naula_refusal refusal;
    cJSON *json = cJSON_Parse("{ \"provider\": \"github\", \"account\": \"spisor\" }");
    memset(&home, 0, sizeof home);
    home.size = sizeof(uint32_t);
    memset(&refusal, 0, sizeof refusal);
    CHECK(naula_home_from_json(json, &home, &refusal) == NAULA_REFUSED);
    CHECK(home.account == NULL);
    cJSON_Delete(json);
}

static void a_provider_number_place_parses(void) {
    naula_place place;
    naula_refusal refusal;
    CHECK(parse_place("github:1222336612", &place, &refusal) == NAULA_OK);
    CHECK(place.kind == NAULA_HOME_PROVIDER && place.number == 1222336612u && place.host == NULL);
    check_text(place.provider, "github", "provider");
    naula_place_release(&place);
}

static void a_hosted_place_parses(void) {
    naula_place place;
    naula_refusal refusal;
    CHECK(parse_place("gitea@git.example.com:12", &place, &refusal) == NAULA_OK);
    check_text(place.provider, "gitea", "provider");
    check_text(place.host, "git.example.com", "host");
    CHECK(place.number == 12);
    naula_place_release(&place);
    CHECK(parse_place("gitea@git.example.com:3000:12", &place, &refusal) == NAULA_OK);
    check_text(place.host, "git.example.com:3000", "host with a port");
    CHECK(place.number == 12);
    naula_place_release(&place);
}

static void a_web_place_and_a_url_place_parse(void) {
    naula_place place;
    naula_refusal refusal;
    CHECK(parse_place("web:naula.dev", &place, &refusal) == NAULA_OK);
    CHECK(place.kind == NAULA_HOME_WEB);
    check_text(place.domain, "naula.dev", "domain");
    naula_place_release(&place);
    CHECK(parse_place("https://git.example.org/a/b.git", &place, &refusal) == NAULA_OK);
    CHECK(place.kind == NAULA_HOME_URL);
    check_text(place.url, "https://git.example.org/a/b.git", "url");
    naula_place_release(&place);
}

static void expect_place_refused(const char *text) {
    naula_place place;
    naula_refusal refusal;
    CHECK(parse_place(text, &place, &refusal) == NAULA_REFUSED);
    check_text(refusal.code, "invalid_place", text);
    CHECK(refusal.fix != NULL);
    CHECK(place.provider == NULL && place.domain == NULL && place.url == NULL);
}

static void a_place_without_a_readable_number_is_refused(void) {
    expect_place_refused("github:");
    expect_place_refused("github:abc");
    expect_place_refused("github:0");
    expect_place_refused("github:12x");
    expect_place_refused("github:99999999999999999999");
    expect_place_refused("github");
    expect_place_refused("GitHub:12");
    expect_place_refused("web:naula.dev/docs");
    expect_place_refused("web@host:naula.dev");
    expect_place_refused("http://git.example.org/a/b.git");
}

static void check_place_text(uint32_t kind, const char *provider, const char *host, uint64_t number,
                             const char *where, const char *expected) {
    naula_place place;
    memset(&place, 0, sizeof place);
    place.size = sizeof place;
    place.kind = kind;
    place.provider = (char *)provider;
    place.host = (char *)host;
    place.number = number;
    place.domain = kind == NAULA_HOME_WEB ? (char *)where : NULL;
    place.url = kind == NAULA_HOME_URL ? (char *)where : NULL;
    char *text = naula_place_text(&place);
    check_text(text, expected, expected);
    naula_memory_release(text);
}

static void a_place_reads_as_its_normal_text(void) {
    check_place_text(NAULA_HOME_PROVIDER, "github", NULL, 1222336612u, NULL, "github:1222336612");
    check_place_text(NAULA_HOME_PROVIDER, "github", "GitHub.com", 7, NULL, "github:7");
    check_place_text(NAULA_HOME_PROVIDER, "github", "ghe.Example.com", 7, NULL, "github@ghe.example.com:7");
    check_place_text(NAULA_HOME_PROVIDER, "gitea", "Git.Example.com:3000", 12, NULL, "gitea@git.example.com:3000:12");
    check_place_text(NAULA_HOME_PROVIDER, "gitea", "github.com", 12, NULL, "gitea@github.com:12");
    check_place_text(NAULA_HOME_WEB, NULL, NULL, 0, "Naula.Dev", "web:naula.dev");
    check_place_text(NAULA_HOME_URL, NULL, NULL, 0, "https://Git.Example.org/A/b.git", "https://Git.Example.org/A/b.git");
}

static void expect_address(const char *address, int is_plain) {
    char json[256];
    naula_home home;
    naula_refusal refusal;
    snprintf(json, sizeof json, "{ \"url\": \"%s\" }", address);
    naula_status status = parse_home(json, &home, &refusal);
    if ((status == NAULA_OK) != is_plain) {
        fprintf(stderr, "%s is %s\n", address, is_plain ? "refused" : "accepted");
        check_failures++;
    }
    CHECK(strstr(refusal.detail, "secret") == NULL);
    naula_home_release(&home);
}

static void an_address_is_a_plain_https_or_ssh_one(void) {
    static const char *const plain[] = {
        "https://github.com/acme/tool", "https://github.com/acme/tool.git", "https://git.example.org:8443/a/b.git",
        "https://[2001:db8::1]:8443/a/b.git", "https://host.invalid/caf%C3%A9", "ssh://git@github.com/acme/tool.git",
        "ssh://github.com/acme/tool", "ssh://git@git.example.org:2222/~me/tool.git",
    };
    static const char *const other[] = {
        "ext::sh -c touch% /tmp/x", "ext::https://host.invalid/a", "-uhttps://host.invalid/a", "--upload-pack=x",
        "https://-oProxyCommand=x/a", "ssh://-oProxyCommand=x/a", "ssh://-oProxyCommand@host.invalid/a",
        "https://me@host.invalid/a", "https://me:secret@host.invalid/a", "ssh://git:secret@host.invalid/a",
        "https://host.invalid@other.invalid/a", "https://host.invalid/a\\nb", "https://host.invalid/a\\tb",
        "https://host.invalid/a\\u001b[2J", "https://host.invalid/a\\u007f", "https://host.invalid/a%0Ab",
        "https://host.invalid/a%00", "https://host.invalid/a%7f", "https://host.invalid/a%zz", "https://host.invalid/a%2",
        "https://host.invalid/a b", "https://host.invalid/a?token=secret", "https://host.invalid/a#b",
        "https://host.invalid/a\\\\b", "https://host.invalid", "https://host.invalid/", "https:///a",
        "https://host.invalid:/a", "https://host.invalid:123456/a", "https://[::1/a", "https://[]/a",
        "http://host.invalid/a", "file:///a", "git://host.invalid/a", "git@host.invalid:a/b.git", "host.invalid/a", "",
    };
    for (size_t index = 0; index < sizeof plain / sizeof plain[0]; index++) {
        expect_address(plain[index], 1);
    }
    for (size_t index = 0; index < sizeof other / sizeof other[0]; index++) {
        expect_address(other[index], 0);
    }
}

int main(void) {
    naula_json_use_allocator();
    a_place_reads_as_its_normal_text();
    a_github_account_home_parses();
    a_forgejo_home_keeps_its_host();
    a_web_home_parses();
    a_url_home_parses();
    homes_that_name_too_much_or_too_little_are_refused();
    a_home_struct_smaller_than_its_first_shape_is_refused();
    a_provider_number_place_parses();
    a_hosted_place_parses();
    a_web_place_and_a_url_place_parse();
    a_place_without_a_readable_number_is_refused();
    an_address_is_a_plain_https_or_ssh_one();
    return check_summary("home_test");
}
