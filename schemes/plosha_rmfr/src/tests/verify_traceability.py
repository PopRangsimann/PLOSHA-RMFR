#!/usr/bin/env python3
"""T16: hard-check the paper-to-code traceability matrix.

Every row of docs/evidence/traceability.tsv claims that one piece of
References/PLOSHA-RMFR.tex (an equation, algorithm step, parameter,
experiment setting, figure or platform statement) is implemented at a
given place in the code and checked by a given test.  This script refuses
to trust any of that.  It fails unless, for every row:

  * the tex anchor text is really at the cited tex line(s);
  * every equation environment of the tex is covered by an EQ row
    (no equation can be silently left out of the matrix);
  * every code regex resolves to a real line (exactly one if suffixed #1);
  * every "absent" regex (the witness of a mismatch) does NOT match;
  * every referenced test message is in that test's source code and appears
    as "pass: <message>" inside that test's section of the run_tests.sh log,
    the section ends with ">> RESULT: PASS", and no FAIL line carries it;
  * the status rules hold (MATCH needs code + test; PARTIAL/MISMATCH need a
    witness; every non-MATCH row explains itself in the note).

It then writes docs/evidence/TRACEABILITY.md with the resolved file:line of
every claim and an appendix of every "tex N" citation in the code.

  --selftest plants corruptions in an in-memory copy of the matrix, tex,
  code and log and requires each one to be reported, so the checker itself
  cannot pass vacuously.

Usage: verify_traceability.py --log <run_tests log> [--md OUT] [--selftest]
"""
import argparse
import collections
import copy
import os
import re
import sys

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(TESTS_DIR, "..", "..", "..", ".."))
SRC = "schemes/plosha_rmfr/src/"
FILES = {
    "E": SRC + "engine.cpp", "P": SRC + "phases.cpp", "PH": SRC + "phases.hpp",
    "C": SRC + "config.hpp", "X": SRC + "experiments.cpp", "CR": SRC + "crypto.cpp",
    "PV": SRC + "provenance.cpp", "SN": SRC + "sev_snp_attest.cpp",
    "ST": "plots/stats.py", "PL": "plots/plot_experiments.py",
    "AWS": "aws/launch_full_run.sh", "EM": "aws/expected_measurement.txt",
    "SNP": SRC + "tests/test_tee_hardware_snp.sh", "RT": SRC + "tests/run_tests.sh",
    "TEX": "References/PLOSHA-RMFR.tex",
    "AV": "docs/evidence/aws_run6/verify_full_run.log",
    "AM": "docs/evidence/aws_run6/run_metadata_exp1_A.txt",
}
# test prefix -> (test source, run_tests.sh section)
TESTS = {
    "TE": (SRC + "tests/test_equations.cpp", "T2"),
    "TC": (SRC + "tests/test_crypto.cpp", "T3"),
    "TG": (SRC + "tests/test_engine.cpp", "T4"),
    "TF": (SRC + "tests/test_planted_faults.sh", "T11"),
    "TS": (SRC + "tests/test_snp_selftest.sh", "T13"),
    "TP": (SRC + "tests/test_paper_trace.cpp", "T14"),
    "TT": (SRC + "tests/test_stats.py", "T15"),
}
STATUSES = {"MATCH", "PARTIAL", "MISMATCH", "IMPLICIT", "PROOF", "ANALYTIC", "DISCLOSE",
            "ADDITION", "PAPER", "PENDING-AWS"}
NEEDS_TEST = {"MATCH", "PROOF", "ANALYTIC", "DISCLOSE", "IMPLICIT", "ADDITION", "PENDING-AWS"}
NEEDS_CODE = {"MATCH", "PROOF", "ANALYTIC", "DISCLOSE", "IMPLICIT", "ADDITION", "PENDING-AWS"}
COLS = ["id", "kind", "tex", "anchor", "claim", "code", "absent", "tests", "status", "note"]
ENV_RE = re.compile(r"\\begin\{(equation|align|gather|multline|eqnarray)(\*?)\}")


