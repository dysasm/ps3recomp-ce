# Upstream triage

This trunk is `sp00nznet/ps3recomp` with soyjxck's fork merged on top and my own runtime work after it. What upstream publishes after that (pull requests, releases, commits on `sp00nznet/ps3recomp` and `soyjxck/ps3recomp`) is collected daily by [`dysasm/ps3recomp-upstream`](https://github.com/dysasm/ps3recomp-upstream), whose `INBOX.md` lists what this trunk has not triaged yet. Every verdict is recorded here.

| File | What it is | When to read it |
|---|---|---|
| [`QUEUE.md`](QUEUE.md) | open work only: ranked candidates, items to evaluate, items to watch | always; it stays short |
| [`triage.jsonl`](triage.jsonl) | one line per triaged item, kept forever (format in `tools/upstream_queue.py`) | search it by id (`grep '#873"' triage.jsonl`); do not read it whole |
| [`log/`](log/) | decided items (merged, covered, rejected) by month, with their reasons | only for history |

`QUEUE.md` and `log/` are generated: edit `triage.jsonl`, run `python tools/upstream_queue.py`, and commit all three; `tools/test_upstream_queue.py` fails in CI when they are out of date or a line is invalid.

## Recording a verdict

- One line per pull request, release, single commit, or commit series (soyjxck's work comes as series on `master`: one `series` line with every commit id in `commits`).
- A pull request records the head it was judged at; when upstream pushes to it again, the inbox shows it as updated and it is judged again (update the line: new head, new verdict, new date).
- `merged` lines name the trunk commit(s) that took the change; `rejected` and `covered` lines say why, with the evidence (an RPCS3 measurement, the trunk code that already does it).
- How to review is in [`.agents/skills/pr-review/SKILL.md`](../../.agents/skills/pr-review/SKILL.md).

## History

The pull requests open on `sp00nznet/ps3recomp` on 2026-12-04 were reviewed one at a time (tracked until 2026-12-05 in `docs/UPSTREAM_PRS.md`, migrated here). A merged pull request keeps its author's commits under a merge commit named `Merge sp00nznet/ps3recomp#N`. My own open pull requests there (#855-#869) were cut from commits this trunk already has. Notes marked "trial" come from a first, all-at-once integration that I withdrew so each pull request could be reviewed on its own; they say how the merge went, not whether the change is right.
