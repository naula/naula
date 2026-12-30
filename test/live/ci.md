# The file `naula ci write` makes, on GitHub itself

Nothing here has run yet. It needs an empty public repo nobody uses, which its owner makes and removes, and the owner's word for
it. `ci_github.cmake` runs the first five cases with the caller's `gh` login; its head says how. The others need a second
account or a clock and are done by hand.

| case | wanted |
|---|---|
| a job with `writes` on a push to the default branch | both jobs are green; one commit, of `page.txt` alone, whose author is the account that pushed and whose committer is `github-actions[bot]` |
| that commit | starts no run |
| a job that makes the same bytes | both green, no commit |
| the job that runs the repo's programs pushes | git finds no login, the job is red, the commit job is skipped, no branch is made |
| the same with the token of the job's own memory | by hand: a program that reads the runner's process finds a token that may only read, and a push with it answers 403 |
| a pull request from a fork that changes `ci.json`, the host file and a program | the job for pull requests runs with a token that may only read and sees no secret; no commit job starts |
| `schedule` | the run stands on the default branch, checks it out and commits, also where the event names no repository |
| the default branch is not `main` | a push there runs the job, and a push to another branch leaves it skipped |
| somebody pushes `page.txt` while the job runs | the commit job is red with `ci-changed-meanwhile`, and the pushed file stays |
| somebody pushes another file while the job runs | one commit on top of it |
| a protected default branch | the commit job is red with GitHub's own words |
| actions of the repo allowed to read only | the commit job still may write, since its rights stand in the file; where the organization forbids it, it is red |
