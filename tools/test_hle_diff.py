"""Tests for tools/hle_diff.py and tools/calltrace.py (synthetic traces)."""
import json
import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import calltrace  # noqa: E402
import hle_diff  # noqa: E402


def call(tid, seq, name, ret, args=None, wr=None, sc=None, argc=None):
    r = {"type": "call", "tid": tid, "seq": seq, "depth": 0, "lr": "0x00010000",
         "args": [hex(a) for a in (args or [0] * 8)], "ret": None if ret is None else hex(ret),
         "wr": wr if wr is not None else []}
    if sc is None:
        r.update(kind="hle", nid="0x%08X" % calltrace.compute_nid(name), name=name)
    else:
        r.update(kind="sc", sc=sc, name=name)
    if argc is not None:
        r["argc"] = argc
    return r


def write(path, side, threads, calls):
    with open(path, "w") as f:
        f.write(json.dumps({"type": "header", "schema": calltrace.SCHEMA, "side": side, "win": 256}) + "\n")
        for tid, name in threads.items():
            f.write(json.dumps({"type": "thread", "tid": tid, "name": name}) + "\n")
        for c in calls:
            f.write(json.dumps(c) + "\n")


class CallTraceTest(unittest.TestCase):
    def test_nid(self):
        # Known NID: cellSysutilCheckCallback = 0x189A74DA
        self.assertEqual(calltrace.compute_nid("cellSysutilCheckCallback"), 0x189A74DA)

    def test_written_runs_merge(self):
        pre = bytes(64)
        post = bytearray(64)
        post[0] = 1
        post[5] = 2          # 4-byte gap: merged with the first run
        post[40] = 3         # far: its own run
        self.assertEqual(calltrace.written_runs(pre, bytes(post)),
                         [(0, 6, "010000000002"), (40, 1, "03")])

    def test_written_runs_hash(self):
        pre = bytes(64)
        post = bytes(range(1, 65))
        runs = calltrace.written_runs(pre, post)
        self.assertEqual(len(runs), 1)
        self.assertTrue(runs[0][2].startswith("#"))
        self.assertEqual(runs[0][2], "#%016x" % calltrace.fnv1a64(post))


