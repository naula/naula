# facts.json

What a host says to anyone of some accounts and their repos, in one file, for a program a job starts. That program then
needs no login, no network and no knowledge of the host. naula writes the file (`src/cli/facts.h`) and knows nothing of what
is made from it.

## What is asked

| part | meaning |
|---|---|
| accounts | whose facts, in the order they are written. The first is the one the file is about |
| memberships | also the organizations each of these persons shows to anyone, by name |
| left out | organizations that are then not read, and named in no list of memberships |
| release topic | the releases of the repos with this topic. Without one, of none |

## What stands in it

- `format` 1, `measured` (the day in UTC) and `accounts`.
- An account: `name`, `kind` (`person` or `organization`), `address`, `title`, `description`, `memberships` for a person
  where they were asked for, and `repos`.
- A repo: `name`, `address`, `visibility` (always `public`), `archived`, `fork`, `topics`, `description` and `stars`; with
  the release topic also `downloads`, over all files of all releases, and `releases`.
- A release: `version` (its tag), `day`, `early` (a pre-release) and `address`.

**Three things are never mixed up.** `null`, `0` or an empty list: the host was asked and there is none. A member that is
missing: it was not asked for. `{ "unread": "<reason>" }`: it could not be read. The reason is a code such as `rate_limited`
or `not_stated`, so the file stays the same for the same facts; the whole reason is on the error output.

**The same facts give the same bytes**, in whatever order the host answers: asked accounts as they were asked, then the
organizations, the repos and the topics by name, the releases by the moment they were published, the newest first.

## What never stands in it

Whatever login is used, the file holds only what anyone may read:

- a repo the host does not state to be public. A private or internal one is left out without a word. One that does not say
  is left out too, and the error output says how many, not which;
- a membership its person does not show;
- a draft of a release.

## When something cannot be read

- **An asked account**: nothing is written, since the file has no place for an account without a kind and an address.
- **An organization a person is in**: the `memberships` are unread. The file never names a membership whose account it does
  not hold. One the host says does not exist (404) leaves the list, and the error output says so.
- **Anything else**: that one fact is unread, and the rest is written.
- A host whose request budget is spent is asked nothing more in that run. A 5xx is not repeated.

## What it costs

| asked | requests to GitHub |
|---|---|
| a person | 1, and 1 for the memberships |
| an organization a person is in | 1 |
| an organization asked by name | 2, since only the second answer has its description |
| the repos of an account | 1 for up to 99 |
| the releases of a repo | 1 for up to 99 |

A list of 100 or more takes one request for each page of 100 and one more for each full page: these are read twice, since an
item added or deleted meanwhile moves the others and one could be missed without a word.

A person in 5 organizations with 120 repos among the 6 accounts takes **13 requests and one for each repo with the release
topic**, so 31 with three such repos in each account. GitHub gives a job 1,000 an hour, and 60 without a login.

## Limits

- Only the provider for GitHub answers facts. Gitea, Forgejo and a home that is a domain are refused
  `unsupported_operation`.
- The file is at most 16 MiB (`facts-too-large`).
