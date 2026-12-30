# Standards

How a repo declares, in its `repo.json`, the standards it owns and the standards it implements, how an org requires
them of its repos, and what `naula check` and the remote helper report about them. A standard is anything other code
implements or produces: a file format, a contract, a plugin api, a conformance kit, a reusable workflow's inputs.
naula judges the declarations of any user's standards by repo id; it knows none of them and runs nothing a standard
defines.

## What it guarantees

An implementation behind its standard never looks like a current one: it is told on every run, or it is refused.

## The format

These members came with format 3, and every file naula writes is format 4. A past commit of format 2 stating `standards`,
`implements` or an org's `standards` is refused (`repo-file-format`).

### A repo owning standards

```json
"standards": [
  { "name": "kit", "version": 7, "oldest": 6, "required": true },
  { "name": "manifest", "version": 2, "oldest": 1 },
  { "name": "events", "version": 1, "oldest": 1, "required": true },
  { "name": "hooks", "version": 3, "oldest": 3, "retired": "T-12" }
]
```

- **`name`** takes `importName`'s grammar and is unique in the list. A repo owning one standard writes a list of one:
  one shape, never two. A rename is a new name and a retired old one.
- **`version`** is a whole number from 1. Below it and at or above **`oldest`** (never above `version`) is the
  migration window. Raising `oldest` closes the window below it.
- **`required`** (`true` or left out) marks a standard every repo of an org requiring this repo implements.
- **`retired`**, a task id, withdraws the standard: every implementation naming it is refused, and no pin is judged
  against it. Only a retired entry may be deleted.

### A repo implementing standards

```json
"implements": [
  {
    "id": "git:<root of the repo owning them>",
    "at": [{ "url": "https://github.com/<account>/<name>.git", "number": "github:<number>" }],
    "standards": [
      { "name": "kit", "version": 7 },
      { "name": "manifest", "version": 1, "pinned": "T-31" },
      { "name": "events", "waived": "a command line: it loads no plugin" }
    ]
  }
]
```

