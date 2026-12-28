# mbug — file failures in a bug tracker

`mbug` turns regression, lint and DFT failures into bug-tracker issues: one
issue per distinct failure, identified by a signature, in **GitHub Issues**
(the default), **Redmine** or **Jira**. A failure that already has an open
issue gets a comment for the new occurrence instead of a duplicate; a
failure whose issue was closed gets a new issue linking the old one.

Free tool, Apache-2.0. Version 0.1.1 (`mbug -version`). Python 3, standard
library only.

## Install

`cmake --install` puts it on the path as `mbug`; from a source tree run
`python3 tools/mbug.py`.

## Quick start

```sh
export GITHUB_TOKEN=...                                           # issues: write
mregress tests.list -o regress || mbug regress regress/results.json -project you/repo
mlint -top top rtl/*.sv | mbug lint - -project you/repo           # one issue per rule
mdft -top top rtl/*.sv > dft.log; mbug lint dft.log -tool mdft -project you/repo
mbug regress regress/results.json -project you/repo -dry-run      # show the plan only
```

## Commands

| Command | What it files |
|---|---|
| `regress results.json` | One issue per failure group of an `mregress` run, with failing tests and seeds, the reason, a reproduction command, the log tail and the CI build link |
| `lint FILE\|-` | `mlint` or `mdft` (`-tool mdft`) findings: one issue per rule (`-group rule`, default) or per finding (`-group finding`) |
| `sync-github -repo owner/name -tracker jira` | Copy GitHub issues to Jira or Redmine and keep them in step (`-two-way`, `-backlink`) |

## Trackers and credentials

| `-tracker` | Environment |
|---|---|
| `github` (default) | `GITHUB_TOKEN` or `GH_TOKEN`; `GITHUB_API_URL` for GitHub Enterprise |
| `redmine` | `REDMINE_URL`, `REDMINE_KEY` |
| `jira` | `JIRA_URL` and `JIRA_USER` + `JIRA_TOKEN` (Cloud) or `JIRA_PAT` (Server / Data Center) |

Credentials are read only from the environment; a `-config` file that
contains a token is refused.

## Status and known gaps

- Tested against local stand-ins of the three tracker APIs; real-service use
  depends on the tracker's own permissions and rate limits.

## Roadmap

Plan of 2026-12-28 (summary in the [top README](../../../README.md#roadmap)):

- Failures the AI closed loop cannot fix on its own are filed as issues,
  with the agent's diagnosis attached.

## More

- [ci/README.md](../../../ci/README.md#bug-reports) (CI setup), `mbug -h`
- Source: `tools/mbug.py`
- Tests: `tests/mbug_test.py`
