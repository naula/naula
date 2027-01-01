# Providers

What each built-in provider reads, and what it was measured to answer. A capability a host does not offer is absent
from `describe` and answers REFUSED `unsupported_operation`; nothing fails silently.

## The release index, on GitHub, Gitea and Forgejo

`release_index(number, tag, asset)` reads the asset named `asset` of the release tagged `tag`, or of the latest
release when `tag` is NULL, and answers its bytes and the asset's `browser_download_url`, the address a file the index
lists by a relative address resolves against. naula names no asset itself: the caller says which one is the index.

- **The result is emptied first**, whenever its size covers the first shape, so a caller may release it after any
  failure. Then, before any request, it refuses a number of 0, a result struct smaller than its first shape, a missing
  asset name, and a tag that is empty or starts with `-` (`invalid_request`). A tag is sent encoded, `/` included.
- **The release answer is read as JavaScript reads it**: a duplicated key keeps its last value. The asset taken is the
  first of that name with a `browser_download_url`; one of the name without it is skipped.
- **The index is read up to 4 MiB**; a longer one is refused `answer_too_large`. The release answer is read up to
  256 KiB.
- **A 404** for the release or the asset is settled by looking the number up: gone is NOT_FOUND, still there is
  `missing_release` or `missing_index`. A release without the asset is `no_index_asset`. A host name that does not
  resolve is UNREACHABLE (`host_not_resolved`) and a timeout TIMED_OUT, as for every read.
- **The token goes to the host the home names and nowhere else.** The asset's bytes are read from an address naula
  builds on that host, never from the `browser_download_url` an answer carries, and a redirect to another host is
  followed without the token, as `intisy/download`, naula's transport, does for every GET: it follows redirects by
  hand on both stacks and sends Authorization only to the scheme, host and port the url names.

| Code | Meaning |
|---|---|
| `missing_release` | the repository is live and has no release of that tag, or no release at all |
| `missing_index` | the release lists the asset, and the host answers 404 for it while the repository is live |
| `no_index_asset` | the release has no asset of that name with a download address; the detail names it |
| `answer_too_large` | the index, or the release answer, is longer than is read |

**Known limit**: the API root is always `https://<host>/api/v3` for GitHub Enterprise and `https://<host>/api/v1` for
Gitea and Forgejo, built from the host the home names. A host that serves its API under another root is not supported.

## The files that run a repo's jobs

`ci_files(graph, files, count)` answers every file its host needs for the jobs of ci.json and asks no host. `ci_made` is the
pattern those files are named by, `ci_protected` the names at a repo's top no job may write below, which a provider
without a writer states too. GitHub has a writer; Gitea and Forgejo have none yet and protect `.gitea`, `.forgejo` and
`.github`, which they read as well.

- **The job that runs the repo's programs may only read**, and holds no login by the time one starts: the checkout keeps
  none, and only the step that asks for naula is given the token, which it hands to `gh` alone. The runner's own memory still holds it, so its rights
  are the limit.
- **Only a second job may write**, and it runs `naula ci commit` alone. It builds naula itself and takes nothing from the
  first but the files.
- **Every job runs `naula ci check` first**, before a program of the repo and before the handed files are there, so a made
  file or a `ci.resolved.json` changed by hand ends it. A job with `use` reaches the workflow's repo there without a login,
  so that repo has to be public.
- **No command and no path of ci.json stands in the file.** The job's name, naula's commit and the schedule do, each held
  to a few characters (`ci-text-unsafe`) and quoted, so none can become YAML, an expression or shell.
- **Each action is pinned by its commit**, with the version beside it, and naula is asked for by its number. A
  host serves the commit of a stranger's pull request from the repo's own address, so both jobs also ask that naula's
  commit stands on its `development` branch, and end where the answer is anything else.
- **GitHub**: one file `naula-<job>.yml` for each job, run once on a machine GitHub hosts for each of its `systems`
  (`MACHINES` in `src/provider_github_ci.c`), none of which ends another. Jobs that `needs` ties together share the
  file of the first, each with a condition for its own starts. `minutes` limits the step that runs the commands, and the
  job gets 30 more for the steps around it, since it would else end after 360. A machine GitHub hosts gives no job more
  than 360, whatever the file says. Runs of a job with `writes` wait for each other on one branch, and a
  newer one replaces one that still waits; other jobs run at once, since each of their runs says something of its own
  commit. A push to the default branch is asked for with a condition, since a
  trigger takes no expression, so a push to another branch shows the job as skipped. `development` is that name.

## Writes, on every provider

`create`, `rename`, `transfer`, `archive` and `write_metadata` are appended to the provider interface and read only
when a provider's size covers them (`naula_provider_offers_writes`); the registry keeps a plugin's own size, so a
plugin of the first shape offers none. GitHub, Gitea and Forgejo offer all of them and `read_metadata`; `web` offers
none. Nothing here has been sent to a real host: every write is tested against the loopback fixture only, and the
live proof (plan task 20) is the first real write.

- **Before any request**, a write refuses a missing token (`token_needed`) and a name or account that is not a
  plain name of at most 100 characters or that starts with `-` (`invalid_request`).
- **A write is never redirected.** download follows redirects for GET only; any other method answers its 3xx as
  a status, refused `redirected`, so a body and its token never reach an address the home does not name. A git push
  follows none either (`naula_git_push`), whatever git's configuration says of it.