def read(path):
    with open(os.path.join(ROOT, path), encoding="utf-8", errors="replace") as f:
        return f.read()


def load_rows(path):
    rows = []
    with open(path, encoding="utf-8") as f:
        header = f.readline().rstrip("\n").split("\t")
        if header != COLS:
            raise SystemExit(f"bad header {header}")
        for n, line in enumerate(f, 2):
            parts = line.rstrip("\n").split("\t")
            if len(parts) != len(COLS):
                raise SystemExit(f"line {n}: {len(parts)} columns")
            rows.append(dict(zip(COLS, parts)))
    return rows


def nows(s):
    """Whitespace-insensitive form of tex text (line breaks inside formulas vary)."""
    return re.sub(r"\s+", "", s)


def split(s):
    return [x for x in (p.strip() for p in s.split(" ;; ")) if x]


def tex_envs(tex_lines):
    """Top-level display-math environments: (begin_line, end_line, body)."""
    envs, i = [], 0
    while i < len(tex_lines):
        m = ENV_RE.search(tex_lines[i])
        if m and not tex_lines[i].lstrip().startswith("%"):
            name = m.group(1) + m.group(2)
            end_tok = "\\end{" + name + "}"
            j = i
            while end_tok not in tex_lines[j]:
                j += 1
            envs.append((i + 1, j + 1, "\n".join(tex_lines[i:j + 1])))
            i = j + 1
        else:
            i += 1
    return envs


def log_sections(log_text):
    """section id (T2, T11, ...) -> list of lines, plus result flag."""
    secs, cur = {}, None
    lines = log_text.splitlines()
    for k, line in enumerate(lines):
        m = re.match(r"^  (T\d+(?:\+T\d+)?(?:-SNP)?): ", line)
        if m and k > 0 and lines[k - 1].startswith("====="):
            if cur != m.group(1):  # a test may echo its own banner inside its section
                cur = m.group(1)
                secs[cur] = {"lines": [], "pass": False}
            continue
        if cur:
            if line.startswith(">> RESULT: PASS"):
                secs[cur]["pass"] = True
                cur = None
            elif line.startswith(">> RESULT: FAIL"):
                cur = None
            else:
                secs[cur]["lines"].append(line)
    return secs


def resolve(spec, files):
    """'FILE:regex[#1]' -> (witness, key, pattern, list of line numbers, err)."""
    witness = spec.startswith("W:")
    if witness:
        spec = spec[2:]
    key, _, pat = spec.partition(":")
    exact = pat.endswith("#1")
    if exact:
        pat = pat[:-2]
    if key not in FILES:
        return witness, key, pat, [], f"unknown file key {key!r}"
    try:
        rx = re.compile(pat)
    except re.error as e:
        return witness, key, pat, [], f"bad regex {pat!r}: {e}"
    text = files[key]
    hits = [n for n, line in enumerate(text.splitlines(), 1) if rx.search(line)]
    if not hits and "\\n" in pat:
        hits = [text.count("\n", 0, m.start()) + 1 for m in rx.finditer(text)]
    if not hits:
        return witness, key, pat, hits, f"{FILES[key]}: no line matches {pat!r}"
    if exact and len(hits) != 1:
        return witness, key, pat, hits, f"{FILES[key]}: {pat!r} must match exactly once, matched {len(hits)}"
    return witness, key, pat, hits, None


