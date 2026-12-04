# The live proof

The procedure plan task 20 runs by hand against GitHub. CI never runs it: it creates, renames and deletes real
repositories. Every repo it makes is `naula/proof-<word>`, private, with no `naula-` prefix; nothing is made in any other
account, and no second declaring repo is ever made in the `naula` account (it would contest the real one,
`account-held-twice`). What each run found goes into a dated record in `intisy/docs/records`, not here.

## Setup

- Build naula in Release at the commit under proof: `cmake -S . -B build-release -DNAULA_TESTS=OFF` and
  `cmake --build build-release --config Release`, then put `build-release/bin/Release` first on `PATH` so git finds
  `git-remote-naula`.
- The proof root is `C:/Users/finn/AppData/Local/Temp/naula-live-proof`, outside any session scratchpad (Claude Code
  refuses a `CLAUDE.md` under one). Make it fresh from the real declaring repo:
  `naula init C:/Users/finn/AppData/Local/Temp/naula-live-proof github:1480344664`. It prints the trust on first use
  of the `naula` org. Never point another root at it.
- Commands below run with the proof root as the working folder unless they name a checkout. `NAULA_CACHE=<empty folder>`
  gives a run a fresh cache.
- git reaches GitHub through `gh auth git-credential`. Expect a layout run (`init`, `sync`, `clone`) and a push through
  the helper to take several minutes each: every one reads every home of the org first.

## Repos made by hand, and why

`naula new naula <name>` creates a home as the org's `visibility` says, and the `naula` org says `public`; the file
`new` writes names only `name`, so nothing makes the home private. Where the proof must stay private, the repo is made
the way `new` would make it: `gh repo create naula/proof-<word> --private`, a first commit holding only
`{"format": 2, "name": "proof-<word>"}` as `chore: create proof-<word>`, pushed to `main` and `development`, and laid
out by `naula sync` (or `naula clone github:<number>`). The `new` leg itself is proved only with a public proof repo or
a file stating `settings.visibility`.

## Step 1: a repo and a dependent

1. Make `proof-a` and `proof-b` (above), then `naula sync`: both are cloned into `repos/<12 hex>` and linked, the remote
   is `naula::git:<root>` with `remote.origin.naula-at` set to the home's number, and nothing else was written to the
   host (`gh api repos/naula/proof-a`).
2. `naula resolve git:<A root> --at github:<A number> --json`: one home, `admitted`, homes derived from the org.
3. In `proof-b`: `naula add github:<A number>`, then commit and `git push origin development` through the helper. The
   entry is `{ id, at, commit }` with no `importName`.
4. A second home on another provider is proved only once the org has a placement there.

## Step 2: rename and transfer

1. In `proof-a`, change `name` alone and commit. `naula check` refuses `import-name-would-change` with the line to keep.
2. `git push origin development` through the helper: record whether it refuses too, or lands and renames the host.
3. Write the old name as `importName`, commit, `naula check --previous <the tip before the rename>` passes, push.
4. The host keeps its number (`gh api repos/naula/<new name> --jq .id`), the link is renamed, and from
   `proof-b` with `NAULA_CACHE=<empty folder>`: `naula resolve` with B's `at` and `naula siblings` reach A with no edit
   to B. Remove `siblings/` afterwards.
5. The transfer leg needs a throwaway org P whose declaration lists A's id in `incoming`; A states its `homes` in P, is
   pushed and transferred, B still resolves, and it is transferred back with naula's declaration listing A in
   `incoming`. Without P it is not proved.

## Step 3: forks and copies

1. `gh repo fork naula/<A>` (or `gh api -X POST repos/naula/<A>/forks -f organization=<P>`): the fork reads `copy-of`.
   GitHub refuses a fork of a private repo while the org disables private forking, and never forks into the same owner.
2. `proof-c`: A's history as it is, pushed with plain git. `proof-d` and `proof-e`: A's history plus one commit naming
   the copy itself. Resolve each three ways, recording `state`, `start` and every verdict:
   - `naula resolve git:<A root> --at github:<copy number> --json` (first contact through the copy);
   - the same with `--at github:<A number>` added (a reader holding A that also names the copy);
   - B's `at` alone, which never reaches a copy.
3. In a scratch repo outside the root, with a fresh cache: `naula add github:<D number>` accepts D (spec 5.5).
4. `naula sync --dry-run` in the root, which lists the account and meets every copy.
5. Delete the copies before the next layout run: a copy that names A's own name in A's own account makes every layout
   run refuse `id-contested`.

## Step 4: two roots

1. Make `proof-roots`: a root commit with its `repo.json`, an unrelated second root merged in with
   `--allow-unrelated-histories`, so `git rev-list --max-parents=0` lists both and the first-parent root is the first.
2. `naula resolve git:<first-parent root> --at github:<number>` and the same for the second root.
3. `naula clone github:<number>`, then in the checkout `git rebase --root --force-rebase` (the root gets a new hash),
   `naula check --previous <the old tip>`, and `git push --force origin development` through the helper: both must
   refuse `id-changed`.

## Step 5: rules downward

1. Nesting needs a `suborgs` entry in the `naula` org's declaring repo, a gated change signed through
   `naula org commit`; it is the controller's change, never made by the proof.
2. Write a unique marker line straight into `<root>/CLAUDE.md`, `<root>/repos/CLAUDE.md` and the checkout's own
   `CLAUDE.md`, then from the repo link: `claude -p --setting-sources project,local --strict-mcp-config "List every
   line containing the word MARKER that appears in the CLAUDE.md instructions loaded into your context, verbatim."`
   Every marker must be listed. Remove the three files afterwards.

## Step 6: whether `uses:` follows a rename

1. `proof-workflows` holds `.github/workflows/x.yml` (`on: workflow_call`); `proof-caller` holds a workflow calling
   `naula/proof-workflows/.github/workflows/x.yml@main`. A private callee needs
   `gh api -X PUT repos/naula/proof-workflows/actions/permissions/access -f access_level=organization`.
2. Run the caller (`gh workflow run call.yml --repo naula/proof-caller`): green.
3. `gh repo rename <new name> --repo naula/proof-workflows --yes`, run the caller again, and push a commit to it so a
   run exists to read; record the dispatch answer and the run id and conclusion.
4. Rename it back and run once more, so a failure is the rename's and nothing else's.

## Steps 7 and 8

Throwaway orgs and a Codeberg account, his steps first (plan task 20). Until they exist they are recorded as not
proved.

## Cleanup

`gh repo delete naula/proof-<word> --yes` for each repo once its step is recorded, confirmed by `gh repo view`
answering not found. Remove a link with a non-recursive delete, never `rm -rf <link>/`.
