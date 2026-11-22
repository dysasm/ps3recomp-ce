"""Register-caching emission for lifted SPU code (spu_lifter.py --regcache).

The plain lift keeps every SPU register in ctx->gpr[], a u128 union. clang gives
union accesses char ("may alias anything") TBAA, and every local-store write is a
byte store too, so each lifted instruction is a load and a store through ctx, and
the LS base (ctx->ls) and the diagnostic gates (g_spu_ls_rdiag / wdiag) are
reloaded at every lqd/stqd. In a hot loop that is most of the work.

This pass rewrites each lifted function so that within it the registers live in
C locals (u128 rN), which the compiler keeps in vector registers or spills where
it chooses, and the LS base and gates are read once on entry:

  * on entry every register the function touches is loaded from ctx->gpr[];
  * a statement that only computes on registers and local store ("pure") uses the
    locals; LS access goes through spu_ls_read128_h / spu_ls_write128_h with the
    hoisted base and gates (spu_context.h), same bytes as spu_ls_read128/write128;
  * before any other statement (branch out of the function, call, channel op,
    stop, indirect branch, ...) the registers the function writes are stored back
    to ctx->gpr[], and the statement runs exactly as the plain lift has it; the
    locals are reloaded lazily before the next pure statement or label;
  * a conditional exit `if (cond) { exit }` keeps cond on the locals and stores
    back only inside the taken branch, so a loop with an early exit pays nothing
    per iteration.

Labels (goto targets) are always reached with the locals current, so the
intra-function control flow is unchanged.

Each function is emitted three times:
    NAME_ref  the plain lift (old output), internal targets renamed to *_ref
    NAME_rc   the register-cached body,   internal targets renamed to *_rc
    NAME      the registered entry: g_spu_rc_mode == 0 tail-calls NAME_rc,
              otherwise spu_rc_enter() (runtime/spu/spu_regcache.c) runs the old
              lift (mode 1, for in-run A/B) or both lifts on the same state and
              compares registers, LS, pc and the pending transfer (mode 2).
A chain that leaves through the drain (SPU_DIRECT's trampoline fallback) stays in
whichever version it was running. Mode 2 compares only entries whose whole chain
(everything reachable through direct branches and calls inside the image) has no
channel op, stop or indirect branch, so running it twice has no outside effect.
"""
import re

_GPR = re.compile(r"ctx->gpr\[(\d+)\]")
_LSR = "spu_ls_read128(ctx, "
_LSW = "spu_ls_write128(ctx, "
# Statements with any of these are not "pure" even if no ctx remains.
_BARRIER_TOK = re.compile(
    r"\b(return|goto_out|g_spu_trampoline_fn|spu_halt|spu_stop|spu_unsupported|"
    r"spu_trace_\w+|fprintf|SPU_\w+|spu_rdch|spu_wrch|spu_rchcnt|spu_drain_call|"
    r"spu_img_restore|spu_indirect_branch\w*|spu_link)\b|spu_func_[0-9A-F]{8}")
# Make the image impure for the differential check (side effects outside LS/regs).
_IMPURE_TOK = re.compile(
    r"\b(spu_rdch|spu_wrch|spu_rchcnt|spu_stop|spu_halt|spu_unsupported|"
    r"spu_indirect_branch|SPU_IB_DISPATCH|fprintf|spu_trace_\w+)\b")
_FUNC = re.compile(r"\b(\w*spu_func_[0-9A-F]{8})\b")


def _subst(s):
    s = _GPR.sub(lambda m: "r" + m.group(1), s)
    s = s.replace(_LSR, "spu_ls_read128_h(_ls, _rd, ctx, ")
    s = s.replace(_LSW, "spu_ls_write128_h(_ls, _wd, ctx, ")
    return s


def _is_pure(s):
    t = _subst(s).replace("_ls, _rd, ctx, ", "").replace("_ls, _wd, ctx, ", "")
    return not re.search(r"\bctx\b", t) and not _BARRIER_TOK.search(t)


def _split_if(s):
    """'if (COND) REST' -> (COND, REST) with balanced parentheses, else None."""
    if not s.startswith("if ("):
        return None
    depth = 0
    for i in range(3, len(s)):
        c = s[i]
        if c == "(":
            depth += 1
        elif c == ")":
            depth -= 1
            if depth == 0:
                return s[4:i], s[i + 1:].strip()
    return None


def _no_fallthrough(body):
    b = body.strip()
    return ("SPU_DIRECT(" in b or "SPU_RET(" in b or "SPU_RET_REG(" in b
            or re.search(r"\breturn\s*;\s*\}$", b) is not None
            or re.search(r"SPU_TAILCALL\(", b) is not None)


def _rename(s, names, suffix):
    return _FUNC.sub(lambda m: m.group(1) + suffix if m.group(1) in names else m.group(1), s)