def check(rows, tex_text, files, sources, log_text):
    errs = []
    E = lambda rid, msg: errs.append(f"{rid}: {msg}")
    tex_lines = tex_text.splitlines()
    envs = tex_envs(tex_lines)
    secs = log_sections(log_text)
    resolved = {}

    ids = collections.Counter(r["id"] for r in rows)
    for rid, c in ids.items():
        if c > 1:
            E(rid, f"duplicate id ({c} rows)")

    env_by_begin = {b: (b, e, body) for b, e, body in envs}
    covered = set()
    for r in rows:
        rid, st = r["id"], r["status"]
        if st not in STATUSES:
            E(rid, f"unknown status {st!r}")
        if st not in ("MATCH", "PROOF", "ANALYTIC") and not r["note"].strip():
            E(rid, f"status {st} without a note explaining it")
        # --- tex anchor
        if r["kind"] == "EQ":
            if not r["tex"].isdigit() or int(r["tex"]) not in env_by_begin:
                E(rid, f"tex {r['tex']} is not the first line of an equation environment")
            else:
                b, e, body = env_by_begin[int(r["tex"])]
                covered.add(b)
                if not r["anchor"] or nows(r["anchor"]) not in nows(body):
                    E(rid, f"anchor {r['anchor']!r} not in tex {b}-{e}")
        elif r["tex"] != "-":
            m = re.fullmatch(r"(\d+)(?:-(\d+))?", r["tex"])
            if not m:
                E(rid, f"bad tex field {r['tex']!r}")
            else:
                a = int(m.group(1)); b = int(m.group(2) or a)
                window = "\n".join(tex_lines[max(0, a - 4):b + 3])
                if not r["anchor"] or nows(r["anchor"]) not in nows(window):
                    E(rid, f"anchor {r['anchor']!r} not near tex {r['tex']}")
        # --- code
        real_code, witness = [], False
        locs = []
        for spec in split(r["code"]):
            w, key, pat, hits, err = resolve(spec, files)
            if err:
                E(rid, err)
                continue
            locs.append((w, FILES[key], hits))
            if w:
                witness = True
            else:
                real_code.append(spec)
        for spec in split(r["absent"]):
            key, _, pat = spec.partition(":")
            if key not in FILES:
                E(rid, f"unknown file key {key!r} in absent")
                continue
            if re.search(pat, files[key], re.M):
                E(rid, f"absent-witness {pat!r} DOES match {FILES[key]} (mismatch no longer holds or row is wrong)")
            witness = True
        # --- tests
        tests_ok = []
        for t in split(r["tests"]):
            pre, _, rest = t.partition(":")
            if pre not in TESTS:
                E(rid, f"unknown test prefix {pre!r}")
                continue
            msg, _, src_sub = rest.partition("||")
            src_path, sec = TESTS[pre]
            needle = src_sub or msg
            if needle not in sources[pre]:
                E(rid, f"test message not in {src_path}: {needle!r}")
            s = secs.get(sec)
            if s is None:
                E(rid, f"log has no section {sec}")
                continue
            if not s["pass"]:
                E(rid, f"log section {sec} did not end with RESULT: PASS")
            got = [l for l in s["lines"] if l.strip().startswith("pass: " + msg)]
            bad = [l for l in s["lines"] if l.strip().startswith("FAIL") and msg in l]
            if not got:
                E(rid, f"no 'pass: {msg}' in log section {sec}")
            if bad:
                E(rid, f"FAIL line for {msg!r} in log section {sec}")
            if got and not bad:
                tests_ok.append((sec, msg))
        # --- status rules
        if st in NEEDS_CODE and not real_code:
            E(rid, f"status {st} without any code reference")
        if st in NEEDS_TEST and not split(r["tests"]):
            E(rid, f"status {st} without any test")
        if st in ("PARTIAL", "MISMATCH") and not (witness or split(r["tests"])):
            E(rid, f"status {st} without a witness (absent regex, W: anchor or test)")
        if st == "PAPER" and not split(r["absent"]):
            E(rid, "PAPER row needs an absent regex on the tex")
        resolved[rid] = (locs, tests_ok)

    for b, e, _ in envs:
        if b not in covered:
            errs.append(f"tex {b}-{e}: equation environment not covered by any EQ row")
    return errs, resolved, envs


