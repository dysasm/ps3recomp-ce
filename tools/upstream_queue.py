#!/usr/bin/env python3
"""Render docs/upstream/QUEUE.md and docs/upstream/log/YYYY-MM.md from
docs/upstream/triage.jsonl, the trunk's record of every upstream pull request,
commit, commit series and release it has triaged.

One JSON object per line:
  id       "<owner>/<repo>#<n>" (pr), "<owner>/<repo>@<oid>" (commit),
           "<owner>/<repo>@<first>..<last>" (series), "<owner>/<repo>@<tag>" (release)
  kind     pr | commit | series | release
  title, author, url
  head     pr: the head commit it was judged at (a later head shows it as updated upstream)
  commits  commit/series: the commit ids it covers
  verdict  candidate (worth porting; has rank) | evaluate (needs a closer look or a game check)
           | watching (draft or not ready; look again when it changes)
           | merged (in the trunk) | covered (the trunk already has it) | rejected
  tier     risk tier 0-4 (.agents/skills/pr-review), or null
  value, effort   short phrases (candidate/evaluate)
  rank     candidates only: 1 = next
  note     one line: the reason, with the evidence
  date     YYYY-MM-DD of the verdict
  trunk    merged: the trunk commit(s) that took it

QUEUE.md lists only open work (candidate, evaluate, watching); decided items go
to log/<month of their date>.md. Never edit QUEUE.md or log/ by hand.

usage: python tools/upstream_queue.py          write the files
       python tools/upstream_queue.py --check  exit 1 when they are out of date or triage.jsonl is invalid
"""
import argparse
import json
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
DIR = ROOT / "docs" / "upstream"
OPEN = ("candidate", "evaluate", "watching")
CLOSED = ("merged", "covered", "rejected")
KINDS = ("pr", "commit", "series", "release")


def load(path):
    items, errors, seen, seen_commits, seen_ranks = [], [], set(), {}, {}
    for n, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        if not line.strip():
            continue
        try:
            r = json.loads(line)
        except ValueError as e:
            errors.append(f"line {n}: {e}")
            continue
        where = f"line {n} ({r.get('id')})"
        for k in ("id", "kind", "title", "url", "verdict", "note", "date"):
            if not r.get(k):
                errors.append(f"{where}: missing {k}")
        if r.get("id") in seen:
            errors.append(f"{where}: duplicate id")
        seen.add(r.get("id"))
        if r.get("kind") not in KINDS:
            errors.append(f"{where}: kind must be one of {KINDS}")
        if r.get("verdict") not in OPEN + CLOSED:
            errors.append(f"{where}: verdict must be one of {OPEN + CLOSED}")
        if r.get("kind") == "pr" and not r.get("head"):
            errors.append(f"{where}: a pr needs the head it was judged at")
        if r.get("kind") in ("commit", "series") and not r.get("commits"):
            errors.append(f"{where}: a {r.get('kind')} needs its commit ids")
        for c in r.get("commits") or []:
            if c in seen_commits:
                errors.append(f"{where}: commit {c[:8]} already covered by {seen_commits[c]}")
            else:
                seen_commits[c] = r.get("id")
        if r.get("verdict") == "merged" and not r.get("trunk"):
            errors.append(f"{where}: a merged verdict needs its trunk commit(s)")
        if (r.get("verdict") == "candidate") != (r.get("rank") is not None):
            errors.append(f"{where}: rank is for candidates, and every candidate has one")
        if r.get("verdict") == "candidate":
            rk = r.get("rank")
            if not isinstance(rk, int) or isinstance(rk, bool) or rk < 1:
                errors.append(f"{where}: candidate rank must be a positive integer")
            elif rk in seen_ranks:
                errors.append(f"{where}: duplicate candidate rank {rk} (already used by {seen_ranks[rk]})")
            else:
                seen_ranks[rk] = r.get("id")
        if r.get("tier") is not None and r.get("tier") not in range(5):
            errors.append(f"{where}: tier is 0-4 or null")
        items.append(r)
    return items, errors


def cell(s):
    return str(s if s is not None else "").replace("|", "\\|").replace("\n", " ")


def link(r):
    src, rest = r["id"].split("#", 1) if r["kind"] == "pr" else r["id"].split("@", 1)
    label = f"#{rest}" if r["kind"] == "pr" else (rest[:17] if r["kind"] == "series" else rest[:8] if r["kind"] == "commit" else rest)
    return f"[{src.split('/')[0]} {label}]({r['url']})"


