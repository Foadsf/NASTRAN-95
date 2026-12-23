"""Compare two NASTRAN print files number by number.

The reference files in demoout/ were produced by NASA/COSMIC on SUN Solaris in
May 1995. Page headers, dates, timings and machine names legitimately differ;
every other printed number is compared.

usage: python tests/nascompare.py reference.out new.out [-v]
"""
from __future__ import annotations

import argparse
import difflib
import re
import sys
from dataclasses import dataclass, field

FLOAT = re.compile(r"(?<![\w.])[-+]?(?:\d+\.\d*|\.\d+)(?:[EDed]?[-+]\d+)?(?=HZ|(?![\w.]))")
PAGE = re.compile(r"/ PAGE\s+\d+\s*$")
FATAL = re.compile(
    r"^[ 01+]?\s*\*\*\*\s*(?:USER|SYSTEM|SYS)\s+(?:FATAL|FTL)\b.*", re.I)
# Lines that describe the host, the clock or file-allocation details.
VOLATILE = re.compile(
    r"CPU|WALL|SECONDS|\bSEC\b|SEC\.|TIME TO|MEMORY|CORE|CONSTANTS|DATE:|END TIME|"
    r"SOLARIS|MACHINE|BUFFER|DATA ?BASE|BLOCKS|REEL|TIMING|NASINFO|RIGID FORMAT SERIES|"
    r"BANDIT|ESTIMATE|MICRO|AVERAGE|SPILL|MAXIMUM ACTIVE|ELAPSED", re.I)
ECHO = re.compile(r"^\s*\d+-\s")  # echo of the sorted bulk data
# One row of a line-printer XY plot: the abscissa, then 119 columns of symbols.
XYPLOT = re.compile(r"^([ -]?\s*\d\.\d{4}E[-+]\d\d)(?: ([ I*0A-H]{0,119}))?$")
# Unbalanced loads at the grid points and the residual strain-energy error:
# round-off unless one side is significant.
RESIDUAL = re.compile(r"EPSILON SUB E|^\s*(?:\d+ [TR][123]\s+#\s*)+$")
NOISE = 1e-6


@dataclass
class Line:
    key: str
    vals: list[float]
    table: int
    no: int
    raw: str
    phase_of: list[float] | None = None  # magnitudes, if this row holds phase angles
    marks: list[tuple[int, str]] | None = None  # symbols in a row of an XY plot


@dataclass
class Report:
    ref_lines: int = 0
    matched: int = 0
    values: int = 0
    bad: int = 0
    worst: float = 0.0
    samples: list[str] = field(default_factory=list)
    missing: list[str] = field(default_factory=list)
    extra: int = 0
    flipped: int = 0
    ref_fatal: list[str] = field(default_factory=list)
    new_fatal: list[str] = field(default_factory=list)
    ended: bool = False


def _num(text: str) -> float:
    text = text.upper().replace("D", "E")
    m = re.fullmatch(r"([-+]?[\d.]+)E?([-+]\d+)", text)
    return float(f"{m[1]}E{m[2]}") if m else float(text)


def same_marks(x: Line, y: Line) -> bool:
    """Plot symbols may land one column away because of rounding."""
    p, q = x.marks or [], y.marks or []
    return all(any(abs(c - d) <= 1 for d, _ in b) for a, b in ((p, q), (q, p)) for c, _ in a)


def load(path: str) -> tuple[list[Line], list[str], bool]:
    out: list[Line] = []
    fatals: list[str] = []
    ended = False
    table = 0
    title = ""
    polar = -1  # table printed as rows of magnitudes, each followed by phase angles
    with open(path, encoding="latin-1", newline=None) as fh:
        for no, raw in enumerate(fh, 1):
            raw = raw.rstrip()
            if PAGE.search(raw):
                table += 1
                continue
            if "END OF JOB" in raw:
                ended = True
            if FATAL.match(raw):
                fatals.append(" ".join(raw[1:].split()))
            body = raw[1:]
            # A new spaced-out title ("D I S P L A C E M E N T") starts a table.
            if "MAGNITUDE/PHASE" in raw:
                polar = table
            if re.search(r"(?:\b[A-Z] ){5}", body):
                now = " ".join(body.split())
                if now != title:
                    table += 1
                    title = now
            if VOLATILE.search(raw):
                continue
            if ECHO.match(body):
                continue
            m = XYPLOT.match(body)
            marks = None
            if m:
                body = m[1]
                marks = [(c, s) for c, s in enumerate(m[2] or "") if s not in " I"]
            vals = [_num(t) for t in FLOAT.findall(body)]
            if not vals:
                continue
            key = " ".join(FLOAT.sub("#", body).split())
            if RESIDUAL.search(key) and max(map(abs, vals)) < NOISE:
                continue
            line = Line(key, vals, table, no, raw, marks=marks)
            if polar == table and out and out[-1].no == no - 1 and len(vals) + 1 == len(out[-1].vals):
                line.phase_of = out[-1].vals[1:]
            elif polar == table and out and out[-1].no == no - 1 and len(vals) == len(out[-1].vals) \
                    and out[-1].phase_of is None:
                line.phase_of = out[-1].vals
            out.append(line)
    return out, fatals, ended