def citations(files_all):
    """Every 'tex N' / 'tex N-M' citation in code, with the tex line it hits now."""
    out = []
    rx = re.compile(r"\btex[ ~:]+(\d{3,4})(?:\s*[-–]\s*(\d{3,4}))?")
    for path in files_all:
        for n, line in enumerate(read(path).splitlines(), 1):
            for m in rx.finditer(line):
                out.append((path, n, m.group(0), int(m.group(1)), line.strip()[:110]))
    return out


def code_files():
    out = []
    for base in (SRC, "plots/", "aws/"):
        for dp, _, fns in os.walk(os.path.join(ROOT, base)):
            for fn in fns:
                if fn.endswith((".cpp", ".hpp", ".py", ".sh")) and fn != "verify_traceability.py":
                    out.append(os.path.relpath(os.path.join(dp, fn), ROOT))
    return sorted(out)


def md_escape(s):
    return s.replace("|", "\\|").replace("\n", " ")


def write_md(out_path, rows, resolved, envs, tex_lines, log_path):
    counts = collections.Counter(r["status"] for r in rows)
    kinds = collections.Counter(r["kind"] for r in rows)
    L = []
    L.append("# PLOSHA-RMFR traceability matrix (generated)\n")
    L.append("Generated by `schemes/plosha_rmfr/src/tests/verify_traceability.py` from "
             "`docs/evidence/traceability.tsv`. Do not edit by hand.\n")
    L.append(f"- Test log: `{os.path.basename(log_path)}` (run_tests.sh evidence log; a copy is kept in docs/evidence/logs/)")
    L.append(f"- Equation environments in the tex: {len(envs)}, covered by EQ rows: {len(envs)} (all, enforced)")
    L.append(f"- Rows: {len(rows)} (" + ", ".join(f"{k} {v}" for k, v in sorted(kinds.items())) + ")")
    L.append("- Status: " + ", ".join(f"{k} {v}" for k, v in sorted(counts.items())) + "\n")
    L.append("Status meanings: MATCH = code does what the tex says and a test proves it; PROOF = a step of a "
             "security/correctness proof whose premise is enforced in code and tested; ANALYTIC = cost-analysis "
             "formula whose terms are the measured quantities; DISCLOSE = value fixed in code but not stated in "
             "the tex; IMPLICIT = tuple the tex names but the code keeps as separate fields; ADDITION = code "
             "behaviour the tex does not describe; PARTIAL / MISMATCH = the code differs from the tex (the "
             "difference is proven by a witness: a regex that must not match, a W: anchor, or a test); PAPER = "
             "problem in the tex itself; PENDING-AWS = configured, only observable on the AWS SEV-SNP run.\n")
    order = ["MISMATCH", "PARTIAL", "PAPER", "ADDITION", "IMPLICIT", "PENDING-AWS"]
    L.append("## Differences between code and paper\n")
    L.append("| id | tex | claim | status | what differs |")
    L.append("|---|---|---|---|---|")
    for st in order:
        for r in rows:
            if r["status"] == st:
                L.append(f"| {r['id']} | {r['tex']} | {md_escape(r['claim'])} | {st} | {md_escape(r['note'])} |")
    L.append("\n## Full matrix\n")
    L.append("| id | tex | claim | code (resolved) | tests (log section) | status | note |")
    L.append("|---|---|---|---|---|---|---|")
    for r in rows:
        locs, tests_ok = resolved.get(r["id"], ([], []))
        code = "<br>".join(("witness " if w else "") + f"`{p}:{','.join(map(str, h[:4]))}`" for w, p, h in locs)
        tests = "<br>".join(f"{s}: {md_escape(m)}" for s, m in tests_ok)
        L.append(f"| {r['id']} | {r['tex']} | {md_escape(r['claim'])} | {code} | {tests} | {r['status']} | {md_escape(r['note'])} |")
    L.append("\n## Appendix: every `tex N` citation in the code, and what that tex line is now\n")
    L.append("These are comments; they do not affect results. Line numbers moved when the tex was edited, so "
             "a citation can point at the wrong place. Compare the cited line with the comment.\n")
    L.append("| code | cites | tex line now |")
    L.append("|---|---|---|")
    for src_path, n, cite, tl, _ in citations(code_files()):
        now = tex_lines[tl - 1].strip()[:90] if 0 < tl <= len(tex_lines) else "(beyond end of tex)"
        L.append(f"| `{src_path}:{n}` | {md_escape(cite)} | {md_escape(now)} |")
    with open(out_path, "w", encoding="utf-8") as f:
        f.write("\n".join(L) + "\n")