- **A 404 on a write** is settled by looking the number up: gone is NOT_FOUND, still there is `not_permitted` (the
  token lacks admin rights), and on Gitea and Forgejo a repository renamed between the lookup and the write is
  `repository_changed`.
- **A name the host refuses**: 409 on `create` or `rename` is `name_taken`; 422 is `refused_by_validation`, since
  download keeps no body of a refused answer and a 422 can mean a taken name, a reserved one (Gitea) or another
  validation failure.
- **`create`** first asks whether the account is an org (`GET orgs/{account}`); if not, it creates under the token's
  user only when `GET user` answers that same login, and is refused `account_not_writable` otherwise, so a
  repository is never created under the token's user in place of the account named. It always sends `private`:
  true unless the metadata's `settings.visibility` is `public`, so a repository is never public before its file says
  so, and a visibility that is neither is refused `invalid_request` before any request, as `write_metadata` refuses
  it. The caller writes the rest of the metadata with `write_metadata`. An answer under another account or name is
  refused `created_elsewhere`.
- **`write_metadata`** sends only the members whose bit is in `present`, and answers in `applied` what it wrote,
  also when it fails part way. A member counts as written only when the repository the PATCH answers shows it as
  sent, so a member a host takes without error and ignores is not reported applied; GitHub's topics are compared with
  the list its PUT answers, and Gitea's are taken on its 204, which carries none. `settings` maps `visibility` to
  `private`, `defaultBranch` to `default_branch`, `issues` to `has_issues` and `wiki` to `has_wiki`; a setting the
  host lacks is left out, and `settings` counts as written only when one of its settings was sent and every sent one
  shows. A host without topics leaves `topics` out of `applied`.

| Code | Meaning |
|---|---|
| `token_needed` | a write was asked without a token |
| `invalid_request` | an account, name, metadata or visibility naula will not send |
| `redirected` | the host answered a write with a redirect, which is never followed |
| `not_permitted` | a 404 on a write while the repository is live: the token lacks the rights |
| `repository_changed` | Gitea and Forgejo: the names changed between the lookup and the write (a 404, or the 307 Gitea answers for an old name); run it again once the rename has settled |
| `wrote_another_repository` | Gitea and Forgejo: the write's answer carries another number, so another repository took the name in between and was written; the detail names both numbers and the name to repair |
| `name_taken` | 409 on `create` or `rename` |
| `refused_by_validation` | 422 on `create` or `rename`: the name may be taken or reserved |
| `rename_not_applied` | the rename's answer does not carry the new name |
| `archive_not_applied` | the archive's answer does not say archived |
| `transfer_refused` | 422 on `transfer`: the new owner is missing, refuses, or holds that name |
| `account_not_writable` | `create` under an account that is neither an org nor the token's user |
| `created_elsewhere` | `create` answered with another account or name |
| `number_mismatch` | GitHub answered a write by number with another repository |

## Accounts, on every provider

`account_role`, `create_account` and `rename_account` are appended after the writes and read only when the provider's
`size` covers `rename_account` (`naula_provider_offers_accounts`); `describe` answers `NAULA_OP_ACCOUNT_ROLE`,
`NAULA_OP_CREATE_ACCOUNT` and `NAULA_OP_RENAME_ACCOUNT` for what the host offers, and a call it lacks is refused
`unsupported_operation`. Each call needs a token and refuses an account that is not a plain name before any
request. `account_role` counts the token's own user as owned. What each host offers, measured 2026-12-03 from the
documentation alone (no live call made, no account created or renamed):

