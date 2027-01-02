#include <stdio.h>

#include "host_patience.h"

static int failures;

#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        if (!(condition)) {                                                                                            \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                                            \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

static void a_host_never_heard_is_not_waited_for(void) {
    host_record record = {0};
    CHECK(host_patience_judge(&record, 0, 1000) == HOST_GIVE_UP);
    CHECK(host_patience_judge(&record, 0, 2000) == HOST_GIVE_UP);
}

static void a_dropped_connection_is_waited_for_until_it_is_back(void) {
    host_record record = {0};
    CHECK(host_patience_judge(&record, 1, 0) == HOST_ANSWERED);
    CHECK(host_patience_judge(&record, 0, 5000) == HOST_WAIT);
    CHECK(host_patience_judge(&record, 0, 5000 + HOST_PATIENCE_MILLISECONDS - 1) == HOST_WAIT);
    CHECK(host_patience_judge(&record, 1, 5000 + HOST_PATIENCE_MILLISECONDS) == HOST_ANSWERED);
    CHECK(host_patience_judge(&record, 0, 900000) == HOST_WAIT);
}

static void a_wait_in_vain_is_not_repeated_until_the_host_answers(void) {
    host_record record = {0};
    host_patience_judge(&record, 1, 0);
    host_patience_judge(&record, 0, 0);
    CHECK(host_patience_judge(&record, 0, HOST_PATIENCE_MILLISECONDS) == HOST_GIVE_UP);
    CHECK(host_patience_judge(&record, 0, HOST_PATIENCE_MILLISECONDS + 1) == HOST_GIVE_UP);
    CHECK(host_patience_judge(&record, 1, 300000) == HOST_ANSWERED);
    CHECK(host_patience_judge(&record, 0, 300001) == HOST_WAIT);
}

static void only_a_lost_connection_counts_as_lost(void) {
    CHECK(host_patience_is_lost("fatal: unable to access 'https://host.example/a/': Could not resolve host: host.example"));
    CHECK(!host_patience_is_lost("fatal: repository 'https://host.example/a/' not found"));
    CHECK(!host_patience_is_lost("fatal: Authentication failed for 'https://host.example/a/'"));
}

static void hosts_are_told_apart(void) {
    CHECK(!host_patience_ask("https://one.example/a", 1));
    CHECK(!host_patience_ask("https://two.example/a", 0));
    CHECK(!host_patience_ask("C:/a/folder", 0));
}

int main(void) {
    a_host_never_heard_is_not_waited_for();
    a_dropped_connection_is_waited_for_until_it_is_back();
    a_wait_in_vain_is_not_repeated_until_the_host_answers();
    only_a_lost_connection_counts_as_lost();
    hosts_are_told_apart();
    return failures == 0 ? 0 : 1;
}
