# The file `naula ci write` makes, on GitHub itself

It needs a public repo named `naula-ci-trial`, which its owner makes and removes, and the owner's word for it. `ci_github.cmake`
runs the first four cases with the caller's `gh` login, as often as wanted; its head says how. The others need a second
account, a setting or a clock and are done by hand.

It runs after the landing, never before: a made file refuses a naula that does not stand on naula's `development` branch.

What becomes public, for as long as the repo stands: the pushed commits with the name and mail git is configured with here, the
commit of the job with the account's name and its noreply address, and the logs of every run. The machine's own git
configuration and hooks stay in force for the pushes.

| case | wanted |
|---|---|
| a job with `writes` on a push to the default branch | both jobs are green; one commit, of `page.txt` alone, whose author is the account that pushed and whose committer is `github-actions[bot]` |
| that commit | starts no run, asked again after a minute |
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
| a made file or `ci.resolved.json` changed by hand | the first job is red at `naula ci check`, before a program of the repo runs, and the commit job is skipped |
| a job with `use` | green, its commands those of `ci.resolved.json` |
| the pinned naula stands on another branch alone, or in a stranger's pull request | the first job is red with `is not on naula's development branch`, before anything is built, and the commit job is skipped |
| two pushes to the default branch at once | the second run waits for the first, and a third takes the place of one that still waits |