| | GitHub (github.com) | Gitea | Forgejo |
|---|---|---|---|
| `account_role` | `GET user`, then `GET user/memberships/orgs/{org}` (`state` `active` and `role` `admin` is owner, `member` a member, anything else none; a 404 for an org he is not in), then `GET users/{account}` to tell none from absent | `GET user`, `GET orgs/{org}`, then `GET users/{login}/orgs/{org}/permissions` (`is_owner` is owner; `is_admin`, `can_write` or `can_create_repository` a member), from Gitea 1.16 (go-gitea/gitea#17232); `GET users/{account}` tells a user from an absent account | the same routes |
| `create_account` | **absent**: the REST reference for organizations has no create route; `POST admin/organizations` is a GitHub Enterprise Server site-admin route | `POST orgs` with `username`, 201; the host's default visibility is kept, since a private org hides even its public repos | the same route (present at Forgejo 9.0 and 10.0, measured in its router) |
| `rename_account` | **absent**: `PATCH orgs/{org}` takes no `login`; `PATCH admin/organizations/{org}` with `login` is a GitHub Enterprise Server site-admin route | `POST orgs/{org}/rename` with `new_name`, 204, from Gitea 1.24 (go-gitea/gitea#33303) | the same route from Forgejo 11.0 (forgejo/forgejo#6763, the week's cherry pick of #33303); codeberg.org's 17.0 lists it |

Sources: docs.github.com/en/rest/orgs/orgs and /orgs/members, docs.github.com/en/enterprise-server@latest/rest/enterprise-admin/orgs,
docs.gitea.com/api (rename-org, org-create, org-get-user-permissions), the merged pull requests named, Forgejo's
`routers/api/v1/api.go` on its v9.0, v10.0 and v11.0 branches, and codeberg.org/swagger.v1.json.

- **Forgejo states the Gitea API it carries as 1.22** (`17.0.0+gitea-1.22.0`) even where it has the 1.24 rename route,
  so no version decides `rename_account`: a 404 from `POST orgs/{org}/rename` while `GET orgs/{org}` answers is a
  host without the route, refused `unsupported_operation`, and naula reports the move `account-rename-unsupported`.
- **On GitHub an org rename is `"transfer"` or a rename by hand**, as spec 7.4's assumption said: `describe` answers
  `NAULA_OP_ACCOUNT_ROLE` alone of the three, and `create_account` and `rename_account` refuse
  `unsupported_operation` with the fix to do it on the website.

## The facts of a repo, on every provider

Every `lookup` and every entry of `list_repos` carries what the host states of the repo beside its names: `description`,
`language`, `topics`, `is_fork`, `visibility` and `size_bytes`. No request is added for them. Each is stated, absent (the
host says there is none) or unread (the answer that would tell was not had or not understood), asked with
`naula_repository_fact_state`, and one that is not stated has no value.

| | GitHub | Gitea and Forgejo |
|---|---|---|
| `description` | `description`, null for none | `description`, the empty text for none |
| `language` | `language`, null for none | `language`, the empty text for none, **and for every repo in `GET repositories/{id}`**: unread there |
| `topics` | `topics`, `[]` for none | `topics`, null or `[]` for none, from Gitea 1.23 and Forgejo 8; before, only `GET repos/{owner}/{repo}/topics` tells them: unread |
| `is_fork` | `fork`, never null | the same |
| `visibility` | `private`, never null, and `visibility` where it is there | `private`, `internal` and the owner's `visibility` |
| `size_bytes` | `size`, "in kilobytes", calculated hourly and 0 for a repo just created | `size`, the bytes divided by 1024 and cut, LFS included |

- **An empty description or language is absent on every host**, as null is, so a repo without one reads alike everywhere.
- **A member of another type than documented is unread**, and refuses nothing: a null or a number for `private`, a size
  that is negative, broken or above 2^53 - 1 steps, a topic that is no text. A NUL or bytes that are no UTF-8 anywhere in an
  answer refuse the answer whole, as for every answer.
- **A missing `description`, `language` or `topics`** is absent in a lookup and unread in a listing, since GitHub's
  definition of a listed repository (`minimal-repository`) lets it lack them, where a lookup tells them.
- **A missing `fork`, `private` or `size` is unread everywhere.** Every repo is a fork or not, private or not and of some
  size, so there is no repo without one, and a gap taken for "none" would make a private repo look like a public one.
- GitHub does not say whether its kilobyte is 1000 or 1024 bytes; naula counts 1024, as Gitea does.
- **`visibility` is public only for a repo anybody sees without signing in.** On Gitea and Forgejo a repo states
  `"private": false` too where only the members of its org see it (`internal` is true) or only whoever is signed in (its
  owner's `visibility` is `limited`); on GitHub Enterprise `visibility` says `internal`. Each of these counts as private,
  and where one of the members that would tell cannot be read, the fact is unread.
- **`complete_facts`** asks for what those answers leave unread: on Gitea and Forgejo `GET repos/{owner}/{repo}`, which must
  answer the repo's own number (`repository_changed` otherwise), and before it the topics route where they are unread too,
  so one request for a repo or two. GitHub has none, as a lookup tells all. No other call sends these.
- **A provider built before the facts keeps working with all of them unread**: nobody asked its host, and absent would
  say that a private repo is none. Its lists hold shorter elements, which a registry made to remember or rehearse reads by
  the `size` each states.
- A rehearsal shows the description, topics and visibility it was told to write; a repo it made has no language and no
  size yet, both unread.

Read on 2026-12-19: GitHub's OpenAPI description 1.1.4 (github/rest-api-description, `minimal-repository`, `repository` and
`full-repository`) and docs.github.com/en/rest/repos/repos; codeberg.org/swagger.v1.json (17.0.0+gitea-1.22.0) and
gitea.com/swagger.v1.json (`Repository`); `services/convert/repository.go`, `routers/api/v1/repo/repo.go` (`GetByID` loads
no attributes, `Get` does), `routers/api/v1/user/repo.go` and `models/repo/repo.go` of go-gitea/gitea at v1.20.0, v1.22.0,
v1.23.0 and main, and of forgejo/forgejo at v7.0, v11.0 and its newest, which loads the language by number too. No live
repository was asked.

## Public facts, on GitHub

`public_reader`, appended after `listing_may_hide`, holds five calls with a context of their own
(`naula_provider_offers_facts`, `NAULA_OP_PUBLIC_FACTS`). They answer what anyone may read, whatever the token sees;
[facts.md](facts.md) says what is made of them. Gitea, Forgejo and `web` leave it NULL.

| call | GitHub |
|---|---|
| `account` | `GET users/{name}`; for an organization `GET orgs/{name}`, which alone has its description, and at once where the caller knows the kind |
| `memberships` | `GET users/{name}/orgs`, "only lists public memberships, regardless of authentication"; never `GET user/orgs`, which lists the hidden ones |
| `repositories` | `GET users/{name}/repos`, which lists public ones alone, or `GET orgs/{name}/repos?type=public`; each repo still says who may read it, and the caller goes by that |
| `releases` | `GET repositories/{id}/releases`. "Only users with push access will receive listings for draft releases", so a draft is dropped and a release that does not say is refused |
| `lookup` | `GET repositories/{id}`, the provider's own `lookup`, never remembered: whether a repo is still public |

- **A fact the answer does not hold is not stated**, and never read as empty or 0. A text of spaces alone reads as none.
- **A list is whole or refused.** It goes on while `Link` names a page with `rel="next"`, also after one that is not full.
  Every page but the last is read again and compared by the items' numbers and who may read them; a list that moved is
  `listing_changed`, as a listing of an account's repositories is. More than 100 pages are refused `too_many_repositories`,
  `too_many_organizations` or `too_many_releases`.
- A page of releases is read up to 32 MiB, since each carries its notes and every file.
- They are never remembered, so a run that remembers answers hands out the same reader. A dry run offers none, since none
  gathers facts.

Read on docs.github.com, API version 2022-11-28, on 2026-12-30: the pages for organizations, repositories and releases.

## The file that runs jobs, on every provider

No host has a writer of it yet. Whoever adds one sees to it that the machine has a folder for naula's cache: a job with
`writes` takes its lock there, and `naula ci run` refuses it as `no-cache-folder` where neither `NAULA_CACHE` nor the user's
folder is set (`HOME` or `XDG_CACHE_HOME`, on Windows `LOCALAPPDATA`). GitHub's own machines set `HOME`; a runner started as a service or in a bare container may not, and there the
file sets `NAULA_CACHE` to a folder of the runner that is not in the checkout.

## A commit's checks, on every provider

`read_checks` and `rerun` are appended after the account calls and offered only when the provider's `size` covers `rerun`
(`naula_provider_offers_checks`). The registry gives a smaller provider two calls that refuse `unsupported_operation`.
`describe` answers `NAULA_OP_READ_CHECKS` and `NAULA_OP_RERUN` for what the host offers; `web` offers neither.

- **`read_checks` takes a whole commit id**, 40 or 64 lowercase hex, and refuses anything else `invalid_request` before any
  request: GitHub answers a shortened id with no runs, which would read as a commit without CI.
- **The answer is whole or refused.** A list the token may not read, a page out of shape or a run that does not name the
  commit refuses everything read so far, so a missing part is never taken for a pass.
- **Names**: a check with number 0 is `app/<slug>/<name>` or `status/<context>` on GitHub, so two reporters of one name stay
  two checks. Gitea and Forgejo hold statuses alone and keep the context. Where one name still comes twice, both are
  answered, and a judge must take the worst.
- **It is never remembered**, neither by a run's memo nor by a rehearsal. A host whose budget is spent still answers
  `rate_limited` from the memo. A rehearsed `rerun` sends nothing.
- **States.** `success` is passed, `skipped` and GitHub's `neutral` skipped, anything not ended running, and everything else
  failed, a state naula does not know among them. Gitea's `warning` is failed, as Gitea's own combined state counts it.

| | GitHub | Gitea and Forgejo |
|---|---|---|
| `read_checks` | `GET repositories/{id}/actions/runs?head_sha=`, one check for each run; `GET .../commits/{sha}/check-suites`, then `GET .../check-suites/{suite}/check-runs?filter=latest` for each that holds any and is not of the app `github-actions`; `GET .../commits/{sha}/status` | `GET repos/{owner}/{repo}/commits/{sha}/status`, one check for each context, its number 0 |
| pages | 100 an answer, or 10 where 100 are more than is read, until as many came as the first page states | 50 an answer, until one is empty |
| unclaimed | `GET .../actions/runs/{run}/jobs?filter=latest`, asked only for a run that ended `failure` | not told apart |
| `rerun` | `POST .../actions/runs/{run}/rerun-failed-jobs`, 201 | **absent** |

| Code | Meaning |
|---|---|
| `forbidden` | a 403 with budget to spare; on GitHub the fix names the permission, Actions, Checks or Commit statuses |
| `missing_commit_or_ref` | the repository is live and does not hold the commit |
| `missing_run` | GitHub: a run was deleted between the list and its jobs |
| `not_permitted` | `rerun` answered 404 while the repository is live |
| `checks-incomplete` | GitHub: a list came out shorter than its first page states, never read the same twice in a row in three reads, or holds more than is read: 1000 runs, GitHub's own limit, or 10000 of anything else, naula's |
| `missing_check_suite` | GitHub: a suite was deleted between the list and its check runs |
| `too_many_checks` | Gitea and Forgejo: more pages than are read |
| `checks_moving` | Gitea and Forgejo: the statuses changed during each of three reads |

**GitHub**, measured 2026-12-16 on `naula/naula` and `vercel/next.js`:

- The runs answer each run once, as its latest attempt. Its `path` may carry `@<ref>`, which is cut. Runs for
  `pull_request` and `pull_request_target` are left out, since they test a merge and not the commit.
- A job no machine took is cancelled after 15 minutes with `runner_id` 0, and its run ends `failure`. Such a run is
  unclaimed when that is true of every job that is not success, skipped or neutral, and of at least one. A skipped job has
  `runner_id` null. A run somebody cancelled first has the same job and ends `cancelled` (`cli/cli` run 34473891330), so
  `cancelled`, `timed_out`, `action_required` and any word naula does not know are failed without asking for the jobs.
- **GitHub answers the newest 1000 runs of a commit and no more**, its first page stating more (2500 for
  `jxeeno/nsw-service-alerts-historical` at c6ba14b) and page 11 stating 0. Past 1000 the runs are asked for again with
  `event=push`, the only runs a verdict counts. Past 1000 of those it is `checks-incomplete`.
- **The check runs of a commit are those of its newest 1000 suites**, and the list states no more than it answers: 1000 for
  that commit of 16450 suites, which the list of suites states and answers to its last page, oldest first. Every workflow
  run is a suite, so the check runs are read by suite. Each installed app has an empty suite, which is not asked for.
  naula stops at 10000 suites (1000 where a page had to be made smaller) and refuses that commit; a schedule every five
  minutes gets there in 35 days, and a push, whose commit starts with none, ends it.
- An item that changes between two pages moves past the reader; the statuses of `python/cpython` came oldest first, and so
  do check runs, where one requested again comes back at the end under a new id. So a list of more than one page is read
  until two readings in a row hold the same, three times at most.
- A page is read up to 8 MiB. The largest check run seen in ten busy repositories was 23 KB and the largest page of 100
  2.2 MB, but GitHub's reference allows 65535 characters each of `summary` and `text`, 13 MB for a hundred. Ten fit
  whatever they hold.
- A commit the repository lacks is answered 200 with no runs and 200 with no statuses; only the check suites refuse it
  (422).
- A check run or status of another reporter names no event, so it counts as speaking for the commit (`is_push`).
- `rerun` was not sent to a real repository by naula; the 201 was measured by hand.

**Gitea and Forgejo**, measured 2026-12-16 on `codeberg.org` with anonymous reads, and read in go-gitea/gitea at `v1.20.0`:

- The route is older than the minimum host (in `api.go` at `v1.9.0`). `limit` is clamped, and `total_count` counts the
  page alone.
- A commit the repository lacks is answered 200 with `statuses` null, as one without checks is, so without any status the
  commit itself is read.
- A context ends in the event, `testing / lint (push)`. `is_push` is whether it ends in `(push)`, which is cut from the
  name. The rest is the workflow's name and the job, never the workflow's file.
- Forgejo's `target_url` is a path on the host, answered as a whole address.
- Gitea before 1.25 and Forgejo to 11.0 post a skipped job as `success` with the description `Has been skipped`, which is
  answered as skipped (read in their sources, 2026-12-17).
- **A verdict looks for workflow files in the folders a host reads by default**: the first that exists of `.gitea/workflows`
  and `.github/workflows`, on Forgejo `.forgejo/workflows` before both. Gitea from 1.26 lets its administrator name others
  (`WORKFLOW_DIRS`) and does not tell a caller. On such a host naula sees no workflow file, and a commit without any status
  reads as one without CI.
- **Only the newest status of a context is answered**, so of two jobs posted under one name the later hides the earlier.
  Where two workflow files state one name, or could, a green job under it is no pass. Two jobs of one file with the same
  `name:` collide in the same way, and naula does not read jobs: there a red one can stay hidden behind the other's green.
  Give the jobs of a file different names.
- The list is ordered by the newest status, so a context that reports between two pages can move past the reader. One
  answered twice shows it; the list is then read again, three times at most, and refused `checks_moving` after that.

## GitHub

`contains` reads `GET repositories/{id}/compare/{commit}...{ref}?per_page=1` and answers contained when `status` is
`ahead` or `identical`. A 404 on the compare reads the same as a repository that is gone, so the repository is looked up
by number: while it is live the 404 is refused `missing_commit_or_ref`, and only a 404 on that lookup answers NOT_FOUND.
It is never read as "not contained", which the identity check would act on. A ref starting with `-` is refused before
any request, as Gitea and Forgejo refuse it, so both providers refuse the same inputs.

`read_file` reads `GET repositories/{id}/contents/{path}?ref=` and looks the number up after it. `read_known_file` is the
same without that lookup, for a run that already looked the number up: the route is by number, so no other repository can
answer it. A 404 is settled by a fresh lookup in both. Gitea and Forgejo read by owner and name and so offer none.

`commit` reads `GET repositories/{id}/commits/{ref}`, `ref` a branch or a whole commit, and answers its `sha`, its first
parent and how many parents it has; a 404 or a 422 on a live repository is refused `missing_commit_or_ref`. Custody
reads a version's tip and walks first parents with it (spec 5.3), so it replaces the parent count this table held.

Every write but `create` goes to the repository's number, the route GitHub itself redirects a renamed repository to,
so a write never reaches a repository that took the old name. That route is undocumented (spec section 9, known
limits) and measured for reads only; whether GitHub takes a write on it is first shown by the live proof.

| Operation | Endpoint |
|---|---|
| `create` | `POST orgs/{account}/repos` or `POST user/repos` with `name` and `private`; the probe measured on 2026-11-26: `GET orgs/github` 200, `GET orgs/octocat` (a user) 404 |
| `rename` | `PATCH repositories/{id}` with `name`; the answer must carry the new name |
| `transfer` | `POST repositories/{id}/transfer` with `new_owner`; 422 is `transfer_refused` |
| `archive` | `PATCH repositories/{id}` with `archived: true`; the answer must say archived |
| `read_metadata` | `GET repositories/{id}`: `description`, `homepage`, `topics`, `private`, `default_branch`, `has_issues`, `has_wiki`, every one present in the anonymous answer for 1296269 on 2026-11-26 |
| `write_metadata` | `PATCH repositories/{id}` with the members above, then `PUT repositories/{id}/topics` with `names` |
| `list_repos` | `GET orgs/{account}/repos`, else for a user `GET user/repos?affiliation=owner&sort=created&direction=asc` when `GET user` answers that login for the token, else `GET users/{account}/repos`; see below |
| `release_index` | `GET repositories/{id}/releases/latest` or `releases/tags/{tag}`, then the asset by `GET repositories/{id}/releases/assets/{asset id}` with `Accept: application/octet-stream`; measured anonymously on 2026-11-26 for `cli/cli` (212613049): both by number, and the asset route answers 302 to `release-assets.githubusercontent.com`, which is followed without the token |

`release_index` needs no lookup afterwards: every route it reads is by number, the asset's included.

**A user's private repositories** are in no answer of `GET users/{account}/repos`, which "lists public repositories for
the specified user" whoever asks (docs.github.com/en/rest/repos/repos; on 2026-12-16 it answered 26 of 39 to the
account's own token, and `user/repos?affiliation=owner` all 39). So a listing with a person's token asks `GET user` once
an account is no org, and only another person's account is then listed from `users/{account}/repos`. A token that starts
with `ghs_` is an app's installation token, a CI job's included: it belongs to no person, so it is not asked and gets the
public ones as before. Any answer of `GET user` but a user fails the listing: a 403 there may be a secondary rate limit,
which GitHub may send with budget left and no `Retry-After`. A token of the account itself whose `X-OAuth-Scopes` lacks
`repo` is refused `listing_incomplete`.

**What a token may hide**: `listing_may_hide` answers 1 for a token that states no scopes (a fine-grained or an
installation token) or states them without `repo`, since GitHub lists only the repositories it may see and never says
that others exist. It says what the token hides of its own person's repositories; that only an account's owner sees all of
it is the caller's rule, by `account_role`. Where either says no, `naula repos` calls its list incomplete, and a layout
removes nothing for being absent from it. Gitea and Forgejo tell nothing of a token's limits, so neither offers it: an
owner's token limited to public repositories, or on Forgejo to some, lists those as if they were all (**known limit**).

**Pages are counted by place**, so a repository deleted or made while a listing is read can move another onto a page
already read. `user/repos` is read oldest first, and once a listing of more than one page is read every page before its
last is read again: one whose numbers differ refuses the listing, `listing_changed`.

**A 403 on `user/memberships/orgs/{org}`** is `not_permitted`, which no waiting changes, only for a token that states no scopes or
none the route takes (`read:org`, `write:org`, `admin:org`, `repo`, `user`, from its `X-Accepted-OAuth-Scopes` on
2026-12-17). For any other it stays `forbidden`. Neither names a role, so neither is ever read as "not the owner".

**GitHub's secondary rate limit** may be a 403 that leaves budget. `Retry-After`, or a message naming a "secondary rate
limit" ("abuse detection" in older ones), makes it `rate_limited`; naula reads at most 2 KiB of what a 403 says.

## Gitea and Forgejo

One module, `src/provider_gitea.c`, answers both words from one route table. Measured on 2026-11-25 against
codeberg.org (Forgejo 17.0.0-121, API of Gitea 1.22.0) by reading its `swagger.v1.json` and anonymous GETs of the
public repo `Codeberg/pages-server`. Nothing was created or changed. The API sends no version header, so none is sent;
only `Accept: application/json`.

| Operation | Endpoint | Measured |
|---|---|---|
| `lookup(number)` | `GET repositories/{id}` | 401 for an anonymous caller, even for a number that does not exist, so anonymous lookup is off in `describe` and a gone repo reads as "token needed" until a token is given |
| `find(account, name)` | `GET repos/{owner}/{repo}` | anonymous, 200 or 404; the answered owner and name are compared with the request, case-insensitively |
| `read_file` | `GET repos/{owner}/{repo}/raw/{path}?ref=` | anonymous, raw bytes, 404 for a missing file or ref |
| `contains` | `GET repos/{owner}/{repo}/commits?sha={commit}&not={ref}&limit=1&stat=false&verification=false&files=false` | the commits `commit` holds that `ref` lacks; see below |
| `commit` | `GET repos/{owner}/{repo}/git/commits/{ref}?stat=false&verification=false&files=false`, `ref` a branch or a commit | `sha`, and `parents` whose first is the first parent |
| version | `GET version` | `{"version":"17.0.0-121-39320c0+gitea-1.22.0"}` on Codeberg |
| fork parent | `parent.id` in the repository answer | present, null for a repo that is no fork |
| `list_repos` | `GET orgs/{org}/repos`, then `users/{user}/repos`, `limit` and `page` | `limit` is clamped to the host's `max_response_items` (50 on Codeberg), so pages are read until an empty one; a signed-in caller gets every private repository he may read from either route, so his own account is listed whole (`private := ctx.IsSigned` in `routers/api/v1/user/repo.go` at Gitea v1.20.0 and main, and in Forgejo's), unless his token is limited to public ones |
| `create` | `GET orgs/{account}`, else `GET user`; then `POST orgs/{account}/repos` or `POST user/repos` with `name` and `private` | the probe measured on 2026-11-26: `GET orgs/Codeberg` 200, a name that is no org 404; the `POST` not exercised, 409 is a taken name |
| `rename` | `PATCH repos/{owner}/{repo}` with `name` | in the API definition; not exercised, 422 is a taken (or reserved) name |
| `transfer` | `POST repos/{owner}/{repo}/transfer` with `new_owner` | in the API definition; not exercised, 202 with the repository |
| `archive` | `PATCH repos/{owner}/{repo}` with `archived` | in the API definition; not exercised |
| `read_metadata` | `GET repos/{owner}/{repo}` (`description`, `website`, `private`, `default_branch`, `has_issues`, `has_wiki`) and `GET repos/{owner}/{repo}/topics` | anonymous GETs on Codeberg on 2026-11-26 answer every member, and the topics as `{"topics": [...]}` |
| `write_metadata` | `PATCH repos/{owner}/{repo}` with those members, then `PUT repos/{owner}/{repo}/topics` with `topics` | in the API definition; not exercised, `PUT` answers 204 |
| `release_index` | `GET repos/{owner}/{repo}/releases/latest` or `releases/tags/{tag}`, then the asset's bytes from `https://{host}/attachments/{uuid}` | anonymous GETs of `forgejo/forgejo` on Codeberg on 2026-11-26: the release lists `assets[]` with `name`, `uuid` and `browser_download_url` (`https://codeberg.org/forgejo/forgejo/releases/download/{tag}/{name}`, by name), and `/attachments/{uuid}` answers the bytes with no redirect; a tag the repository lacks is 404 |

Gitea and Forgejo have no write route by number, so a write by name can land on another repository, and naula can
only keep that window short and say when it happened. A write looks the number up and reads the version, then looks
the number up again immediately before each request that writes (so `write_metadata`'s PATCH and PUT each have their
own), and writes to the names that last lookup answered. The window left is the time between that lookup and the
write. If inside it this repository is renamed and another repository is created under its old name, the write lands
on that other repository: its answer carries another number, and the write is refused `wrote_another_repository` with
both numbers and the name, so the person can check and repair it. A plain rename inside the window answers 307
(Gitea's redirect of an old name), which is never followed: the number is looked up again and the write is refused
`repository_changed`. `read_metadata` reads by the looked-up names and looks the number up again afterwards, as every
read does.

Every route except the number lookup is by owner and name, so each read looks the repository up by number first, builds
the route from the names it answers, and looks it up by number again afterwards. A repository renamed in between is
refused `repository_changed`, so bytes are never taken from another repository that holds the name. A 404 on a file,
commit, ref, release or asset is refused (`missing_file_or_ref`, `missing_commit`, `missing_commit_or_ref`,
`missing_release`, `missing_index`) while the repository is live and answers NOT_FOUND only once the lookup by number
says it is gone; it never becomes "not contained". `release_index` reads the release by the looked-up names, then the
asset's bytes by its `uuid` from the web root beside the API (`/api/v1` taken off), the one address Gitea serves an
asset at that is not by name, and looks the number up again after both.

### The minimum host: Gitea 1.20

`read_file`, `contains`, `commit`, `release_index` and every write read `GET version`, after the lookup by number, and refuse a
host older than Gitea 1.20 as `unsupported_operation`, with a fix naming the minimum. The lookup comes first so a
host that wants a token, or has lost the repository, answers that rather than its age. Forgejo from 7 on reports its own version with the Gitea it
carries after `+gitea-` (`7.0.0+gitea-1.22.0`), which is the part read; Gitea, and Forgejo before 7 (`1.21.11-1`), lead
with the Gitea version. A host that answers 404 for its version is refused the same way, never NOT_FOUND. What sets
the minimum, read from go-gitea/gitea on 2026-11-26:

| Relied on | First release | Source |
|---|---|---|
| `not` on `GET repos/{owner}/{repo}/commits` | 1.20.0 | #24409 "Add ability to specify '--not' from GetAllCommits", `routers/api/v1/repo/commits.go` at `v1.20.0` reads `not` and passes it to `CommitsByRange`; absent at `v1.19.0` |
| `stat`, `verification`, `files` on that list | 1.20.0 (`stat` since 1.18.0) | #24568 "Filters for GetAllCommits", #21337 for `stat` |
| `stat`, `verification`, `files` on `git/commits/{sha}` | 1.20.0 | #24613 "Filter get single commit" |
| `ref` on `GET repos/{owner}/{repo}/raw/{path}` | 1.14.0 | #14602 "Add support for ref parameter to get raw file API" |
| `GET repos/{owner}/{repo}/git/commits/{sha}` | before 1.10.0 | `routers/api/v1/api.go` at `v1.10.0` |
| `PATCH repos/{owner}/{repo}` with `name`, `description`, `website`, `private`, `has_issues`, `has_wiki`, `default_branch`, `archived` | 1.9.0 | #7006 "Adds API Endpoint for Repo Edit"; `EditRepoOption` in `modules/structs/repo.go` at `v1.9.0` carries every one, absent at `v1.8.0` |
| `GET` and `PUT repos/{owner}/{repo}/topics` | 1.10.0 | #7963 "Add API endpoint for accessing repo topics"; the `/topics` group in `api.go` at `v1.10.0`, absent at `v1.9.0` |
| `POST repos/{owner}/{repo}/transfer` with `new_owner` | 1.12.0 | #9947 "Add API endpoint for repo transfer"; in `api.go` at `v1.12.0`, absent at `v1.11.0` |
| `POST orgs/{org}/repos`, `POST user/repos`, `GET orgs/{org}`, `GET user` | before 1.8.0 | in `api.go` at `v1.8.0` |
| `GET repos/{owner}/{repo}/releases/latest` | 1.17.0 | `m.Combo("/latest").Get(repo.GetLatestRelease)` in `routers/api/v1/api.go` at `v1.17.0`, absent at `v1.16.0` |
| `GET repos/{owner}/{repo}/releases/tags/{tag}` | before 1.16.0 | `GetReleaseByTag` in `api.go` at `v1.16.0` |
| `GET /attachments/{uuid}` on the web root, and `uuid` in an asset | before 1.10.0 | `routers/routes/routes.go` and `modules/structs/attachment.go` at `v1.10.0` |

**Neither a write nor the release index raises the minimum**: the newest route either needs arrived in 1.17.0 (read
from go-gitea/gitea on 2026-11-26 with `gh api`), so 1.20 stays the one floor for the provider, and every call checks
it as a read does.

A host that ignores `not` answers the commit's whole history, which would read as "not contained"; a host that ignores
the three filters answers more than is read. Both are why the version is checked before either route is asked.

### How `contains` is decided

`commits?sha={commit}&not={ref}` lists the commits `commit` holds that `ref` lacks, the `git rev-list commit --not ref`
of the host. An empty list means the branch contains the commit. Measured on `Codeberg/pages-server` with `limit=1`:

| `sha` | `not` | Answer |
|---|---|---|
| an ancestor of `main` | `main` | 200 `[]` |
| the tip of `main` | `main` | 200 `[]` |
| `main` | an ancestor of `main` | 200, one commit |
| a commit on a diverged branch (`feat/redis-caching`) | `main` | 200, one commit |
| the tip of the unrelated `pages` branch, which has its own root | `main` | 200, one commit |
| a commit the repo does not hold | `main` | 404 `null`, refused `missing_commit_or_ref` |
| an ancestor of `main` | a branch that does not exist | 500, refused `unexpected_status` |
| `feat/redis-caching`'s tip | `feat%2Fredis-caching` | 200 `[]`, so a ref with a slash is sent encoded |

Unrelated histories need no tip check: no commit of the other history is reachable from the branch, so the list is
never empty. A ref starting with `-` is refused before any request, so it cannot read as an option to the host's git.
The answer is one commit at most, about 3 KB whatever the length of the history.

### Known limits

- A token is needed for every call that starts from a number, which is all of them but `find` and `list_repos`.
  `find` reaches a number without one, and the number is then asked for with a token.
- The version is read on every call that relies on it, not kept, since a provider is a constant shared by every caller.
- Whether `/attachments/{uuid}` takes the token for an asset of a private repository is unmeasured: only public
  assets were read. The token is sent there, to the host the home names.
- The tests record real Forgejo answers under `test/fixtures/forgejo` (the commit answer without `files` and `stats`;
  `commits_contained.json`, `commits_diverged.json` and `commits_unrelated.json` as the host sent them;
  `release.json`, the latest release of `forgejo/forgejo`, cut to three assets and without `author` and `body`, as
  GitHub's `release.json` is the latest of `cli/cli`). The one live test, `provider_network_test`, carries the
  `network` label.

## Web

`naula_web_document(domain, hex)` reads `https://<domain>/.well-known/repo-identity/<hex>.json` and returns its bytes
when the document is an object with an `id` naming that same `git:<hex>` and a `homes` list. The `web` provider
supports no `NAULA_OP_` operation, since a domain has no number to look up.

- Only a 404 answers NOT_FOUND (dead, spec section 7.3). A domain that does not resolve answers UNREACHABLE, refused
  `host_not_resolved` with the network fix, and a timeout answers TIMED_OUT: neither says the domain is gone. Neither
  libcurl's `CURLE_COULDNT_RESOLVE_HOST` nor WinHTTP's 12007 tells an authoritative NXDOMAIN from an offline machine
  or a blocked resolver, and reading it as dead would let whoever answers one DNS query silence a home that disowns a
  copy. download still marks the case in `download_answer.host_unresolved`, which only picks the refusal code.
- A home whose host download refuses before sending (a byte past ASCII, or an address spelled as a number such as
  `2130706433`, which a resolver reads as 127.0.0.1) answers UNREACHABLE, refused `unreachable` with download's detail,
  and no request is sent.
- A document for another id is refused `document_for_another_id`; one that is not an identity document is MALFORMED.

## Nothing local orders a re-registration

When an account is deleted and registered again, the repository made there has a new number. A consumer with its
own record refuses that number as `number-changed`. Two of an id's records can also disagree on an account's number,
when one consumer's first contact took the new repository. Nothing on the machine says which number is the genuine
one:

- Numbers do not order it. GitHub does not document its repository ids as sequential, and a repository transferred
  into the re-registered account keeps its older, lower number; Gitea and Forgejo number a repository when it is made,
  which a transfer keeps too.
- Confirmation times do not order it. A record written while the clock was behind carries early times, and a clock
  behind now cannot tell a future time from a forged one.

So a lineage that disagrees on an account's number is never settled by naula: the session's `accept_number` is asked,
once in a run for each number the lineage holds that differs from the one found, and without a yes to every one the
home that lists the account is refused `number-disputed`. A `web` home has no number and is never asked about.