class DiffTest(unittest.TestCase):
    def run_diff(self, a_calls, b_calls, extra=()):
        d = tempfile.mkdtemp()
        pa, pb, pj = (os.path.join(d, n) for n in ("a.jsonl", "b.jsonl", "r.json"))
        write(pa, "port", {1: "main"}, a_calls)
        write(pb, "rpcs3", {0x1000000: "main_thread"}, b_calls)
        out = subprocess.run([sys.executable, os.path.join(HERE, "hle_diff.py"), pa, pb, "--json", pj] + list(extra),
                             capture_output=True, text=True, check=True).stdout
        with open(pj) as f:
            return out, json.load(f)

    def test_identical(self):
        calls = [call(1, i, "cellFoo%d" % (i % 3), 0) for i in range(10)]
        b = [dict(c, tid=0x1000000) for c in calls]
        out, r = self.run_diff(calls, b)
        self.assertIsNone(r["first"][0]["diffs"])
        self.assertIn("no divergence", out)

    def test_handle_mapping_and_ret_mismatch(self):
        # create returns a handle through memory: 3 here, 0x85000100 there -> mapped
        a = [call(1, 0, "sys_mutex_create", 0, args=[0x100, 0x200] + [0] * 6, wr=[[0, 0, 4, "00000003"]], argc=2),
             call(1, 1, "sys_mutex_lock", 0, args=[3, 0] + [0] * 6, argc=2),
             call(1, 2, "cellFsOpen", 0x80010006, argc=5)]
        b = [call(0x1000000, 0, "sys_mutex_create", 0, args=[0x100, 0x200] + [0] * 6, wr=[[0, 0, 4, "85000100"]], argc=2),
             call(0x1000000, 1, "sys_mutex_lock", 0, args=[0x85000100, 0] + [0] * 6, argc=2),
             call(0x1000000, 2, "cellFsOpen", 0, argc=5)]
        out, r = self.run_diff(a, b)
        f = r["first"][0]
        self.assertEqual(f["a"]["name"], "cellFsOpen")
        self.assertEqual(f["diffs"][0][0], "ret")

    def test_resync_over_extra_call(self):
        a = [call(1, 0, "cellA", 0), call(1, 1, "cellExtra", 0), call(1, 2, "cellB", 0), call(1, 3, "cellC", 0)]
        b = [call(0x1000000, 0, "cellA", 0), call(0x1000000, 1, "cellB", 0), call(0x1000000, 2, "cellC", 0),
             call(0x1000000, 3, "cellExtra", 0)]
        out, r = self.run_diff(a, b)
        fns = {f["name"]: f for f in r["functions"]}
        self.assertEqual(fns["cellB"]["paired"], 1)
        self.assertEqual(fns["cellC"]["paired"], 1)
        # one extra call mid-stream (only), the other past the end of the shorter side (tail)
        self.assertEqual(fns["cellExtra"].get("only_a", 0), 1)
        self.assertEqual(fns["cellExtra"].get("tail", 0), 1)

    def test_collapse_polls(self):
        a = [call(1, 0, "cellA", 0)] + [call(1, 1 + i, "cellPoll", 1) for i in range(3)] + [call(1, 9, "cellB", 0)]
        b = [call(0x1000000, 0, "cellA", 0)] + [call(0x1000000, 1 + i, "cellPoll", 1) for i in range(40)] + \
            [call(0x1000000, 50, "cellB", 0)]
        out, r = self.run_diff(a, b)
        self.assertIsNone(r["first"][0]["diffs"])

    def test_never_called(self):
        a = [call(1, 0, "cellA", 0), call(1, 1, "cellOnlyPort", 0), call(1, 2, "cellB", 0)]
        b = [call(0x1000000, 0, "cellA", 0), call(0x1000000, 1, "cellB", 0)]
        out, r = self.run_diff(a, b)
        self.assertIn("cellOnlyPort", r["never_in_b"])
        self.assertIsNone(r["first"][0]["diffs"])

    def test_mem_mismatch(self):
        a = [call(1, 0, "cellGetInfo", 0, args=[0x1000] + [0] * 7, wr=[[0, 4, 4, "00000280"]], argc=1)]
        b = [call(0x1000000, 0, "cellGetInfo", 0, args=[0x1000] + [0] * 7, wr=[[0, 4, 4, "00000500"]], argc=1)]
        out, r = self.run_diff(a, b)
        self.assertEqual(r["first"][0]["diffs"][0][0], "mem")

    def test_quantity_return_not_mapped(self):
        # 0x400 vs 0x3C000 would pass as an id mapping; a size never maps
        a = [call(1, 0, "cellGcmGetDefaultCommandWordSize", 0x400)]
        b = [call(0x1000000, 0, "cellGcmGetDefaultCommandWordSize", 0x3C000)]
        out, r = self.run_diff(a, b)
        self.assertEqual(r["first"][0]["diffs"][0][0], "ret")

    def test_host_pointer_return(self):
        # a 64-bit return (a host pointer) against a guest address: flagged,
        # though the low 32 bits alone would pass as a mapped address
        a = [call(1, 0, "cellGcmGetReportDataAddressLocation", 0x7FF696A14B00)]
        b = [call(0x1000000, 0, "cellGcmGetReportDataAddressLocation", 0x32500000)]
        out, r = self.run_diff(a, b)
        self.assertIn("upper 32 bits", r["first"][0]["diffs"][0][1])
        # an s32 error sign-extended on one side only is not
        a = [call(1, 0, "cellFsOpen", 0xFFFFFFFF80010006)]
        b = [call(0x1000000, 0, "cellFsOpen", 0x80010006)]
        out, r = self.run_diff(a, b)
        self.assertFalse(r["first"][0].get("diffs"))