def selftest(rows, tex_text, files, sources, log_text):
    base_errs, _, _ = check(rows, tex_text, files, sources, log_text)
    if base_errs:
        print("  FAIL: self-test needs a clean baseline", file=sys.stderr)
        return 1
    byid = {r["id"]: i for i, r in enumerate(rows)}
    first_eq = next(r for r in rows if r["kind"] == "EQ" and r["status"] == "MATCH" and r["tests"] and r["code"])
    # A difference row with a witness. When the matrix has none left (every
    # difference fixed), a planted PARTIAL row stands in for it.
    witness_row = next((r for r in rows if r["status"] in ("PARTIAL", "MISMATCH")), None)
    if witness_row is None:
        witness_row = copy.deepcopy(first_eq)
        witness_row.update(id="PLANTED-W", status="PARTIAL", absent="E:planted_witness_marker",
                           note="planted difference row for the self-test")
        wrows = copy.deepcopy(rows) + [witness_row]
    else:
        wrows = rows
    wbyid = {r["id"]: i for i, r in enumerate(wrows)}
    msg = split(first_eq["tests"])[0].partition(":")[2].partition("||")[0]
    eq_line = int(first_eq["tex"])
    cases = []

    def case(name, expect, rows_=None, tex_=None, files_=None, log_=None, sources_=None):
        cases.append((name, expect, rows_ or rows, tex_ or tex_text, files_ or files, sources_ or sources, log_ or log_text))

    r2 = copy.deepcopy(rows); del r2[byid[first_eq["id"]]]
    case("EQ row removed -> equation uncovered", f"tex {eq_line}-", rows_=r2)
    r2 = copy.deepcopy(rows); r2[byid[first_eq["id"]]]["anchor"] = "\\nonexistent{anchor}"
    case("anchor changed -> not found in tex", f"{first_eq['id']}: anchor", rows_=r2)
    tl = tex_text.splitlines(); tl.insert(eq_line - 1, "% planted line")
    case("tex shifted by a line -> cited line wrong", f"{first_eq['id']}: tex {eq_line} is not", tex_="\n".join(tl))
    f2 = dict(files)
    spec = split(first_eq["code"])[0]
    key = spec.partition(":")[0]
    f2[key] = re.sub(spec.partition(":")[2].rstrip("#1"), "/*planted*/", files[key])
    case("code line deleted -> regex unresolved", f"{first_eq['id']}: {FILES[key]}: no line", files_=f2)
    case("pass line removed from log", f"{first_eq['id']}: no 'pass: {msg}'",
         log_="\n".join(l for l in log_text.splitlines() if not l.strip().startswith("pass: " + msg)))
    case("FAIL line added to log", f"{first_eq['id']}: FAIL line",
         log_=log_text.replace("  pass: " + msg, "  pass: " + msg + "\n  FAIL [planted] " + msg, 1))
    case("section result flipped", "did not end with RESULT: PASS",
         log_=log_text.replace(">> RESULT: PASS", ">> RESULT: FAIL", 1))
    s2 = dict(sources); pre = split(first_eq["tests"])[0].partition(":")[0]
    s2[pre] = sources[pre].replace(msg, "planted-renamed")
    case("test message removed from source", f"{first_eq['id']}: test message not in", sources_=s2)
    # The witness row's "absent" regex starts to match (the difference was
    # fixed, or the row is wrong).
    wspec = split(witness_row["absent"])[0]
    wkey, _, wpat = wspec.partition(":")
    f3 = dict(files)
    f3[wkey] = files[wkey] + "\n" + (wpat if witness_row["id"] == "PLANTED-W" else re.sub(r"\\(.)", r"\1", wpat)) + "\n"
    case("mismatch fixed/absent regex now matches", f"{witness_row['id']}: absent-witness", rows_=wrows, files_=f3)
    r3 = copy.deepcopy(wrows); w = r3[wbyid[witness_row["id"]]]
    w["absent"] = ""; w["tests"] = ""; w["code"] = " ;; ".join(c for c in split(w["code"]) if not c.startswith("W:"))
    case("mismatch without witness", f"{witness_row['id']}: status {witness_row['status']} without a witness", rows_=r3)
    r4 = copy.deepcopy(rows); r4[byid[first_eq["id"]]]["tests"] = ""
    case("MATCH without test", f"{first_eq['id']}: status MATCH without any test", rows_=r4)
    r5 = copy.deepcopy(wrows); r5[wbyid[witness_row["id"]]]["note"] = ""
    case("non-MATCH without note", f"{witness_row['id']}: status {witness_row['status']} without a note", rows_=r5)
    r6 = copy.deepcopy(rows); r6.append(copy.deepcopy(rows[0]))
    case("duplicate id", f"{rows[0]['id']}: duplicate id", rows_=r6)
    r7 = copy.deepcopy(rows); r7[byid[first_eq["id"]]]["code"] += " ;; E:x#1"
    case("#1 regex matching many lines", f"{first_eq['id']}: {FILES['E']}: 'x' must match exactly once", rows_=r7)

    failures = 0
    for name, expect, r_, t_, f_, s_, l_ in cases:
        errs, _, _ = check(r_, t_, f_, s_, l_)
        if any(expect in e for e in errs):
            print(f"  pass: verifier detects: {name}")
        else:
            print(f"  FAIL: verifier missed: {name} (expected '{expect}', got {errs[:3]})", file=sys.stderr)
            failures += 1
    return failures


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tsv", default=os.path.join(ROOT, "docs/evidence/traceability.tsv"))
    ap.add_argument("--log", required=True)
    ap.add_argument("--md", default=None)
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args()

    rows = load_rows(a.tsv)
    tex_text = read(FILES["TEX"])
    files = {k: read(v) for k, v in FILES.items()}
    sources = {k: read(v[0]) for k, v in TESTS.items()}
    with open(a.log, encoding="utf-8", errors="replace") as f:
        log_text = f.read()

    print("========================================")
    print("  T16: paper-to-code traceability matrix")
    print("========================================")
    errs, resolved, envs = check(rows, tex_text, files, sources, log_text)
    for e in errs:
        print(f"  FAIL: {e}", file=sys.stderr)
    counts = collections.Counter(r["status"] for r in rows)
    if not errs:
        print(f"  pass: all {len(envs)} tex equation environments are covered by an EQ row")
        print(f"  pass: all {len(rows)} matrix rows resolve to tex, code and passing tests")
        print("  pass: status counts " + ", ".join(f"{k}={v}" for k, v in sorted(counts.items())))
    fails = len(errs)
    if a.selftest:
        fails += selftest(rows, tex_text, files, sources, log_text)
    if a.md and not errs:
        a.md = os.path.abspath(a.md)
        write_md(a.md, rows, resolved, envs, tex_text.splitlines(), a.log)
        print(f"  pass: wrote {os.path.relpath(a.md, ROOT)}")
    print("PASS" if fails == 0 else f"FAIL ({fails} problem(s))")
    return 0 if fails == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