def transform(body_lines, names):
    """Register-cached body for one function (lines without indentation)."""
    body_lines = [ln.strip() for ln in body_lines]
    used, written = set(), set()
    for ln in body_lines:
        if ln.endswith(":"):
            continue
        sp = _split_if(ln)
        if _is_pure(ln):
            for m in _GPR.finditer(ln):
                used.add(int(m.group(1)))
            m = re.match(r"ctx->gpr\[(\d+)\]\s*=", ln)
            if m:
                written.add(int(m.group(1)))
        elif sp and _is_pure("if (" + sp[0] + ") ;"):
            for m in _GPR.finditer(sp[0]):
                used.add(int(m.group(1)))
    used |= written
    regs = sorted(used)
    flush = " ".join(f"ctx->gpr[{n}] = r{n};" for n in sorted(written))
    reload = " ".join(f"r{n} = ctx->gpr[{n}];" for n in regs)
    out = ["uint8_t* const _ls = ctx->ls;",
           "const int _rd = g_spu_ls_rdiag, _wd = g_spu_ls_wdiag;",
           "(void)_ls; (void)_rd; (void)_wd;"]
    for i in range(0, len(regs), 8):
        out.append("u128 " + ", ".join(f"r{n} = ctx->gpr[{n}]" for n in regs[i:i + 8]) + ";")
    mode = "L"   # L: locals current; C: ctx->gpr current, locals stale
    for ln in body_lines:
        if ln.endswith(":"):
            if mode == "C" and reload:
                out.append(reload)
            mode = "L"
            out.append(ln)
            continue
        if _is_pure(ln):
            if mode == "C" and reload:
                out.append(reload)
            mode = "L"
            out.append(_subst(_rename(ln, names, "_rc")))
            continue
        ln_c = _rename(ln, names, "_rc")
        sp = _split_if(ln_c)
        if sp and _is_pure("if (" + sp[0] + ") ;") and sp[1].startswith("{") and sp[1].endswith("}"):
            if mode == "L":
                inner = sp[1][1:-1].strip()
                tail = "" if _no_fallthrough(sp[1]) or not reload else " " + reload
                out.append(f"if ({_subst(sp[0])}) {{ {flush} {inner}{tail} }}")
            else:
                out.append(ln_c)
            continue
        if mode == "L" and flush:
            out.append(flush)
        mode = "C"
        out.append(ln_c)
    if mode == "L" and flush:
        out.append(flush)   # falls off the end
    return out


def emit_functions(lifter):
    """C source lines for every function of the image (three versions each)."""
    funcs = lifter.functions
    names = {f.name for f in funcs}
    weak = "__attribute__((weak)) " if getattr(lifter, "weak_emit", False) else ""
    # chain-purity for the differential check
    pure = {}
    succ = {}
    for f in funcs:
        txt = "\n".join(f.body_lines)
        refs = set(_FUNC.findall(txt))
        pure[f.name] = not _IMPURE_TOK.search(txt) and refs <= names
        succ[f.name] = refs & names
    safe = {}
    for f in funcs:
        seen, todo, ok = set(), [f.name], True
        while todo and ok:
            n = todo.pop()
            if n in seen:
                continue
            seen.add(n)
            ok = pure[n]
            todo.extend(succ[n] - seen)
        safe[f.name] = ok
    L = ["/* --regcache: NAME_ref = plain lift, NAME_rc = registers in locals, NAME = entry"
         " (tools/spu_regcache.py) */",
         "extern volatile int g_spu_rc_mode;",
         "void spu_rc_enter(spu_context* ctx, void (*rc)(spu_context*), void (*ref)(spu_context*), int safe);"]
    for f in funcs:
        L.append(f"static void {f.name}_ref(spu_context* ctx);")
        L.append(f"static void {f.name}_rc(spu_context* ctx);")
    L.append("")
    for f in funcs:
        L.append(f"static void {f.name}_ref(spu_context* ctx) {{")
        for b in f.body_lines:
            b = _rename(b, names, "_ref")
            L.append(b if b.endswith(":") else f"    {b}")
        L.append("}")
        L.append("")
        L.append(f"static void {f.name}_rc(spu_context* ctx) {{")
        for b in transform(f.body_lines, names):
            L.append(b if b.endswith(":") else f"    {b}")
        L.append("}")
        L.append("")
        L.append(f"void {weak}{f.name}(spu_context* ctx) {{")
        L.append(f"    if (__builtin_expect(g_spu_rc_mode != 0, 0)) {{ spu_rc_enter(ctx, {f.name}_rc, "
                 f"{f.name}_ref, {1 if safe[f.name] else 0}); return; }}")
        L.append(f"    SPU_TAILCALL({f.name}_rc(ctx));")
        L.append("}")
        L.append("")
    return L
