A repo lists what it depends on in its file `repo.json`: each entry has an id that never changes, a place to look first
and the exact commit. `naula siblings` checks them all out into the folder `siblings/`, also when one of them has a new
name or a new owner by now.

It also shows which checkouts below a folder hold work that is only on this disk, moves dependencies to the newest
commit that passed its tests, and lays out all repos of an organization in one folder.

## Part of

- [naula/workflows](https://github.com/naula/workflows) runs naula in GitHub Actions, before a repo is built and tested.
- The repos of [spisor](https://github.com/spisor), [forebay](https://github.com/forebay) and
  [weivel](https://github.com/weivel) need it to be built.

## State

It works, and the organizations above are built with it. It has no release yet, so you build it yourself.

## Build

You need git 2.24 or newer, CMake 3.19 or newer and a C compiler. naula builds on
[intisy/download](https://github.com/intisy/download), which has to be put in place by hand this once: `<commit>` is the
one `repo.json` names for `siblings/download`.

```
git clone https://github.com/naula/naula
cd naula
git clone https://github.com/intisy/download siblings/download
git -C siblings/download checkout <commit>
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DNAULA_TESTS=OFF
cmake --build build --config Release
```

Both programs, `naula` and `git-remote-naula`, are now in `build/bin`, on Windows in `build/bin/Release`; add that
folder to your `PATH`. `naula help` lists every command.

naula asks GitHub about each repo. It uses the login git has stored for `github.com`; without one GitHub answers only 60
questions an hour.

## Test

With naula on the `PATH`:

```
naula siblings
cmake -S . -B build-test -DCMAKE_BUILD_TYPE=Debug
cmake --build build-test --config Debug
ctest --test-dir build-test --output-on-failure -C Debug
```

There are over 800 tests, and on Windows they take most of an hour.

## Docs

- [docs/providers.md](docs/providers.md): what GitHub, Gitea and Forgejo answer, as measured.
- [docs/standards.md](docs/standards.md): the standards a repo can state that it follows, and how they are checked.
- [docs/facts.md](docs/facts.md): the public facts of accounts and repos naula writes into one file for a program.

## Reference

The rest is for people who work on this repository or build on it.

## What this is

A C library and command line that lays out, identifies and renames git repos from one name.

- **Status and refusal** (`naula/status.h`): `naula_status` and the size-prefixed `naula_refusal`, which carries a
  stable `code`, a `detail` and a `fix` sentence. `NAULA_NOT_FOUND` is the only answer that says a home is dead.
- **One allocator** (`naula/memory.h`): every allocation in shipped code goes through `naula_memory_allocate` and its
  family. `naula` carries no allocator itself: each final binary links exactly one of `naula_allocator` and the
  test-only `naula_allocator_counting`, and the configure refuses a plain `malloc` anywhere else in `src/`.
- **Strict JSON** (`naula/json.h`): `naula_json_parse` reads bytes only as JSON itself does (well-formed UTF-8, JSON's
  grammar, no NUL, no deeper nesting than cJSON reads) and tells `NAULA_MALFORMED` from `NAULA_OUT_OF_MEMORY`, never
  one for the other. It keeps a duplicated key as often as it is written, so the repo file reader refuses one;
  `naula_json_parse_keeping_last_value` keeps its first position and last value, as JavaScript's `JSON.parse` does.
  The copy of the bytes it reads and a value it drops are overwritten before they are freed, since the bytes may hold
  a secret; the tree it answers is the caller's to overwrite. `naula_json_is_valid_utf8` and `naula_json_is_grammar`
  are the two checks alone.
- **Ids and places** (`naula/id.h`, `naula/home.h`): `naula_id_parse` reads `git:<hex>` or `local:<name>` with
  path segments, and `naula_id_is_valid` answers the same question without allocating. `naula_place_parse` reads a
  place, and `naula_place_text` writes it in its normal form, hosts and domains lowercased and GitHub's own host left out.
  In `repo.json` (format 4) every place is an object: `{ url, number }`, `{ url, domain }` or `{ url }`. `url` is a plain
  https or ssh git address, refused with a login, a query, an encoded control character or any other transport in it,
  and in any second spelling (an empty, `.`, `..` or `~` segment, `.git.git`, a character encoded that needs it not),
  which would hide a repo from the question whether it is private. A refusal never repeats it. One list names a
  number, a domain and an address once each. An address never tells two places apart, so the cache's key of a
  reference does not
  change with it. The two formats before, whose places were text, are read in past commits and in the files other repos
  serve, never as a repo's own file (`repo-file-format-past`).
- **What an address is believed for**: the bytes of a pinned commit, which the commit itself proves, so a pin is taken
  from the first address that serves it and no host is asked. A stranger's address serves a stranger's commit just as
  well, so where a number resolves, `check` and every command that writes the file ask the confirmed home for the pin
  too: one it has on none of its branches is an error (`commit-not-on-home`), and one that could not be checked is
  said to be so, with what kept it from that (`pin-unchecked`). `update` leaves such an entry as it is written, names
  it, ends with 1 and goes on with the others; `add` judges the entry it adds and warns of the rest. A pin every
  address answers for and none holds is an error (`pin-not-held`), and a warning while one is silent (`pin-unserved`).
  It is never believed for what is newest: that takes a number its provider confirms, or a person's yes to one commit
  (`--accept-commit`). Two addresses that agree prove nothing, since one stranger can hold both.
- **Providers** (`naula/provider.h`): GitHub, Gitea and Forgejo are built in, and a plugin adds a word. Each reads a
  repository by its number, including `release_index`, the named asset of its latest or tagged release with the address
  that release offers it at. `read_checks` answers what CI says of a whole commit id: each workflow run at its latest
  attempt on GitHub, each status context on Gitea and Forgejo, and what any other reporter said, told apart as running,
  passed, failed, skipped and, on GitHub, unclaimed (no machine took the job). `rerun` starts a run's failed jobs again,
  on GitHub alone. What each host was measured to answer is in `docs/providers.md`.
  Every lookup and listing also carries the facts a host states of a repo (`description`, `language`, `topics`, `is_fork`,
  `visibility`, `size_bytes`), each stated, absent or unread (`naula_repository_fact_state`), so silence never reads as an
  empty text, 0 or false. Gitea and Forgejo leave the language open in a lookup by number; a listing tells it, and
  `complete_facts` asks for it alone.
  `list_repos` with a credential for the listed account itself answers every repo it owns, the private ones of a personal
  account included, or refuses; with another's credential or none, what the host shows them.
  So `check` run with a person's own token reads the private repos of his account too, and its findings can name them: in
  a public CI log, run it with the job's token, which sees public ones only.
  A host's spent request budget is `rate_limited`, naming when it resets: naula asks its transport, `intisy/download`,
  for `X-RateLimit-Remaining`, `X-RateLimit-Reset` and `Retry-After` by name and reads what a 403 says, so one with no
  budget left, or of GitHub's secondary limit, is told from one refusing the token (`forbidden`).
  The command line remembers, for one run, every lookup, find, account role and file a host answered, and takes a repo a
  listing told all of (`is_whole`) as looked up; a listing with a gap (a missing `private` or `archived`, a fork without
  its parent) is no answer to a lookup. A listing is asked again, so an org move's preflight sees the account fresh, and
  so are a commit's checks and whatever a host did not answer or does not have, a name nobody holds among it. Every
  answer is forgotten at any write through a provider (`naula_providers_forget` for a git push, which none carries), and
  again before a real run looks up where a repo is for a write to it, or plans an org's move. A dry run's rehearsed
  writes forget nothing: they stand above what the hosts answered. A real run also forgets, before each repo, every fetch,
  every file read by branch and every lookup a listing answered (`naula_providers_forget_passing`), and reads the
  metadata it compares; a dry run keeps them and compares with what the lookup told. A host that answered `rate_limited`
  is asked nothing more in that run (a settled sync of a two-repo org asks 11 questions, its dry run 9). A declaring
  repo whose file could not be read is `home-unheard`, never `not-an-org`.
  A host that answered in this run and is then out of reach is waited for up to two minutes, by every read together, and
  said once (`src/cli/host_patience.h`); after that each read is made a single time. One never heard is not waited for,
  a write is never repeated, and the library alone never waits.
- **The resolver** (`naula/resolve.h`, `naula/session.h`, `naula/history.h`): from a dependency's `{ id, at }` to the
  homes that speak for that id. Trust starts at the numbers `at` holds, never at a name, and the answer is the homes
  custody admits at the true tip. An id is the first-parent root of the tip a home serves, at first contact too: a
  home whose first-parent root is another, as a repo that merged the id's history in, is `not-in-history`. The
  command line and the helper ask git for the root in one call; the installer, which reads history one request per
  commit and cannot afford that walk, trusts a parentless id the tip holds (the first-contact limit). Two numbers of
  one provider account serving one id are both `id-contested` and the answer is refused: neither is admitted on that
  ground and custody never follows either to a newer tip. A home whose host name differs from the true version's
  `name` has its account asked for that name, and another number serving the id there makes both contested; one
  number whose name changed stays `rename-pending`. The cache keeps one record per normalised `at`, named by its
  full sha256 and stating that `at`, and reads nothing another consumer wrote except, for an `at` with no record yet,
  its lineage: the records that confirmed a place both `at`s name. A record confirms nothing on its own: it refuses a
  number other than the one an account was confirmed at, starts the search only when every place of `at` answered
  gone, and answers offline. A run that confirms nothing never
  demotes a home. Records are never removed: nothing collects old ones yet. Only a definite answer in the run that
  heard it (a 404 by number, a provider that is not installed) counts a home as gone, so a timeout or an unresolved
  host never lets a copy past the home that would disown it. A home on a provider that is not installed is
  `dead-skipped`, and a refusal it decides names "install a plugin that provides a resolver" as its `fix`.
- **Placements and sub-orgs** (`naula/org.h`, `src/org`): an org's first `accounts` entry per provider and host is where
  its repos live, and `naula_homes_derive` gives a repo those homes. A sub-org whose name is taken on a provider says
  `"in": "parent"` there and its repos live in the nearest ancestor's own account (a `suborgs` entry's such placement
  that states no account reads as the parent's account there); only the parent's own file grants that
  (`placement-unauthorized` anywhere else), and a `suborgs` entry with no account lives wholly in its parent.
  `naula_org_member_of` says which sub-org a repo of the parent is: a home in an account only one sub-org holds wins,
  then exactly one `members` list (two lists, or an id two repos share, is `member-contested`), then the parent; a
  listed repo homed outside the tree is `member-elsewhere` and one served where its sub-org does not place it is
  `member-misplaced`, both notes that move nothing. Dropping a repo from a list drops only the sub-org's level of its
  chain. `naula_org_names_check` refuses one name twice across a parent and the sub-orgs inside it
  (`name-taken-in-parent`). The layout puts a repo a sub-org's membership gives it in that sub-org's folder, whichever
  account it is served from, and one repo homed in a shared account and in the sub-org's own is laid out once. `check` applies a listed repo's sub-org naming beneath its org's and looks its name up in the
  accounts of the parts sharing a parent's account, an id two repos of those accounts share counting as contested;
  `naula sync` derives the homes of a repo whose true file states none from the org that places the account serving it,
  never from a `members` list, so membership never moves a served repo; `naula new <sub-org> <name>` creates the repo where
  the sub-org places it and lists its id in the parent's `members`; `naula sync` names a repo found in an account only
  one sub-org holds as `member-proposed`, with the `naula org commit` that lists it, and never commits it;
  `naula adopt <sub-org>` lists the adopted repo's id the same way `new` does.
  A sub-org entry's own account (a placement not `"in": "parent"`, and no account its parent names) is held by the
  layout and by `naula sync`'s writes, and a repo served there derives its homes from that entry, only once a run
  accepted a change that adds or changes it against the applied state: `--accept-account` naming it, `--accept-org`,
  or a listed key's signature, applied by `naula sync` or the helper; the change's `org-change-pending` names every one
  of those accounts, the list never cut short, and a run that cannot build it refuses rather than accept unseen ones. One the applied state named from the start, as at trust on first use, is never held by accepting another
  change. The root records each such account beside the org's applied state in the secrets place, keyed by the
  declaring repo, the sub-org's name and the account, in the step that records that applied state, so a run failing
  in between records nothing; it holds that account for that sub-org alone, never for another org or sub-org naming it,
  and it is dropped once an applied state no longer places that sub-org there. The repos a toggle moved so stay held
  with no `memberOf` written by hand. Owning an account never holds it for a sub-org entry.
- **Which accounts an org holds** (`naula/layout.h`, `src/cli/owned_account.c`): of the accounts its file lists, the
  one its declaring repo is an admitted home in at its true tip, and an extra one on either of two grounds: a repo
  homed there names the org with `memberOf`, or the credential in use is an owner (`account_role`) of that account and
  of the account of every home the declaring file states or custody admits. The second is for an account whose repos
  are all archived, since an archived repo can be given no `memberOf`. The file's word alone holds nothing
  (`account-not-owned`), so a stranger's org listing an account of the person's captures none of it. Ownership is the
  weakest ground: an org whose declaring repo is homed there, or that an unarchived repo there names, wins over it
  whether or not the root holds that org (a copy names none), and two held orgs owning one account hold neither
  (`member-of-contested`). An account one of the org's own `suborgs` entries lists too is held for neither by
  ownership, since the entry waits for its acceptance. Ownership decides the layout (`init`, `hold`, `sync`, the helper)
  and `repos`, never what `check` finds, since a CI job's token is no owner's.
- **A listing proves a repo's absence only to the account's owner** (`cli_listing_doubt_of`): it is whole where the
  credential in use owns the account (`account_role`, asked once for each account and run) and states no limit on what
  it sees. Any other may hide repos: one made with no credential, with another person's or a member's, with one that
  states a limit or no scopes (a fine-grained GitHub token), on a provider without roles, or where the host named no
  role. The run goes on and says so once for each account (`listing-may-hide`): it unlinks nothing for missing from
  that listing, calls no checkout `orphaned-checkout`, holds no account by ownership, and carries no org move out of the
  account; the note of a waiting move lists what was seen and says that it may not be all. A move whose old account
  lists nothing to take may be made already, by the org's owner, whose account no one else lists whole: it counts as
  made, with the warning `org-move-unproven`, unless a number this root knows still answers there, is silent or
  refused, or is not shown to the limited token of that account's own owner. A
  listing is asked only about the org whose folder a link or checkout is in, by the accounts that org names, so
  another person's org keeps nothing of his own. A checkout whose repo it cannot find is the note `repo-may-be-hidden`
  and fails no run. Its link stays in the way of an org folder or a new
  repo of that name, which is then told why (`path-occupied`), until an owner's credential is used or the link is
  removed by hand.
- **Only a definite answer lets go of an account held by ownership**: the host naming the credential no owner of it, or
  of an account its org is declared from, a repo there naming another org, or an org file that lists it no more. Both
  owners are asked for only where a held org lists the account and nothing else confirms it. Where the host refuses the
  question (a 403), tells no roles, or the credential is limited or missing, no org holds the account that run, a rival
  that does own it included, and no link or checkout laid out from it goes or moves (`warning owner-untold`, once).
  Silence (a timeout, an unreachable host, a rate limit, GitHub's secondary one included) and a silent home of the
  declaring repo do the same where nothing of the account is laid out (`warning owner-unheard`), and where something is
  they refuse the run `repos-unread` (`owner-unheard`, naming the account) before any link, clone or file is touched.
- **An account held by ownership is laid out and never written to**: `sync` names it once as `account-layout-only`,
  with how many of its repos keep what their host shows, brings every other repo on, and exits 1. A repo whose file asks
  for a new home there, or to move there, is named on its own with what it asks (`home-unaccepted`). `--accept-home`
  with that account lets it write there; a repo whose file states no homes needs them stated, or a `memberOf` in a repo
  there.
- **Who else this trusts** (a limit of the ownership ground): whoever can push to an org's declaring repo can list an
  account of the person who owns that org. A root that applied the org before waits for his acceptance of the new
  account, but a first `init` or `hold` trusts the tip it finds, and `repos` has no gate, so that account's repos, the
  names of private ones included, can then be laid out or listed under that org. Hold only an org whose pushers he
  trusts.
- **Updating** (`update`): every dependency, or those named, moves to the newest commit of its development branch that
  passed its CI, its `at` names every admitted home that is not private, an address its number no longer answers is
  replaced (`readdress`), and an entry copied from a dependency's own file becomes a name in
  that one's `nested`. It looks from the true tip back along first parents, at 50 commits at most and at none that does
  not hold the commit pinned now. Every home that serves the true tip may answer, each on its own development branch, and
  one that says passed is enough, though the line then names where another says failed. It counts the commits of the
  branch's own line, a merge as one, and says how many newer ones did not pass and, by the gravest answer, why the newest
  did not. It takes a true tip without CI only where the commit pinned now has none either, and one no home's host says
  anything of, and says so. It writes `repo.json` and commits nothing. A dependency with no
  number a provider of this build confirms moves only to a commit named with `--accept-commit`, in full, that one of its
  addresses serves with the pin in its history; a yes nothing asked for is refused (`commit-not-offered`), as is every one
  for a dependency whose number is gone while its address answers: someone else may hold the name. Left as they are,
  each with its reason: one
  `pinned` by a task, one named by url, one whose branch does not hold the commit pinned now, one of which nothing newer
  passed, one whose `nested` the commit that passed does not list, and one that is not on naula unless it is named. Left
  too, and the run ends red: one that passed at no home while a home could not be read or was not heard at all (one that
  is gone does not count), and one whose passing commit holds a `repo.json` naula cannot read though it reads the pinned
  commit's. A host whose request budget is spent is asked once, and what no other home answers for is left with that
  reason.
- **Whether a commit passed** (`src/cli/commit_checks.h`): each workflow a push to the development branch starts is judged
  by itself, from the files at that commit in the history already fetched, and a green run of a push of it on that commit
  counts, on whatever branch; a run of another event does not. A commit passed when every such workflow did and no other
  reporter speaks against it; else it is running, failed, unclaimed (no machine took a job) or untested. One where no push
  may start a workflow and no reporter spoke but neutral ones is without CI. What cannot be read is an error and never a
  verdict.
- **Updating many** (`update --chain`): shows in which order a change goes through the repos beneath the root, and writes
  nothing but the cache; with `--land` it then carries it out, as the next point says. The folders, found as `status` finds
  them, say only which repos there are, and the branch checked out says nothing at all: every remote is asked, and each
  repo one of them serves is an entry, resolved by the id its home has, each place apart so a fork is told from its
  original, and its file is read at its true tip. A clone none of whose remotes can have a repo.json, as its newest commit
  there is here without one, is passed over without a request to the host's API. A chain
  is the repos named, by folder, name or id, with all that depend on them, or every repo. Only pins within it move: to the
  newest commit of a starting repo that passed its CI, to the commit a repo of an earlier step will land, which is not
  known yet, and to the newest that passed of one an earlier run landed, known by its moving a pin within the chain that
  the commit pinned now does not. No repo goes ahead of one it needs, and what is not known holds back: a dependency finds a repo that could not
  be read by its id, or by a home its `at` names. `left out` are the repos not to touch:
  one that could not be read, a silent home of it or a format 1 file included, one whose own pin could not be weighed, one
  whose CI no push to an update branch starts at the home that serves its true tip, one of which a task holds every pin that
  would move, and whatever waits for one of these or for one that would fail. `held` are the pins a task keeps in a repo
  that lands or would fail; `not moved` every other dependency that is behind, copied, beside its branch, named by url or not known in
  full, with the `naula update` for it where there is one; `would fail` what `check` would refuse in a file once its known
  pins moved, whose repo is not started. An archived repo takes no commit, so it is passed over and counted, named in
  `--json`, and is a dependency like any outside one, unless another home of it still takes them. A folder whose `.git` git cannot read is a
  warning. Everything is sorted by name. `--json` holds the same. Exit 1 where something could not be read. A cycle is
  refused.
- **Landing** (`update --chain --land`, `src/cli/chain_land.h`): each repo, once all it needs has landed, gets its pins
  moved on a branch `naula-update/<12 hex>` of its home (`src/cli/chain_prepare.h`), and its working branch, the one
  custody reads, moves to that commit by a plain push once the CI passed for it there. Nothing is ever forced or deleted.
  Right before that push the home is asked once more that its working branch is still the one custody reads and neither
  moved nor went; git itself refuses one that moves in the exchange that is left, while a `development` made or deleted in
  it goes unseen. What to do with a repo is one pure function of what the last look found (`chain_decide`): a failed run
  is run again once, one no machine took as often as the time allows, a run has ten minutes to appear and three hours to
  answer, and only a commit that passed lands. All that waits is looked at once a minute, each time with nothing
  remembered; a host that does not answer is waited for within the three hours and said once, and one that names a time is
  asked nothing before it. Where the working branch or the update branch moved meanwhile the repo is started on again,
  three times at most; a deleted update branch stops it, as does a push its host refuses three times. After the first stop
  nothing new starts and what waits is finished. CI that ran on the update branch and skipped every job there can never
  answer: the repo ends left out with its branch kept, what needs it waits, and nothing else stops. A job's own `if` on
  the branch is not read beforehand, so the plan cannot say so; a workflow whose `on` starts it for the working branch
  alone is named in the plan as `answers only after landing`, with what its run said at the end. The machine's sleep
  counts for none of the times, a budget is waited for an hour at most before it is asked for again, and a home that does
  not show yet what landed there is asked again. A commit another run landed counts as landed, and one a person put the
  pins in is pinned once it passed. Nothing is stored: a run that ended in whatever way, a kill included, is gone on from
  by the next, which finds each repo as a branch that waits or as a commit that landed. A second landing on one root is
  refused `chain-running`. Each event is a line with its time, or an object of its own in `--json`, the plan first and the
  summary last, which names for every repo of the plan one end: landed, current, failed, unanswered, not reached, would
  fail or left out, and of each landed commit what its run on the working branch said by then. Exit 0 and `whole` only
  when everything was read and everything planned landed; `unread` says what was not. A reader of the output that goes
  away stops nothing and is answered `output-closed`.
- **Running a project's jobs** (`ci`, `src/cli/ci_file.h`): `ci.json`, at the top of the repo or in `.naula/`, never in both (`ci-file-twice`), names each job, what starts it,
  its commands as lists of words no shell reads and, in `writes`, the files it may leave behind; a command may also be an
  object with `run`, the variables it sees in `env`, never PATH, and the `systems` it runs on. A job's own `systems` name
  what a git host runs it on, one machine each, linux-x64 without them and only one where it has `writes`; `ci run` runs it on
  any. The command `naula` is the program that runs the job, never one of PATH, so a job has the naula ci.json pins.
  `push` names `default`, `development` or both, or `any` alone for every branch. `needs` names jobs that have to end well in
  the same run first; what starts a job has to start each of those too, since it would else never run. `history: true` says that its
  commands read the whole history, so a host fetches it and `ci run` refuses a clone that holds a part (`ci-history-cut`).
  `login: "read"` gives its commands the host's login as `NAULA_CI_LOGIN`, one that can only read, for a host that answers
  more to who is logged in; no other job's commands see a login, and here they see the variable where it is set.
  `marks` names jobs as whose checks the commit this one makes is marked on the host, for a branch that takes no commit
  without them: beside `writes` naula runs each on what the job wrote, before it is handed over, and beside `promote` each
  has to be one of `needs`, as the merge holds what they judged. The commit stands under `refs/promotion/<commit>` while
  it is marked. A marked job runs on one system and writes nothing. Where the branch moved on while the files were made, the
  commit stands on a tip that was judged by itself, and the two are not judged together again.
  `siblings: true` has naula place the
  dependencies of repo.json before the first command; `ci fetch` does that alone, so a host gives it a
  login and then `ci run --offline` none. The home of a shared workflow is asked by `ci check`, which a host gives the login
  too; it notes the commit of the id it confirmed (`<cache>/ci/<hash>.confirmed`), and `--offline` takes that commit alone,
  judged once more against what was fetched. `tools` names programs the job needs with one exact version each, as `"tools": { "node": "24.23.0", "jdk": "21.0.13.1+2" }`: naula places them before the
  first command and its commands find them before any other, and a JDK as `JAVA_HOME` too. It takes only versions it pins
  (`src/cli/ci_tool_pins.c`, each archive of a system by its vendor's address and sha256), of `node`, `jdk` (Eclipse
  Temurin), `cmake` and `python`; `24`, `lts` or a version without a pin for a system of the job is refused when ci.json is
  read, with the versions there are. Another tool joins as lines of that table and its name in both schemas. An archive is
  unpacked by the system's own tar once its bytes have the sha256, into `tools` of naula's cache under a name of its hash,
  where later runs find it; nothing there is removed by itself. On a host `ci fetch` places
  them where the job has `siblings` or a `source`, as it then runs with `--offline`, and else its own `ci run`, without a login. Running it on a system the version is not pinned for is `ci-tool-not-here`, with `--offline`
  one that is not in the cache `ci-tool-not-fetched`, and an address that serves other bytes `ci-tool-not-the-pinned`. `does` in place of `run` is
  what naula does by itself, `check`: on a host `naula check` of the pushed change, with the whole history, the tip before and a
  login no command of the repo is given, and with `ci run` the same check of the clone; or `promote`, which needs a test and starts
  on development or by a person alone. A job named as one with
  `writes` and `-commit` behind is refused, since a host's commit job has that name.
  In `.naula/` jobs may also stand in `workflows/<name>.json`, each file `{ "jobs": { ... } }` (`src/cli/ci_workflows.h`): all
  of them are one list with those of ci.json, a job needs one of another file by its name, and a name stands once
  (`ci-job-twice`). The naula and the shared workflows stay in ci.json, so a version is raised in one place.
  `schema/ci.schema.json` describes it, a file of `workflows` as its `definitions/workflow`, and a member it does not know is refused. A `*` in `writes` stands for characters
  of one name, never a `/`, and names only paths of letters, digits, `.`, `_` and `-`. No job may write what says what runs
  (ci.json, ci.resolved.json, repo.json, `.gitlab-ci.yml`, anything below `.naula` and `.git` and what each built-in provider protects,
  in any case of letters), and one with `writes` never runs on a pull request. A file holds at most 200 jobs.
  `ci run <job>` runs it here, its output shown as it comes, and ends with the exit code of the first command that
  fails, which it names (in hex for a crash on Windows). On POSIX SIGINT, SIGTERM and SIGHUP are passed on to the command,
  and naula ends once it has. For a job with `writes` naula reads every file git tracks or does not ignore before and
  after the job, its bytes, its kind and whether its owner may run it (`src/cli/ci_changes.h`), and refuses a changed file
  `writes` does not name, a named one that is missing, ignored by git, a link or a folder. What git tracks and ignores is
  asked before the job; after it no git runs, so no setting, index, filter, hook or ignore file the job left plays a part,
  and before it git is kept from starting what an earlier job named in the repo's config (`src/cli/ci_git.h`). Where git's
  versions read an ignore rule differently, a file counts as ignored only if both would ignore it.
  It commits nothing and writes nothing into the git folder. `--files <new folder>` also copies the files `writes` names
  there, with the commit the job started from and the list of those it left as they were. It refuses to start where a
  committed file a `*` names is not checked out (`ci-file-not-checked-out`), as in a sparse checkout, since that would look
  like one the job removed, or where a file `writes` names is not as the commit has it (`ci-file-changed-before`), since what
  an earlier run or a person left there could not be told from the job's work. The bytes are compared (`src/cli/ci_clean.h`),
  so no mark in the index hides one, and no filter is started: a file one with a program converts is refused as
  `ci-file-filtered` where its bytes are not the commit's, as with LFS. A repo without a commit is `ci-no-commit`, one whose
  commit is lost `ci-commit-missing`; a lost branch file looks to git like no commit. On Windows naula asks git for long
  paths, but `core.longpaths=false` in the person's own git config wins over that, so a file whose path is too long is then
  refused with git's words before the job. One run at a time in a checkout, else `ci-busy`; the lock lies in naula's
  cache, so two users of one checkout do not see each other's.
  Not seen: a file git ignored before the job, what lies outside the repo or inside `.git` (a job that commits moves HEAD),
  what a program the job left running writes later, an empty folder, an alternate stream of a file on Windows, and of a repo
  or submodule inside this one anything but its files. A file nobody can read or that is gone once listed is refused as
  `ci-file-unreadable`, a name Windows takes for another (`x.`, `nul`) as `ci-name-unsafe` unless git ignores it, and a
  folder more than 1,000 levels down as `ci-folder-too-deep`. The two readings took about 2 seconds for 3,200 files of
  6 MB and 9 for 30,000 files of 590 MB, on Windows.
  On Windows a program is found as a person's shell finds it, so `npm` is npm.cmd and `./gradlew` the gradlew.bat
  beside it. Windows runs a batch file by its shell alone (`src/run_batch_windows.h`), so a word for one that holds any
  of `" % ! ^ & | < >` or a control character is refused with `run-batch-word`: no quoting holds for every batch file
  (CVE-2024-24576). A command sees no variable of the process that runs naula but PATH, the home, the temporary folder,
  the language, the time zone and, on Windows, those the system starts programs by and the
  place of what PowerShell knows of the modules (on a machine of GitHub each start takes 24 seconds without, 0.7 with it), with `CI=true` beside them
  (`src/cli/ci_environment.h`), so a host's token reaches none. What a person's login lets a program do on a laptop it
  can do there. A command that ends with 1 or 2 gives the same exit code as a refusal or a wrong call of naula; the
  line `<job> ended with <code>` tells it apart.
- **Starting git on Windows** (`src/run_git_windows.h`): the git.exe on PATH only starts the real one, and each start got a
  console of its own. naula starts the real one itself, without a console: 14 ms in place of 46 a start, and `status` over
  240 clones took 27 s in place of 37. Git starts its own programs without a window then, other programs would not, so
  they keep a hidden console.
- **Promoting** (`ci promote <job> --files <folder>`, `src/cli/ci_promote.h`): merges the checked out commit, which has to be on
  development, into the home's default branch and pushes that one merge, never by force. Files the `writes` of any job name stay
  as the default branch has them. A commit made on the default branch whose work the promoted one lacks ends it with
  `ci-default-branch-ahead`, since the merge would drop that work: it is carried once its patch is on development, or the
  files it changed are the same there. What came before the last promotion is not judged again.
- **Committing what a job made** (`ci commit <job> --files <folder>`, `src/cli/ci_commit.h`): takes that folder, which another
  machine may have made and nothing in is believed, and pushes one commit of the job's files to the default branch of
  `origin`. git works in a bare folder naula makes beside the files and removes (`ci_commit_git.h`), without the configuration,
  hooks, attributes and logins of the repo, the person and the machine; the checkout is asked only for ci.json and the
  address of its origin. Bytes are stored as they are, so a file the repo's attributes would convert (LFS, `ident`) is
  committed unconverted, and one the list says the job left alone is not committed; a list that contradicts the files is
  refused. It takes what a job with `use` writes from `ci.resolved.json` as it stands, so called by hand or from a host file
  written by hand it needs `naula ci check` before it, as the made files have it. It serves a git host's job alone:
  `NAULA_CI_AUTHOR` and `NAULA_CI_COMMITTER` (`name <mail>`) are needed, and `NAULA_CI_TOKEN`, with `NAULA_CI_USER`, is
  the login, sent to the host of an https origin alone and given only to a git that talks to it.
- **The files of a git host** (`ci write`, `ci check`): `ci write` makes what each kind of host the repo has a home on, at most 16, needs
  to run ci.json's jobs, `ci check` refuses a file that is not that byte for byte, but for the carriage returns of a
  Windows checkout, and names in one line the other files of that folder, which it does not judge. `minutes` holds for
  the commands of a job; on GitHub a machine it hosts never gives a job more than 360. A host whose provider has no
  `ci_files` ends both with `ci-no-writer` before the file of any host is written, and a file named like a written one that no job
  makes is refused, never removed. `docs/providers.md` says what a writer owes; `test/live/ci.md` lists what only the
  host itself can show.
- **A shared workflow** (`src/cli/ci_shared.h`, `schema/ci-shared.schema.json`): `shared` in ci.json names a file of
  another repo by id, commit, path and an `at` like a dependency's, and a job says `use` with its name instead of `run`, `writes`,
  `minutes` and `tools`. The file describes one job and its `inputs`, each a whole value of a kind (`word`, `words`, `commands`,
  `systems`, `number`, `version`) that `with` gives; it cannot say when it runs, take a right, or use another one. Besides texts
  its words may be `{ "source": "build/page" }`, a path in a checkout of its own repo at that commit, `{ "given":
  "processors" }`, and `{ "setting": "LISTS" }`, what the settings of the repo or its org hold under that name on the host
  (a variable, never a secret, since the log shows it), here the variable `NAULA_SETTING_LISTS`; without a value the job
  ends before its first command (`ci-setting-missing`). `ci write` puts what comes out into `ci.resolved.json`, to be committed, so a review of a new pin
  shows the commands it changes; `ci check` makes it again and compares. That file holds `run`, `writes`, `minutes` and `tools` of
  the jobs with `use` and nothing else: when they run, which commit is fetched and every other job `ci run` takes from
  ci.json, and it refuses a resolved form that says more or was made from another ci.json. Commands changed in it by hand
  only `ci check` sees, since `ci run` asks no other repo unless a command names a `source`: that is checked out fresh in
  naula's cache before the first command, since git may do afterwards what a command set up, and removed at the end.
  Every file in it arrives as committed, whatever its repo's `.gitattributes` says, so a `.bat` needs its CRLF in the commit.
  What it pins is run, so `ci write`, `ci check` and a `source` of `ci run` take its commit from the first
  confirmed home that serves the true tip, never from an address without a number, whatever an earlier run was told. A
  second home is not asked in its place, since an account someone took over could offer a commit there on a side branch,
  and which homes there are is never taken from the pinned commit. They refuse where that home has the commit on no branch
  (`commit-not-on-home`), where none answers (`home-unheard`, `true-tip-unreadable`) and where no address has a number
  (`ci-source-unconfirmed`), and name a home that was not heard.
  Everything that runs jobs reads them by `ci_graph_read` (`src/cli/ci_graph.h`).
- **What a person reads** (`cli_print_plain`): in text, `status`, `update --chain`, every refusal and what the layout
  commands say of a repo, a folder or a step print what came from a host, a repo, git or a path with `?` for each
  control character and change of direction. Other commands still hold lines that print a text as it is:
  `raw_printing.txt` names each, and `raw_printing_test` refuses a call of a printing function of C or the system that is
  not in it and does not show by its own text that it prints only words of the source and numbers. It reads calls and
  follows no text, so one handed to a function that prints it is seen where that function prints, not where it is called.
  `update --chain --json` escapes those characters.
- **Where a clone is from** (`cli_read_url`, the one reading of a remote's url): a remote of github.com or codeberg.org
  names its home over https, http, git and ssh, as `<scheme>://[user[:password]@]<host>[:port]/<account>/<name>` or
  `[user@]<host>:<account>/<name>`, with or without `.git` and a last slash, the host in any case. www.github.com,
  ssh.github.com (ssh alone, at port 443 too) and www.codeberg.org (web alone) are those hosts. A port the host does not
  serve git at, or a path that is not `<account>/<name>`, names no home, and a url git, curl and ssh could take for
  different hosts names none either. Every command reads a home by it; what naula fetches
  from and pushes to is the url the home's host gives. A url is shown without its user and password.
- **Nested dependencies**: a dependency's `nested` names the folders below its own `siblings` a build needs too, and `siblings`
  checks each out there at the commit the dependency's own repo.json pins, so no consumer copies a commit. A dependency only
  passed through, as `tool` in `tool/core`, is checked out nowhere, so its home is asked every time. A name not listed
  there is `nested-unknown`; `check` warns of an entry written inside another dependency (`dependency-copied`).
- **The secrets place** is spisor's S-51 file store under naula's own name: `NAULA_SECRETS` when it names an absolute
  folder, else `%LOCALAPPDATA%/naula` on Windows, `~/Library/Application Support/naula` on macOS, and
  `$XDG_STATE_HOME/naula` (taken only when absolute), else `~/.local/state/naula`, elsewhere. It holds `signers` (his
  public keys, one per line as ssh-keygen prints them), `applied/<sha256 of the root's key>/<hex>` (the commit of each
  declaring repo a root last applied; the key is the root's real folder, links and junctions resolved, folded to lower
  case on Windows, so another spelling of one root is that root), beside each `<hex>.accepted` (the sub-org accounts that
  root accepted of that org, one `<sub-org>\t<provider>[@<host>]:<account>` per line, absent for none), and the files
  naula writes from them for git. Nothing is read from it but these, and a record that cannot be read refuses
  (`applied-state-unreadable`, `accepted-state-unreadable`). A relative
  `NAULA_SECRETS` is refused (`secrets-place-invalid`). On POSIX the place is made with mode 0700 and refused
  (`secrets-place-unsafe`) while anyone but its owner may read it, and so is a `signers` file; on
  Windows it takes the ACL its parent passes on, as spisor's runtime does, which under `%LOCALAPPDATA%` admits only the
  user (with SYSTEM and administrators).
- **The org change gate** (`naula/org_change.h`, in `naula_git`): `naula_org_change_applicable` says whether a root may
  apply its org's declaring repo at its true tip. A tip whose history since the applied state changes no gated member
  (`name`, `accounts` and placements, `hold`, `rules`, `visibility`) applies; a change to `name` or accounts alone applies when the
  hosts already match, no placement was added or toggled, no account changed (a changed account on a kept placement
  counts as added, whatever its source account holds) and every account is owned; otherwise every commit that
  changes a gated member, merges judged against each parent, must verify with `git verify-commit` against an
  allowed-signers file naula writes from `signers`, with no global or system git configuration and the repository's
  signer and program keys overridden, and carry `Naula-Org: <id> <branch>`; else it is `org-change-pending` until
  `naula sync --accept-org <org>`. An applied state that is no ancestor of the tip waits the same way. `naula init` and
  `naula hold` record the tip they lay out as applied and print it (trust on first use; `init` for every org of the new
  root, `hold` for the one org it adds when the root has no applied state of it). Every layout run, `new`, `adopt
  <sub-org>` and the helper run the gate for every org the root holds, a sub-org declared by its own repo included,
  fetching each declaring repo's working branch into its own repo under `<cache>/org-gate/<hex>`, so no checkout is
  needed, and requiring the true tip on that branch; one it cannot fetch refuses the run (`org-gate-unread`, and `number-changed` with the way out for one moved by hand) rather
  than being trusted, and the helper then writes to no home but the one git pushes to. The gate keeps its own copy of
  each declaring repo's file at the commit it judged, and the whole run works from it, never from a tip that moved
  since. A pending org is laid out and written from its applied state's `accounts`, placements, `hold`, `rules` and
  `visibility`, beside the tip's `members`, `naming`, `projects`, `registries` and `incoming`; an org with no applied
  state yet holds nothing until accepted; `new` and `adopt <sub-org>` refuse while their org waits
  (`org-change-pending`). No home is derived while a change waits, and the tip is recorded once a run applies it, whatever repo that run
  refuses: only an org whose own move did not end keeps waiting.
  `--accept-org` names the org by its declaring repo's id or its applied name, never the tip's. No caller answers the hosts-match question yet (it needs
  `account_role`), so a change no listed key signed waits for an acceptance. `naula org commit <org>` is the only writer
  of the trailer: it commits the declaring repo's repo.json, refused when the change reaches past its `org` member,
  signed with his own git signing configuration onto its working branch, and with `<sub-org> <id>` first adds the id to
  that sub-org's `members`, refused (`org-commit-unclean`) unless the file equals HEAD's and nothing is staged, so the
  commit carries that one id alone; pushing it is his. `members` is ungated, so that commit is signed only where
  `signers` names a key and is otherwise made unsigned whatever git is set to do, and a failed commit puts the file
  back, whichever step failed. `new <sub-org>` runs every refusal of that commit before it creates anything, and when the
  commit still fails after the repo was made it refuses `members-unlisted`, naming the repo, its number and the
  `naula org commit` that finishes it: the checkout missing or
  unclean, the sub-org unknown to it, its working branch not checked out, and where it signs, a key git cannot sign
  with (`org-commit-unsignable`, found by signing an object no ref names).
- **The command line** (`naula`, `src/cli`): `init` makes a root of an org and lays nothing out; `hold`, `release`,
  `sync` and `clone` lay a root out from the orgs it holds; `resolve` prints the homes that speak for an id; `repos` lists an org's repos; `stamp` prints what a
  release is published under; `organize` writes the rules that place the repos and `where` says which one places a repo; `status` shows every checkout beneath a root with work only on this disk or out of date,
  whether or not naula laid it out, asking no host and writing nothing (its JSON codes are `status_code_text`'s); `check` is the gate a repo passes before a push;
  `siblings` checks every dependency out at its commit; `new`, `adopt`, `add` and `retire` are the writing half,
  below. It reads history with the `git` it runs under (2.24 or newer,
  refused below with the fix), fetching each home's history once a run into `<cache>/history`, and takes a host's token
  from `git credential fill`. Where only an id or a pinned commit is asked for, it fetches the commits alone, into a
  scratch repo of that home (`history/commits`); where custody is read, every commit, its trees and each version of
  `repo.json`, but no other file (`history/files`), which takes git 2.27. The trees name every version by its id, so
  one the home keeps back is missed. The repos an account lists are fetched so eight at a time, each store under a
  lock of its own; one that does not arrive is fetched again alone when its turn comes, within limits of its own, and
  refused then. A listed repo's own `repo.json` is read from that fetch; its host is asked only where the fetch does
  not say, as for a folder of that name. The whole history is fetched where a workflow or a checkout is taken out of
  it, and where less than it does not arrive complete, within a minute for the commits and three for the files; git never asks
  that home for an object it left out (`GIT_NO_LAZY_FETCH`, git 2.45; an older one asks until that time is over).
  Every git it runs has the variables that would point it at another repository, configuration or program (`GIT_DIR`,
  `GIT_CONFIG_*`, `GIT_EXEC_PATH`, `GIT_SSH` and the like) removed, so a hook or a
  CI step cannot point naula's git elsewhere. `GIT_CONFIG_GLOBAL` is among them: naula's git reads the user's own
  global configuration from where git looks by default (`~/.gitconfig`, or `git/config` under `XDG_CONFIG_HOME`), never
  from a file that variable names. One home's fetch is stopped and refused past 10 minutes (`fetch-too-slow`) or past
  1 GiB of history (`fetch-too-large`), however slowly the home trickles; `NAULA_FETCH_TIME_LIMIT_MS` and
  `NAULA_FETCH_BYTE_LIMIT` set other limits. A fetch stopped that way leaves none of git's temporary pack files
  (`tmp_pack_*`, `tmp_idx_*`) it wrote in `<cache>/history`: once its processes have all exited naula removes the
  ones that were not there before the fetch began, never another run's, and refuses `temporary-pack-held`, naming
  the file, when one stays held open. A fetch holds its scratch repo alone through an operating system lock on
  `<cache>/history/sha1.git.lock` (or `sha256.git.lock`), a file that stays in place and that the system unlocks when
  its holder ends, however it ends; another run waits up to three minutes, then refuses `cache-busy`. Exit 0 done,
  1 refused (code, detail and fix on standard error), 2 usage; `resolve` and `check` take `--json`. An acceptance the
  resolver asks for is never remembered: each run names it and `--accept-rewrite` or `--accept-number` grants it for
  that run.
- **Asking before the first write** (`src/cli/sync_ask.h`): `sync`, `hold`, `release` and `clone` run whole as a dry run
  first, say what they would write to the hosts, `.naula.json` and the disk, how large all new clones are and which is
  above 1 GB, and go on only on a yes (`not-confirmed` otherwise); with nothing to change they ask nothing. `--yes`
  leaves the showing and the question out, and a run without a terminal needs it (`yes-needed`). The root's lock is held
  from the showing to the end. The run after it plans anew and is held to what was shown: it refuses
  `changed-since-shown`, naming each difference, before it sends a write to a host or changes the root in a way that was
  not said, also where nothing was to change. Only what the disk does not hold yet is said and compared. A write that
  was shown and confirmed may already have been sent when a later difference stops the run. `--yes` shows nothing, so
  nothing is compared.
- **What a refused layout command leaves:** `init`, `hold`, `release`, `sync` and `clone` read every home first, and
  a repo of a held account that gets no definite answer (unreachable, refused, without its branch,
  with an invalid `repo.json`, unconfirmed) refuses the whole run as `repos-unread`, naming each, before any link,
  clone or file is touched, and so does a refused plan. A repo a home it lists disowns, or a fork
  of the repo holding its id, is a definite answer and skipped with a warning (`copy-skipped`), unless naula recorded a
  link for it, one carrying its name to a checkout of its id: then it refuses (`copy-linked`), since it may be our own
  repo with a mistake in its homes, whatever other repo holds the id. So a home that forges `disowned-by` against our
  own repo refuses the whole sync until our repo's homes are fixed: it fails closed, by design. An `id-contested` id is
  held, not the whole run: two numbers of one account serving it (the resolver refuses it so), or two repos of the run
  carrying it, laid out or skipped as copies, when naula recorded a link to its checkout, whatever its name. No repo of
  a held id is cloned, moved or linked, its links and checkout stay exactly as they are (never unlinked), it is named
  on standard error with both places, every other repo of the root is laid out as usual, and the run then refuses with
  `id-contested`, so a fork or copy of our id never takes our checkout or link. With no such link two repos of one id
  in different accounts are left where they are, none of them cloned (`id-collision`, saying how the
  one that is a fork takes an id of its own), and the plan never removes a recorded link to a
  checkout two repos' ids name. A repo custody cannot settle (its number answers an account its `repo.json` does not
  state, as after a move by hand, or its host went silent) is never taken for one with no home: its checkout and its
  link stay as they are, it is named `repo-unsettled` with what settles it, as its file and its host stand now, and
  everything else is laid out.
  A repo kept by `naula clone` is left the same way while none of its homes confirms it.
  To a root that already knew the repo, stating the new account settles nothing by itself, since the home is not
  admitted at the version before: the repo goes back on its host, and `naula sync` moves it where its `homes` say,
  stated before or after. A repo that never stated `homes` is admitted by its number and laid out where it now is. An unsettled repo others rest on, one that declares an
  org or whose `memberOf` goes unheard, refuses the run. A checkout in `repos/local-<12 hex>` goes back to its own
  folder, with its link, once custody settles its repo.
  **naula removes no clone**, in no command. A journal of an earlier naula that did is read where that run ended; one
  it left unfinished refuses every run (`journal-step-retired`), naming what to look at before that file is moved
  away, the memory bank too that stayed behind where the run stopped between a clone's move and its bank's (`note
  memory-bank-left`). An archived repo is cloned and laid out as any other, its link at `<org>/archive/<name>`.
  The only folders it takes away in a root are those a link it removed lay in, an org folder the org moved out of or
  was released from and that one's `repos`, and only by a call the system refuses for a folder that holds anything.
  **The top org is the root; every other org's folder is `orgs/<12 hex>` in its parent's, linked there by its name**, the
  digits of its declaring repo's id, so a renamed org moves no clone. A `suborgs` entry without a repo of its own has the
  digits of a hash of the repo that declares it and its name, so its rename does move the folder. An import that leaves
  the org's folder is written absolute, since `..` leads elsewhere through a link. The link of a released org stays while
  its folder holds anything, and goes with the next `naula sync` after that.
  **A checkout is of the repo it came from, never of any repo of its id**: the places its `naula-at` keeps, else what its
  first remote names, else, where no remote names a place, the homes its `repo.json` states, each by the number the id was
  admitted at there before or the one its host finds. Where that repo is unsettled, or is none this run lays out (it lives
  in an account where no org of the root showed it, is a copy, is deleted, is not shown by its host, or its remote names a
  host naula knows nothing of, or no repo at one it knows), the checkout stays where it is, named `repo-unsettled` with
  the reason, and holds the id for the whole run: every other repo of that id without a clone of its own, in any org,
  archived or live, is named
  `id-held` and gets neither the checkout nor a link; one that has its own is laid out with that one. Only a clone without
  a remote, whose file names no home either, is a repo's by its first commit alone, and where several repos carry that
  commit only one without a clone of its own takes it. A link whose checkout no listing explains is asked of custody
  before it goes, and stays where nothing says which repo the checkout is of.
  **Only a clone is a checkout**: a folder whose `.git` is a file, as a linked worktree's or a submodule's, is passed over
  and named (`note passed-over`), never moved, linked or counted. Of several clones of one repo the one where naula keeps
  it counts and the others are named (`note second-clone`); with none there, all stay (`several-clones`). A move breaks
  linked worktrees, whose paths are absolute, so naula looks through all of what moves first, nested clones and submodules
  included, and right after the rename writes git's two files of every worktree that has to do with it: one of a clone in
  it, wherever the worktree lies, and one of another clone lying in it. What counts is where the worktree's own `.git`
  leads: one renamed by hand is mended with the record corrected, and a record whose folder is gone or another clone's by
  now is left as it is (a gone one named, `note worktree-not-found`, with what mends it at the clone's new path: `git
  worktree repair` where it can take over no other clone's worktree, else the two files and their lines). It writes the
  files itself, since `git worktree repair` came with git 2.29 and goes over every record, another clone's worktree
  included. Then git is asked in each, and in the clone itself; where one fails the checkout, its memory bank and its link
  go back, that clone is left and named with git's words, the command does everything else and ends refused
  (`worktree-not-mended`), and the next run tries again. All of it is one journalled step, which a run killed in between
  leaves to the next. A clone is not moved and the worktree named (`worktree-in-the-way`) where one holds submodules while
  only one side moves, is locked and away, is lost, its folder gone or another repo's by now, while the clone's record of
  it names the clone by a path the move breaks (which would stop `git fetch`), is reached through a link, was copied, has
  a `.git` that is read-only or that a program holds open, has a line break in its path, or fails before the move already;
  nor one whose own `core.worktree` the move would break, whose settings cannot be read, or in which git fails already.
  What git keeps of a lost worktree's submodules keeps no clone, and one marked bare moves like any other. Two paths to
  one folder are one worktree. No advice says to remove a folder that holds a clone or a worktree.
  A folder or file where a link goes keeps its place and only that link is left out, and an org's `CLAUDE.md` then imports
  its rules from the checkout, never from what stands there; an org whose link finds such a one is laid out without it
  (both `path-occupied`). An
  empty repo with no branch is unadopted, a note, unless naula linked a repo of its name to a checkout no repo of the
  run holds: then it refuses (`empty-linked`) rather than remove that link. From the first write on, the run holds the
  root's lock: it writes
  `.naula.json`, clones what is missing straight into its `repos/<12 hex>` folder, then applies the plan journalled. A
  link naula recorded making where a clone goes, or above it, as at the folder of an org just held, is removed right
  before that clone, in a journal of its own; any other link there refuses the plan (`path-occupied`), naming it. A
  refusal after that point can leave `.naula.json` written and clones already in `repos/`, which the next run finds and
  keeps, and a journal the next run resumes; it never leaves a half-made link or move. `release` holds the lock for the
  whole command, and also removes the released org's `CLAUDE.md` while its bytes are exactly what naula's plan writes
  there, read and removed through one walk from the root; one someone edited is left and named. An org's `CLAUDE.md`
  imports its rules through the link of the repo holding them: its declaring repo, or the repo `rules` names, which
  counts only when it is homed in an account the org holds (`rules-repo-foreign` otherwise, and no `CLAUDE.md`).
  That file is replaced only while it holds a text a journal of the root planned for it: any other is somebody's own and
  refuses the run by name (`file-edited`), with `--yes` too, before anything of the root changes and again right before
  the write. The folder an org leaves loses that import, its empty `repos` and then itself as steps of the plan, so they
  are said and compared like every other.
- **`siblings`** resolves every dependency and checks that a branch of a home serving its true tip holds its commit before the first
  clone, so a refused dependency clones nothing; a clone that then fails (a disk error, a folder git will not clone
  into) leaves the siblings already cloned. Each checkout is filled from what was fetched and checked, never from the
  address a second time, its HEAD must be the whole pinned commit or the folder is taken away again, and it carries no
  tags and no local `main`, so a build there cannot rely on `git describe`. Its folder is made anew, so that one
  another program made in between is refused (`sibling-occupied`) and never taken away. The limits of a fetch
  (`NAULA_FETCH_BYTE_LIMIT`, `NAULA_FETCH_TIME_LIMIT_MS`) hold for it. With `--offline`
  nothing is fetched: what an earlier run fetched answers, or the dependency is refused (`offline`). A link or reparse
  point anywhere in `siblings/<path>` below the repo, the
  `siblings` folder included, is refused, asked again right before each clone. Two paths that differ only in case are
  one path. A dependency stating no `path` goes to `siblings/<importName>`, read from its own `repo.json` at the pinned
  commit (from the checkout itself where it already sits there at that commit, so no home is reached); one whose commit
  carries no `repo.json` naula reads, or that is named by url, needs `path` (`import-name-unknown`).
- **Reconciliation** (`naula/reconcile.h`, in `naula_git`): `naula sync` first brings the hosts of every adopted
  checkout under the root (`naula sync <org>`: of that org's folder alone) to the `repo.json` at the tip of the working branch of the home that serves it, never to
  the local file. Every write is planned before any is sent, from what the hosts show: rename an admitted home whose
  name differs; transfer a home whose account changed; create a missing home and push every branch and tag to it;
  push, never forcing, to every other home lacking a branch or tag the serving home has; write the metadata members a
  home shows otherwise. The gate below judges that plan and the run sends exactly it, so a rerun after a host refused
  one converges and changes nothing once the hosts match. Right before each rename, transfer, push and metadata write
  the home is looked up afresh and must still be in the account the plan proved it in. One somebody moved meanwhile is
  refused (`home-moved`), as is one whose host does not answer (`home-unheard`): it takes no further write in that run,
  and the other homes go on. The branches a push sends are fetched before the first missing home is created, so no
  empty home is left to hold the name when they cannot be had. The home serving them is asked the same before and after
  the fetch, and must answer the address they came from both times.
  An org's move asks it of each repo before its transfer (`repo-elsewhere`), leaves that one where it is
  and stays unfinished; before an account's rename it asks it of every repo, and renames nothing if one left. A repo
  moved between that answer and the write itself is not noticed.
  `naula sync --dry-run` runs the same code against a
  rehearsal of the providers (`naula_providers_rehearse`): reads go to the hosts, no write is sent, each write is said
  as `would <the line a real run says>` and later reads answer as the hosts would after it, the identity cache is a
  scratch copy under `<cache>/rehearsals/<process>` removed at the end, and the layout is planned from that state,
  each step the disk does not already hold said and none applied. A real run says each change it made and nothing it
  left as it was. A home is written to only when its host shows it holds the id and, unless it serves the file, its own
  `repo.json` lists the serving home, so a copy can neither take writes nor steer them. A home is written to at all
  (created, pushed to, renamed, given metadata, or a repo transferred into or out of its account) only where an org of
  the root holds that account (its declaring repo is an admitted home there), where the run names it with
  `--accept-home <provider>[@<host>]:<account>`, or where an earlier run of the same checkout wrote to it while it was
  held or accepted, which the hint file keeps as `accepted`; a home merely found, hinted or listed in the history is
  never accepted by that. Whoever can push the file could otherwise list an account of their choosing, or pre-create a
  repo there holding the id and listing the serving home, and have every branch pushed there for as long as it is
  listed. Refused before anything is sent: that (`home-unaccepted`, and `transfer-source-unaccepted` for the account a
  transfer moves out of), a home that cannot be heard (`home-unheard`), a name another repo holds (`name-taken`), and a
  rename or transfer of a repo others reach by its name (`literal-consumers`: a `workflow_call` workflow, or a Gradle
  build with a release). Where each home was last found is kept as a hint in `<cache>/homes/<hex>-<anchor>.json`, the
  anchor hashing the homes the checkout's own `repo.json` history listed, so a fork's checkout never shares it; a hint
  is trusted only once the host confirms it again, and serves the file only for an account that history listed and
  a run may write to (`serving-unproven` otherwise). A checkout whose `repo.json` states no homes, found by neither
  its `naula-at` nor a hint (one cloned before naula), is looked for by name under every account the root's orgs and
  sub-orgs hold or name (from the second such checkout of a run on by the account's listing, where the credential sees
  all of the account), and is served only by the one repo found holding its id (`id-contested` when two are), once
  every account answered (`home-unheard` otherwise), under an account a run may write to (`serving-unaccepted`
  otherwise: an account only named is a rival, never a server, until `--accept-home` names it), and only where its
  org places it (`serving-misplaced` otherwise). A host's refusal is reported and the sync answers `reconcile-incomplete` after laying
  out. A checkout no home holds any more is kept, since it may hold the only copy of its work, and naula never
  deletes it. Only when every place its `naula-at` names is a number its account, listed whole (the accounts its
  `repo.json` states, else all its org names), no longer holds, and no host answers for, is it noted once a run as
  `orphaned-checkout` with its folder, and the run does not fail for it. A 404 is also what a token that lost access
  answers, so a listing that may hide it makes it the note `repo-may-be-hidden` instead, a number that still answers the
  note `repo-elsewhere`, and an account that cannot be listed or an unknown provider leaves it `no-home-found`, which
  fails the run.
  An accepted org change moves repos between accounts by pairing, per provider and host, each account entry the
  tip lists and the applied state does not with the applied entry the tip no longer lists, in order: so a renamed
  second account moves its repos like a renamed first one, an account only added moves nothing, and a new first
  account with the old one kept as a second entry moves nothing either, the old account staying held where it is. When several account entries change at once they pair by that order, and each account a
  move goes into must be named with `--accept-account`. While such a change waits (in CI, or unsigned and
  unaccepted), every `naula sync` and the helper note `org-move-pending` with each move's kind, accounts and the repos
  it would take, and `naula check` on the declaring repo notes the same against its base. A `naula sync <org>` named
  by the org's applied name follows a rename that run carries and lays the org out under its new name. A repo of an id already gathered from another account of the
  org is a candidate home, judged by custody like any home; a listing custody cannot judge (no repo file, or archived)
  is never merged or cloned beside a judged one (`copy-of`), and two of one id with no judged one are `id-contested`.
  A copy in another account of the org than the repo it copies gets one verdict everywhere: `init` and every later
  `sync` skip it with the `copy-skipped` warning while the repo keeps its link and checkout, never `copy-linked` or
  `id-contested`, and `repos` lists it under that repo's `copies` with its verdict, never as one of its homes. Two of
  one id in the same account keep the rules above.
- **`new`, `adopt`, `add`, `retire`**: `new <org> <name> [--project p] [--private]` gives the repo the homes of its org's declaring
  repo (those its file states, else those its org's placements give it), writing them in the new file only where they
  differ from what the org's placements give, creates only in an account one of that repo's confirmed homes is under or one `--accept-home` names
  (`home-unaccepted`), refuses a name any of them holds before creating anything, makes the first commit (the `repo.json` alone, its
  hash the id) without a working tree, creates and fills every home, and clones and links it. A home is created
  private with `--private`, whatever the org says, else as the org's `visibility` says (the repo's own
  `settings.visibility` first, private when neither states one); no option widens it, so a private org's repo is never
  made public by `new`. Each home gets
  `main` alone for a repo the org lists in `resources` and `main` and `development` otherwise. `adopt` writes format 4
  in place and commits nothing: `name` from the host that serves it, `homes` from format 1 `hosts` or else from the remotes
  by account, each forge-number dependency as `{ id, at }` with the id derived from that repo's own history and its
  commit checked there, `claims` and `place` dropped, paths kept; format 1 `projects` are refused (`org-undeclared`)
  until the `org` member is written by hand, since adopt never invents an org; a file already in format 4 is only rewritten
  canonically, so a second run changes no byte, and one of format 2 or 3 is refused towards `naula update --addresses`,
  which gives every place the address its provider answers and writes nothing where one is silent (`address-unanswered`).
  `add`, `adopt` and `update` refuse to write a private repo's address into a public repo's file (`private-address`),
  and into that of a repo whose host naula knows and did not say, before a line is printed; with no such host to ask, as
  before the first push, they warn and go on. No message tells what a private repo is called now: a dependency goes by
  its id or its entry, what git says of an address is told without it, and of a home its host does not call public a
  verdict gives the number and the codes alone (`cli_verdict_told`), as does a CI run of it; `naula resolve` says all.
  Where the host knows no such repo the refusal says to create it first or to correct the remote. `check` calls the first an error
  and the second a warning, and warns where a host did not show the repo asked for (`private-unchecked`), naming the
  entry and never the address. What format 4 derives is left out: an `importName` equal to `name`,
  `homes` exactly as the org holding the first home's account places it, and a dependency `path` that is
  `siblings/<importName>` of the dependency's own file at its commit; a pin whose file there gives no import name keeps
  the path its format 1 `importName` gave. A first-parent root another repo of its host account shares is
  refused (`root-shared`) with the proposed `--fork-id`, since which repo takes its own identity is a person's call.
  `add` refuses a repo already listed, whatever its entry holds (`dependency-present`), and writes `{ id, at, commit }`, `at` from every confirmed home and the commit from the working branch of a home
  serving the true tip, whose own file gives the import name; a dependency by url gets `path`, `siblings/<the url's last
  segment>`. `retire` archives an old home only once it is confirmed in that run (a slow one is `home-unheard`),
  is not the last admitted home, serves the file the true tip carries (`listing-not-pushed`), and every dependent under the root
  reaches another home by its `at`. Once archived, it drops that home from the `homes` the checkout's repo.json states, so
  the list states the new home alone, and says to commit it, as `add` leaves its line for the person to commit.
- **`repos <org | org home> [--root <folder>] [--json]`** reads and lists, writing nothing but naula's cache. The org
  is named by its declaring repo's home (or its id with `--at`), or by name when the root holds it (its top, an org in
  the top's `hold`, one `hold` added, or a `suborgs` entry of any of them). It lists every account the org and its
  `suborgs` entries declare through the provider's `list_repos`, with the token `git credential fill` gives for that
  host and nothing stored; with a token it lists the account once more without it, so a repo is `visible` exactly when
  the anonymous listing shows it, and an account with no token is listed anonymously, which the output says, and holds
  no repo the host hides from strangers. An account counts only when the org holds it by the grounds above, seen from
  this org alone: that another org lists the account too is not read. Any other is named `account-not-owned` and its
  repos are left out; where its owner, or what a repo there names, could not be read, or the listing of an account may
  hide repos (`listing-may-hide`, every account the credential in use does not own), the answer is incomplete. Each
  listed repo's id is read from its history as `sync` reads it (the fork exception its `repo.json` states included), and
  repos of one id are one entry: its id, its name (the file's, else the host's), `archived` when every home is,
  `visible` when any home is, and each home. A repo whose history cannot be read is listed with no id and why; with it,
  or an account that could not be listed, the answer says `"complete": false` and exits 1.
- **`stamp [<checkout>] [--json] [--offline]`** prints the coordinates a release of the checkout (the working folder
  when none is named) is published under, writing nothing but naula's cache, for a publish workflow to pass on: `id`
  (the id its `repo.json` states, else the first-parent root of HEAD, as `check` derives it), `name`, `importName`
  (`name` where the file leaves it out), `npm_scope` and `maven_group` (the file's `registries` member, else the
  nearest level of its org chain stating it, the chain read from the hosts as `check` reads it, a `members` list's
  sub-org first; empty where none does), `package_name` and `artifact_id` (both the import name), and
  `repository_url`, the https clone url of the first admitted home serving the true tip of the repo's own id, resolved
  from the clone's `naula-at`, else the homes its file states, else its remotes. Plain output is one `key=value` line
  each in that order, ready for `$GITHUB_OUTPUT`; `--json` prints one object. A checkout with no `repo.json` naula reads
  is refused `unadopted`, an org of the serving account that cannot be read `org-unread`, and a url that cannot be
  resolved (offline with nothing cached, or no home answering) `repository-unresolved`: no url is ever guessed.
- **`check [--repo <dir>] [--home <place>] [--ref <ref>] [--previous <commit>]`** catches honest mistakes in a change
  before it lands. **It is not a security boundary against the repo's own pusher:** it runs from a workflow in the
  pushed repo, so whoever can push can also change what it is given or drop it; custody on the reading side (`resolve`,
  the helper and `siblings`) is the boundary. `--home` is the place the change was pushed to and `--ref` the ref it was
  pushed to (`github:${{ github.repository_id }}` and `${{ github.ref }}` in CI; locally the first place of the clone's
  `naula-at`, else the note `home-unknown`, and the homes the file states are then read for naming only), matched by its
  number to an account and to a repository serving the change's root (`home-mismatch` otherwise). The change is judged
  against a **base**: `--previous` (CI's `before`, or a pull request's base commit) when the clone holds it, fetching it
  from the place by its id when the checkout lacks it, and the tip fast-forwards from it. When the tip does not (a force
  push) it says so (`history-replaced`, a warning) and judges the change against their merge base and the replaced tip
  both; a named tip that cannot be held is `previous-unheld`, a warning. With no previous tip to hold, the base comes
  from the place's branches other than `--ref` (`base-reconstructed`, a note): the change's own tip where one of them
  already holds it, else where it meets the working branch, else another branch; a place serving no branch but the
  pushed one, as on a first push to a new repository, makes it a first version (`first-version`, a note). **A push that
  failed the check still becomes the next push's base**, since the place took it: a home it proposed or an id it stated
  is then the base's and is not judged again. It refuses a shallow checkout (`fetch-depth: 0`) and fails as
  `too-many-findings` past 255 findings. The orgs whose `naming` applies are those holding the account of `--home`, of
  every home the base states, and of every home the change or any version it adds proposes (a home the base does not
  state); a copy reads only its own account's org and its proposals, read to the root with `--full-history`: the change
  can add an org and never remove one. An org holds an account through its declaring repo where that place itself is
  admitted at the repo's true tip (a mirror of it beside it is the same declarer), else through the `memberOf` of the
  account's repos, then each parent that agrees (`parent-not-listing` otherwise); a level it cannot read or trust fails
  the check (`naming-unverifiable`, `member-of-contested`, `member-of-unlisted`, `account-held-twice`) for the place's
  own account and for a proposed home, and is the warning `home-unheard` for a home the base states in another account,
  so an ordinary push of a repo homed in several orgs passes whatever another org answers. An account no org holds gets
  the name's shape only (`org-unheld`), and a place its base does not list as a home is a copy (`not-a-home`, a note). A
  proposed home in another org's tree is `home-unheld` unless that org lists the repo's id in `incoming`; one in an
  account no org holds is `home-outside-orgs` unless the repo's org lists that account in `incoming`, and naula writes
  there only with `--accept-home`. Deleting `repo.json` is `repo-file-deleted` wherever the base, the replaced tip or
  any commit the change reaches carries one, under any id; a missing file is `repo-file-required` when an org declares
  `"adoption": "required"`, else `unadopted`. An org whose repo names are also what its users type declares
  `"repoNames": "products"`, and `owner-repo-literal` then reads its accounts in workflow files alone. The root must be the base's and the replaced tip's, and an id either
  states must be kept (`id-changed`); an id neither states is new and judged once: on the first-parent line and not the
  root, pushed to a place no version of the original lists as a home (`id-changed`), and not held by the homes the
  original's newest version lists (`fork-id-in-original`; an answer or a listed home's number that cannot be read is the
  warning `fork-unverifiable`, and an original listing no other home is the note `fork-unwitnessed`); with no place
  known or `--offline`, only the first. A `url` home or dependency is warned (`url-home`, `url-dependency`) and so is a
  `web` home (`web-home`). A home that holds the name is this repo when the id confirms there (`name-taken`, or the
  warning `name-unverifiable`), and `--offline` reads no org (`naming-unread`). A file stating no `homes` is confirmed only
  where the org holding `--home`'s account, found from its host and never from the file, places its repos there
  (`home-not-placed`, `homes-underivable`), accounts compared ignoring case; a change deleting stated homes the org does
  not derive is `homes-not-derivable`, with the line to keep; stated homes that are exactly those are the note `homes-derivable` with the
  line to delete, unless a version in the checkout's history states a home the list drops. A rename that would change
  the import name, `name` where `importName` is left out, is `import-name-would-change`, with the line that keeps it.
  [Standards](docs/standards.md): a repo names each standard it owns in `standards`, and each it implements under
  one `implements` entry per repo owning them; an org's `standards` lists the repos whose `required` standards every
  repo it holds implements. Each implemented name is judged against the same name at its repo's true tip, or in the file
  under check for the repo's own id, a dependency pin against each standard that tip owns, and a change to the repo's
  own `standards` against its base and the replaced tip: `standard-behind`, `standard-unsupported`,
  `standard-missing`, `standard-waived`, `standard-lowered`, `standard-dropped`, `standard-window-closed`,
  `standard-unverifiable` and `standard-unresolved`, each with when it fires and its level in that document.
- **Where a repo's link lies** (`folders` in the root's `.naula.json`, `src/cli/folder_rules.h`, `sync_folders.h`): a
  list of rules, each asking for any of `repo` (an object of `git:` ids, each with the name for the reader beside it),
  `org`, `language`, `topic` (exactly this, any case), `name` (`*` for any characters), `fork` and `archived` (`true` or
  `false`), and answering `folder` (a path below the folder of the repo's org, `.` for that folder itself), `download`
  or both. All that a rule asks for must hold, and for each of the two questions the first rule that holds and answers
  it counts. Without one the link lies in the org's own folder and the repo is cloned; a repo's topics and its org's
  `projects` place nothing by themselves. Whatever a rule says, an archived repo lies in `archive`, the repo that
  declares an org and the one with its rules are cloned, so is the one `naula clone` or `naula new` names, and what is
  on disk stays. A fact that could not be read stops the search at the first rule that needs it: the repo stays as it is
  (`left-alone facts-unread`) and the rest goes on. A folder that cannot be one, is too long for a disk or lies where
  the link of another repo is leaves out that repo alone, its checkout and its link where they are, and ends the run red
  (`category-invalid`). A new repo named like a folder that holds links already is left out itself, alone and under the
  same code, until a rule gives it or those another folder. A repo whose new place is taken keeps the link it
  has, unless another repo's link goes there. `naula where <repo>` names the rule for each question and the facts it saw.
- **`naula organize`** (`src/cli/command_organize.c`, `folder_lists.h`) writes those rules from where the live repos lie
  now: for each folder one rule holding a `repo` list and nothing else, before the first rule that says something else
  of a repo in it. A repo the rules put where it lies already gets no entry, one that moved changes its list, and no
  other rule is touched. A repo lies where its link does once naula keeps its checkout, else where its checkout does. It
  names each it leaves out: one checked out twice, one outside its org's folder, one in a folder no rule can name, and a
  live one in `archive`. It shows the entries and asks as `sync`
  does, moves nothing, and `--dry-run` only shows them. So a root kept by hand is `init`, `organize`, `sync`.
- **The facts of a repo** (`cli_repo_facts` in `src/cli/repo_facts.h`): what naula and a repo's host say of it, each stated,
  left out where the host has none, or unread. `sync_facts_of` reads them out of the run's own answers: the home serving
  the true tip, and for what that leaves unread the listing of its account. `sync_complete_facts` asks the host for the
  rest.
- **The remote helper** (`git-remote-naula`, `src/helper`): git runs it for a remote written `naula::git:<hex>`, the
  form `clone` and `sync` give every checkout, keeping beside it the `at` the repo was resolved with as the remote's
  `naula-at` (a repo placed from its host alone, unadopted or archived, keeps its host's url, since the helper
  serves only a repo whose file confirms its homes; a resolved repo with no `at` is refused, `at-unknown`). It
  resolves the id from that `at` alone, so it reads only that consumer's record and never one another
  consumer of the id wrote; a remote without one (a `git clone` naming none with
  `--config remote.origin.naula-at=<place>`) resolves from the homes of the checkout's own `repo.json`, and with
  neither it refuses `no-homes-known`, naming `naula clone`. It answers git's
  `fetch` and `push` by running git's own `ls-remote`, `fetch` and `push` against the admitted homes' clone urls, so https
  goes through git's transport and its credential helpers; a ref a home advertises or git asks for that is not
  `HEAD` or a name under `refs/` that `git check-ref-format` takes is refused (`ref-name-invalid`) before any git sees
  it, and every url naula hands git comes after `--end-of-options` or `--`.
  Before a push of the working branch (`development` where the home serving the true tip has one or is given one, else its default
  branch) it refuses a rebase or replacement across the root (`id-changed`, the fork exception allowed), every rule
  `naula check` applies to a change of `repo.json`, judged by check's own code against the tip it replaces and refused
  with check's code and line: a deletion (`repo-file-deleted`), a file that does not parse, a rename changing the
  import name (`import-name-would-change`), a standard's lowered or dropped declaration (`standard-lowered`, `standard-dropped`), an `implements` entry or
  dependency pin check refuses against its standard (`standard-unsupported`, `standard-behind` without `pinned`) and,
  only where the root above the checkout holds the account serving the
  repo, the naming rules of the org holding that account on a rename (`name-abbreviation`, `name-retired` and the
  rest) and the standards its orgs require (`standard-missing`), the org read from the hosts as check reads it; elsewhere, or when that org cannot be read, the naming is left
  to `naula check` in CI. It refuses a proposed home check refuses, judged as check judges it from the serving home
  against the tip the push replaces (`home-unheld` in another org's account that org never consented to,
  `home-outside-orgs` in an account no org holds that the repo's org does not list in `incoming`), and refuses one
  while the org of the serving account or of a proposed one cannot be read or trusted, with check's code, so the
  reconcile never moves a repo where check would not. It also refuses a new
  `name` another repo holds under a home's account (`name-taken`, or `name-unverifiable` for a host that cannot be
  heard), sending nothing; git is told each ref's result once one admitted home has it. Then it reconciles as `naula sync`
  does, with the root's held accounts and the accounts kept as accepted, accepting none itself: a home that needs
  acceptance is a warning naming `naula sync --accept-home`, and a home that fails is a warning the next push or sync
  retries. After any fetch or push of a checkout under a root it lays the root out again, moving no checkout, since
  git works inside one (`relink-needs-move` waits for `naula sync`) and resuming no journal; a fetch of an org's
  declaring repo also clones that org's missing repos. It never writes a commit.