def compare(ref: str, new: str, rtol: float = 2e-3, atol: float = 1e-4) -> Report:
    """atol is relative to the largest value in the same table."""
    a, ref_fatal, _ = load(ref)
    b, new_fatal, ended = load(new)
    rep = Report(ref_lines=len(a), ref_fatal=ref_fatal, new_fatal=new_fatal, ended=ended)
    pairs: list[tuple[Line, Line]] = []
    ka, kb = [x.key for x in a], [x.key for x in b]
    if ka == kb:
        pairs = list(zip(a, b))
    else:
        sm = difflib.SequenceMatcher(None, ka, kb, autojunk=False)
        for tag, i1, i2, j1, j2 in sm.get_opcodes():
            if tag == "equal":
                pairs += zip(a[i1:i2], b[j1:j2])
            else:
                rep.missing += [f"{x.no}: {x.raw.strip()[:110]}" for x in a[i1:i2]]
                rep.extra += j2 - j1
    rep.matched = len(pairs)
    # The sign of a mode shape is arbitrary; the sign of anything else is not.
    with open(ref, encoding="latin-1") as fh:
        modal = re.search(r"E I G E N V A L U E|EIGENVALUE ANALYSIS|EIGENVECTOR", fh.read()) is not None
    tables: dict[int, list[tuple[Line, Line]]] = {}
    for x, y in pairs:
        if x.marks is not None or y.marks is not None:
            rep.values += 1
            if not same_marks(x, y):
                rep.bad += 1
                rep.worst = 1.0
                rep.samples.append(f"ref {x.no} / new {y.no}: plot symbols | {x.raw.strip()[:100]}")
        tables.setdefault(x.table, []).append((x, y))
    for rows in tables.values():
        # Scale of each printed column in this table, for round-off noise.
        scale: dict[tuple[int, int], float] = {}
        for x, _ in rows:
            for c, v in enumerate(x.vals):
                k = (len(x.vals), c)
                scale[k] = max(scale.get(k, 0.0), abs(v))
        groups = [("+", 1.0), ("-", -1.0)] if modal else [("+", 1.0)]
        best = None
        for name, sign in groups:
            bad = []
            for x, y in rows:
                top = max(scale[(len(x.vals), c)] for c in range(len(x.vals)))
                for c, (p, q) in enumerate(zip(x.vals, y.vals)):
                    if x.phase_of:
                        # The phase of a zero amplitude means nothing; angles wrap.
                        if abs(x.phase_of[c]) < 1e-6 * max(map(abs, x.phase_of)) or not max(x.phase_of):
                            continue
                        turns = abs(p - q) / (180.0 if modal else 360.0)
                        if abs(turns - round(turns)) < 1e-4:
                            continue
                        sign = 1.0
                    d = abs(p - sign * q)
                    if d <= rtol * max(abs(p), abs(q)) or d <= atol * top:
                        continue
                    bad.append((d / max(abs(p), abs(q)), x, y, p, q))
            if best is None or len(bad) < len(best[1]):
                best = (name, bad)
            if not bad:
                break
        assert best
        rep.values += sum(len(x.vals) for x, _ in rows)
        rep.flipped += best[0] == "-"
        rep.bad += len(best[1])
        for rel, x, y, p, q in best[1]:
            rep.worst = max(rep.worst, rel)
            if len(rep.samples) < 400:
                rep.samples.append(f"ref {x.no} / new {y.no}: {p:g} vs {q:g} | {x.raw.strip()[:100]}")
    return rep


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("reference")
    ap.add_argument("new")
    ap.add_argument("-v", action="store_true")
    ns = ap.parse_args()
    r = compare(ns.reference, ns.new)
    print(f"lines {r.matched}/{r.ref_lines} (+{r.extra} new), values {r.values}, "
          f"differ {r.bad}, worst {r.worst:.2g}, sign-flipped tables {r.flipped}")
    print("ended:", r.ended, "| ref fatal:", r.ref_fatal, "| new fatal:", r.new_fatal)
    n = 400 if ns.v else 12
    for s in r.samples[:n]:
        print("  DIFF", s)
    for s in r.missing[:n]:
        print("  MISSING", s)
    return 0


if __name__ == "__main__":
    sys.exit(main())
