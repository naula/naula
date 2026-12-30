# facts.json

What a host says to anyone of some accounts and their repos, in one file, for a program a job starts. That program then
needs no login, no network and no knowledge of the host. naula writes the file (`src/cli/facts.h`) and knows nothing of what
is made from it. Its form is [schema/facts.schema.json](../schema/facts.schema.json), and every file the tests make is held
to it.

## What is asked

| part | meaning |
|---|---|
| accounts | whose facts, in the order they are written. The first is the one the file is about |
| memberships | also the organizations each of these persons shows to anyone, by name |
| release topic | the releases of the repos with this topic. Without one, of none |

## What stands in it

- `format` 1, `measured` (the day in UTC) and `accounts`.
- An account: `name`, `kind` (`person` or `organization`), `address`, `title`, `description`, `memberships` for a person
  where they were asked for, and `repos`.
- A repo: `name`, `address`, `visibility` (always `public`), `archived`, `fork`, `topics`, `description` and `stars`; with
  the release topic also `downloads`, over all files of all releases, and `releases`.
- A release: `version` (its tag), `day`, `early` (a pre-release) and `address`.

**Three things are never mixed up.** `null`, `0` or an empty list: the host was asked and there is none. A member that is
missing: it was not asked for. `{ "unread": "<reason>" }`: it could not be read. The reason is a code such as `unexpected_status`
or `not_stated`, so the file stays the same for the same facts; the whole reason is on the error output.

**The same facts give the same bytes**, in whatever order the host answers: asked accounts as they were asked, then the
organizations, the repos and the topics by name, the releases by the moment they were published, the newest first.

## What never stands in it

Whatever login is used, the file holds only what anyone may read:

- a repo the host does not state to be public. A private or internal one is left out without a word; those that do not say
  are counted on the error output. Only a repo with releases, or whose releases could not be read, is asked for
  again after that, and left out if it is no longer public; everything else is as of the listing;
- a membership its person does not show;
- a draft of a release.

The error output may stand in a public log, so it names only what was asked for and what the host states to be public, and no
organization that could not be read.

## When something cannot be read

- **An asked account**: nothing is written, since the file has no place for an account without a kind and an address.
- **An account answers under another name**, as a renamed one does: the file holds the name that answered, also in the
  `memberships`, and the error output says so.
- **An organization a person is in**: the `memberships` are unread. The file never names a membership whose account it does
  not hold, and never lacks one without a word, so this holds for an organization the host answers with `not_found` too.
- **Whether a repo is still public, after its releases were read**: the `repos` of that account are unread.
- **A count is over 2^53-1**, the largest that JSON says exactly: it is unread, `too_large` for the sum of the downloads.
- **The request budget is spent** (`rate_limited`): the run stops at that request, is refused with the host and the time its
  budget resets, and writes nothing.
- **Anything else**: that one fact is unread, and the rest is written. A 5xx is not repeated.

A run that is refused leaves an older `facts.json` in the folder as it was, and its message says so.

## What it costs

| asked | requests to GitHub |
|---|---|
| a person | 1, and 1 for the memberships |
| an organization a person is in | 1 |
| an organization asked by name | 2, since only the second answer has its description |
| the repos of an account | 1 for up to 99 |
| the releases of a repo | 1 for up to 99, and 1 to see that the repo is still public, unless it has none |

A longer list takes one request for each page and one more for each page before the last: these are read twice, since an item
added or deleted meanwhile moves the others and one could be missed without a word. A list ends where the host names no next
page and the page is not full.

A person in 5 organizations with 120 repos among the 6 accounts takes **13 requests and two for each repo with the release
topic that has releases**, so 49 with three such repos in each account.

GitHub gives a job 1,000 requests an hour. **Without a login, as on a laptop, it gives 60 for each address**, shared with
everything else that asks from there. A person takes 3, each organization 2 and each repo with releases of the topic 2, so
60 cover that person with 5 organizations and up to 23 such repos, or with 10 organizations and up to 18, whatever the number of
other repos while no account has 100. A larger one is refused `rate_limited` and needs a login; so does a second run in the
same hour that does not fit in what the first left.

## Limits

- Only the provider for GitHub answers facts. Gitea, Forgejo and a home that is a domain are refused
  `unsupported_operation`.
- The file is at most 16 MiB (`facts-too-large`).