class LogConvertTest(unittest.TestCase):
    """rpcs3_probe/rpcs3_log2calltrace.py on lines in RPCS3's log formats."""

    def test_convert(self):
        sys.path.insert(0, os.path.join(HERE, "rpcs3_probe"))
        import rpcs3_log2calltrace as l2c
        nid = calltrace.compute_nid("cellSysutilRegisterCallback")
        log = "\n".join([
            "\u00b7! 0:00:00.000100 SYS: RPCS3 v0.0.43",
            "\u00b7T 0:00:01.000001 {PPU[0x1000000] Thread (main_thread) [HLE:0x00010008, LR:0x00012344]} "
            "cellSysutil: cellSysutilRegisterCallback(slot=0, func=*0x5000, userdata=*0x0)",
            "\u00b7E 0:00:01.000002 {PPU[0x1000000] Thread (main_thread) [HLE:0x00010008, LR:0x00012344]} "
            "cellSysutil: 'cellSysutilRegisterCallback' failed with 0x8002b101 : CELL_SYSUTIL_ERROR_VALUE [1]",
            "\u00b7T 0:00:01.000003 {PPU[0x1000000] Thread (main_thread) [0x00012400]} "
            "sys_mutex: sys_mutex_lock(mutex_id=0x85000100, timeout=0x0)",
            "\u00b7T 0:00:01.000004 {PPU[0x1000000] Thread (main_thread) [0x00012400]} "
            "PPU: Syscall 'sys_mutex_lock' (100) finished, r3=0x0",
            "\u00b7T 0:00:01.000005 {PPU[0x1000001] Thread (worker) [libsre: 0x30001000]} "
            "PPU: Syscall 'sys_event_flag_wait' (82) finished, r3=0x0",
            "\u00b7N 0:00:01.000006 {PPU[0x1000000] Thread (main_thread) [HLE:0x00010010, LR:0x00012500]} "
            "cellGame: unrelatedHelper(x=1)",
            "\u00b7W 0:00:01.000007 {PPU[0x1000000] Thread (main_thread) [liblv2: 0x02bd4d60]} "
            "sys_ppu_thread: _sys_ppu_thread_create(): Thread \"_gcm_intr_thread\" created (id=0x1000002, func=*0x2c182d8)",
        ]) + "\n"
        d = tempfile.mkdtemp()
        lp, op = os.path.join(d, "RPCS3.log"), os.path.join(d, "o.jsonl")
        with open(lp, "w", encoding="utf-8") as f:
            f.write(log)
        imports = [{"library": "cellSysutil", "nid": "0x%08x" % nid, "stub": "0x10000"}]
        with open(op, "w") as out:
            n_hle, n_sc, n_drop, arity = l2c.convert(lp, imports, [], False, out)
        self.assertEqual((n_hle, n_sc, n_drop), (1, 1, 1))
        with open(op) as f:
            recs = [json.loads(x) for x in f]
        calls = [r for r in recs if r["type"] == "call"]
        self.assertEqual(calls[0]["name"], "cellSysutilRegisterCallback")
        self.assertEqual(calls[0]["ret"], "0x8002B101")
        self.assertEqual(calls[0]["argc"], 3)
        self.assertEqual(calls[0]["args"][:2], ["0x0", "0x5000"])
        self.assertEqual(calls[0]["lr"], "0x00012344")
        self.assertEqual((calls[1]["sc"], calls[1]["ret"], calls[1]["args"]), (100, "0x0", ["0x85000100", "0x0"]))
        self.assertEqual(arity["cellSysutilRegisterCallback"], 3)
        self.assertEqual({r["tid"]: r["name"] for r in recs if r["type"] == "thread"},
                         {0x1000000: "main_thread", 0x1000001: "worker"})
        threads, _ = l2c.scan_threads_and_arity(lp)
        self.assertEqual(threads[0x1000002], "_gcm_intr_thread")    # named by its creation line


class GdbRigTest(unittest.TestCase):
    """The pure parts of the GDB-stub capture (no RPCS3 needed)."""

    def setUp(self):
        sys.path.insert(0, os.path.join(HERE, "rpcs3_probe"))

    def test_sc_numbers_from_elf(self):
        import struct
        import rpcs3_calltrace
        LI_R11 = 0x39600000          # li r11,N
        SC, NOP, BLR = 0x44000002, 0x60000000, 0x4E800020
        code = [LI_R11 | 141, NOP, SC, BLR,           # sys_timer_usleep
                LI_R11 | 128, 0x7C6B1B78, SC, BLR,    # mr r11,r3 after the li: number unknown
                LI_R11 | 100, BLR, SC]                # a branch before the sc: unknown
        text = b"".join(struct.pack(">I", w) for w in code)
        vaddr, off = 0x10000, 0x40 + 56
        ehdr = bytearray(0x40)
        ehdr[:4] = b"\x7fELF"
        ehdr[0x20:0x28] = struct.pack(">Q", 0x40)
        ehdr[0x36:0x3A] = struct.pack(">HH", 56, 1)
        phdr = struct.pack(">IIQQQQQQ", 1, 5, off, vaddr, vaddr, len(text), len(text), 0x10000)
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "t.elf")
            with open(p, "wb") as f:
                f.write(bytes(ehdr) + phdr + text)
            sites = rpcs3_calltrace.elf_sc_sites(p)
        self.assertEqual(sites, [(vaddr + 8, 141), (vaddr + 24, None), (vaddr + 40, None)])

    def test_fallback_register_layout(self):
        import rsp
        c = rsp.RSPClient()
        c._fallback_registers()
        size = {n: s for n, _o, s in c.reg_layout}
        self.assertEqual(sum(size.values()) * 2, 1112)     # RPCS3's `g` reply length
        self.assertEqual((size["cr"], size["xer"], size["fpscr"], size["lr"]), (4, 4, 4, 8))
        self.assertEqual(c.reg_by_name["lr"][0], 64 * 8 + 8 + 8 + 4)


if __name__ == "__main__":
    unittest.main()
