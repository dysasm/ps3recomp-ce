"""docs/upstream: triage.jsonl is valid and QUEUE.md / log/ are generated from it (tools/upstream_queue.py)."""
import json
import os
import pathlib
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import upstream_queue  # noqa: E402

# The committed files are current.
r = subprocess.run([sys.executable, str(HERE / "upstream_queue.py"), "--check"], capture_output=True, text=True)
print(r.stdout.strip(), r.stderr.strip())
assert r.returncode == 0, "docs/upstream is out of date or triage.jsonl is invalid: run python tools/upstream_queue.py"

# The validator catches the mistakes that would make the queue lie.
good = {"id": "o/r#1", "kind": "pr", "title": "t", "url": "u", "head": "h", "verdict": "evaluate", "note": "n", "date": "2026-12-05"}
bad = [
    dict(good, verdict="maybe"),               # unknown verdict
    {k: v for k, v in good.items() if k != "head"},   # a pr without the head it was judged at
    dict(good, verdict="candidate"),           # a candidate without rank
    dict(good, rank=1),                        # a rank on a non-candidate
    dict(good, kind="series"),                 # a series without commit ids
]
with tempfile.TemporaryDirectory() as d:
    p = pathlib.Path(d) / "t.jsonl"
    p.write_text(json.dumps(good) + "\n" + json.dumps(good) + "\n", encoding="utf-8")
    _, errors = upstream_queue.load(p)
    assert any("duplicate" in e for e in errors), errors
    for b in bad:
        p.write_text(json.dumps(b) + "\n", encoding="utf-8")
        _, errors = upstream_queue.load(p)
        assert errors, b
    p.write_text(json.dumps(good) + "\n", encoding="utf-8")
    assert upstream_queue.load(p)[1] == []
print("PASS")