def tier(r):
    return "" if r.get("tier") is None else str(r["tier"])


def render(items):
    out = {}
    cand = sorted((r for r in items if r["verdict"] == "candidate"), key=lambda r: r["rank"])
    ev = sorted((r for r in items if r["verdict"] == "evaluate"), key=lambda r: (-(r.get("tier") or 0), r["id"]))
    watch = sorted((r for r in items if r["verdict"] == "watching"), key=lambda r: r["id"])
    counts = {v: sum(1 for r in items if r["verdict"] == v) for v in CLOSED}
    q = ["# Upstream queue", "",
         "Open upstream work for this trunk: what is worth porting next, what needs a closer look, and what to look at again when it changes. Generated by `tools/upstream_queue.py` from [`triage.jsonl`](triage.jsonl); edit that file, not this one. Items not triaged yet are in the daily inbox of `dysasm/ps3recomp-upstream` (`INBOX.md`). Review rules: [`.agents/skills/pr-review`](../../.agents/skills/pr-review/SKILL.md).", ""]
    q += [f"## Candidates ({len(cand)})", ""]
    q += (["| # | Item | Tier | Value | Effort | Note |", "|---|---|---|---|---|---|"] +
          [f"| {r['rank']} | {link(r)} {cell(r['title'])} | {tier(r)} | {cell(r.get('value'))} | {cell(r.get('effort'))} | {cell(r['note'])} |" for r in cand]) if cand else ["None."]
    q += ["", f"## To evaluate ({len(ev)})", ""]
    q += (["| Item | Tier | Note |", "|---|---|---|"] +
          [f"| {link(r)} {cell(r['title'])} | {tier(r)} | {cell(r['note'])} |" for r in ev]) if ev else ["None."]
    q += ["", f"## Watching ({len(watch)})", ""]
    q += [f"- {link(r)} {cell(r['title'])}: {cell(r['note'])}" for r in watch] if watch else ["None."]
    months = sorted({r["date"][:7] for r in items if r["verdict"] in CLOSED}, reverse=True)
    q += ["", "## Decided", "",
          f"{counts['merged']} merged, {counts['covered']} already covered, {counts['rejected']} rejected; one line each in [`triage.jsonl`](triage.jsonl), with reasons by month in " +
          ", ".join(f"[`log/{m}.md`](log/{m}.md)" for m in months) + "."]
    out[DIR / "QUEUE.md"] = "\n".join(q) + "\n"
    for m in months:
        rows = sorted((r for r in items if r["verdict"] in CLOSED and r["date"].startswith(m)),
                      key=lambda r: (r["date"], r["id"]))
        lg = [f"# Upstream decisions, {m}", "", "Generated by `tools/upstream_queue.py` from [`triage.jsonl`](../triage.jsonl).", "",
              "| Date | Item | Verdict | Tier | Note | Trunk |", "|---|---|---|---|---|---|"]
        lg += [f"| {r['date']} | {link(r)} {cell(r['title'])} | {r['verdict']} | {tier(r)} | {cell(r['note'])} | "
               f"{' '.join('`' + t[:8] + '`' for t in (r.get('trunk') or []))} |" for r in rows]
        out[DIR / "log" / f"{m}.md"] = "\n".join(lg) + "\n"
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--check", action="store_true")
    args = ap.parse_args()
    items, errors = load(DIR / "triage.jsonl")
    for e in errors:
        print("triage.jsonl:", e, file=sys.stderr)
    if errors:
        return 1
    files = render(items)
    stale = [p for p, text in files.items() if not p.exists() or p.read_text(encoding="utf-8") != text]
    extra = [p for p in (DIR / "log").glob("*.md") if p not in files] if (DIR / "log").exists() else []
    if args.check:
        for p in stale + extra:
            print("out of date:", p.relative_to(ROOT), file=sys.stderr)
        if stale or extra:
            print("run: python tools/upstream_queue.py", file=sys.stderr)
            return 1
        print(f"upstream queue up to date ({len(items)} items)")
        return 0
    for p in extra:
        p.unlink()
    for p in stale:
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(files[p], encoding="utf-8", newline="\n")
    print(f"wrote {len(stale)} file(s), removed {len(extra)}; {len(items)} items")
    return 0


if __name__ == "__main__":
    sys.exit(main())