- **An entry names a whole repo once**, by its git id and the homes it is reached at (`at`, as a dependency's), and each
  standard of that repo it implements under `standards`. Entries are unique by id and names unique within an entry, so
  `at` is written once and never per standard where two copies could disagree.
- **An item states the `version` it follows, or `waived`**, never both and never neither. `waived` is why the standard
  does not fit this repo, one line of at most 160 characters; it is noted on every run.
- **`pinned`**, a task id, holds a version back on purpose: behind is then a note naming the task, never an error. It
  never holds an item below `oldest`. Beside `waived` it is refused when the file is read, since a waived item has no
  version to hold.
- **A task id**, in `pinned` and `retired` alike, is 1 to 64 letters, digits, `.`, `_` and `-`, starting with a letter
  or a digit.
- A repo may implement its own standards. An entry naming its own id is judged against the `standards` of the same
  file, the change under check, and never against the repo's tip, so one push raises a standard, adds one or retires one
  together with the repo's own item of it. A fork or copy shares that id, so its own entry is judged against its own
  file too: the version it states there is not checked against the original.

### An org requiring standards

```json
"org": { "standards": [ { "id": "git:<root of the repo owning them>", "at": [{ "url": "https://github.com/<account>/<name>.git", "number": "github:<number>" }] } ] }
```

Every repo the org holds then implements every `required` standard, not retired, of every repo listed. A listed repo
the org holds is included, and what it requires of itself is read from the change under check. It counts as the listed
repo only where the place the change is pushed to is an admitted home of the org's entry, a mirror included, or where no
place is known. A fork or copy at any other place is held to what the listed repo's tip requires. An org below inherits
its parents' list, as it does `naming`: it may add a repo and never remove one. Entries are unique by id.

Required standards bind a repo through its `repo.json`. A repo with none is only noted `unadopted`, unless an org
holding it declares `"adoption": "required"`, which refuses it (`repo-file-required`) until it has one.

### A dependency on a repo owning standards

A dependency, by id or by `url`, on a repo whose working tip owns standards is judged for each standard the tip owns
and has not retired, against the version of the same name the `repo.json` at the pinned commit states. A pin at the
tip is current. The dependency's own `pinned` makes a pin that is behind a note, and, unlike an item's, one below
`oldest` too.

## The working branch

`standard-behind` and `standard-missing` are errors only on a push to the working branch, the one custody reads:
`--ref` `development`, or the default branch where the place, else the clone, has no `development`. Elsewhere they are
notes, so a feature branch moving to a new version is never blocked. Where the working branch cannot be decided (no
`--ref`, a place whose branches cannot be listed, a clone whose origin names no default branch) they are notes, with
the warning `standard-unverifiable`.

## Findings

Every finding names the standard as `<repo id> <name>`.

| Code | When | Level |
| --- | --- | --- |
| `standard-behind` | an item's version is below the standard's `version`, for a repo's own standards the one the same change states; a dependency pinned at a commit stating a version below the tip's, or none | error on the working branch, note elsewhere; a note everywhere with `pinned` |
| `standard-unsupported` | an item above the standard's `version`, below its `oldest`, naming a name the repo does not own at its tip (for the repo's own id, in the same file), or naming a retired one | error, `pinned` or not |
| `standard-unsupported` | a dependency pinned at a commit stating a version below the standard's `oldest` | error; a note with `pinned`, naming the task that migrates, archives or deletes the repo |
| `standard-missing` | an org requires a repo, and an item for one of its required standards, not retired, is absent from the entry naming that repo, or no `implements` entry names that repo at all | error on the working branch, note elsewhere |
| `standard-waived` | an item carries `waived` | note, every run, with the reason |
| `standard-lowered` | on the owning repo, a change lowering a standard's `version` against its base or the tip a force push replaced | error |
| `standard-lowered` | a dependency pinned at a commit stating a version above the tip's: the standard was lowered | error |
| `standard-dropped` | on the owning repo, a change deleting an entry that was not retired at the base | error |
| `standard-window-closed` | on the owning repo, a change raising a standard's `oldest` | note |
| `standard-unverifiable` | for an item or an org's required repo: not every home of the standards repo was heard serving its true tip, or it answered only from the cache or not at all, or the request budget of a home's host is spent | error on the working branch, since the gate cannot prove the implementation current; warning elsewhere |
| `standard-unverifiable` | for an item or an org's required repo: no home could be read, and the host of one answered not found or refused the credential, so the repo is gone or private to this reader | error on the working branch; warning elsewhere |
| `standard-unverifiable` | for a dependency: not every home heard serving its true tip, or an answer only from the cache, or the pinned commit's `repo.json` could not be fetched | warning |
| `standard-unverifiable` | whether the push is to the working branch could not be decided | warning |
| `standard-unresolved` | for an item or an org's required repo: refused for any other reason, as a home that answers and serves another repo, two repos claiming the id, a rewritten history or an unknown provider | error |
| `standard-unresolved` | for a dependency: the `repo.json` at its pinned commit is refused | error |

A host answers not found for a private repo exactly as for one that is gone, so a standards repo no credential of the
run reaches is never called unresolved: a contributor without access is warned on a feature branch, and the working
branch fails until a credential reads it. A dependency is stricter: one whose repo is not found or refused is
`dependency-unresolved`, an error on every branch.

An item entry is also warned `at-narrow` where its `at` names fewer homes than the resolution admits, private ones not counted, as a dependency
is. An entry naming the repo's own id is not resolved, so its `at` is not judged.

A pinned commit's `repo.json` is read from the home serving the standard, else fetched through git from a home with a
url. A lowered standard is otherwise seen only by a pin above its tip: an item equal to the lowered version looks
current, so the owning repo's own check is the gate for lowering it.

## Where it is enforced

`naula check` reports every finding above. Before a push of the working branch, the remote helper judges the pushed
`repo.json` as check judges a push to the working branch and refuses its first error, with check's code: a change
lowering or dropping a standard the repo owns (`standard-lowered`, `standard-dropped`), an item or pin check refuses
(`standard-unsupported`, `standard-behind` without `pinned`, `standard-unresolved`), a pin above its standard's tip
(`standard-lowered`), and an item whose standard could not be proven current (`standard-unverifiable`). Where the root
above the checkout holds the account serving the repo, it also refuses a required standard with no item
(`standard-missing`) and a required repo that could not be read or proven current (`standard-unresolved`,
`standard-unverifiable`). A dependency's `standard-unverifiable` is a warning, which refuses no push.
