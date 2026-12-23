#!/usr/bin/env python3
"""Run NASA's 132 demonstration problems and compare them with demoout/.

usage: python tests/run_demos.py path/to/nastran [deck ...] [-j N] [--work DIR]

Decks that depend on each other (checkpoint -> restart, substructuring phases
sharing one SOF file) run in order inside one chain; chains run in parallel.
Exit status is 0 only if every deck reaches a clean end and every printed value
agrees with the 1995 reference, apart from the deviations listed with a reason
in tests/known_differences.json.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from nascompare import compare  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
INP, OUT, ALT = ROOT / "inp", ROOT / "demoout", ROOT / "alt"

RESTARTS = {  # checkpointed run -> runs restarted from it
    "d01011a": ["d01011b", "d01011c"],
    "d01021a": ["d01021b"],
    "d11011a": ["d11011b"],
    "t03111a": ["t03111b"],
    "t03121a": ["t03121b", "t03121c"],
    "t04021a": ["t04021b"],
}
SOF_CHAINS = {
    "FTN18": ["d02021a", "d02022a", "d02023a", "d02024a", "d02025a", "d02026a", "d02027a"],
    "FTN19": ["d02031a", "d02032a", "d02033a", "d02034a", "d02035a", "d02036a"],
}


def chains(decks: list[str]) -> list[list[str]]:
    todo = set(decks)
    out: list[list[str]] = []
    for group in [[a, *b] for a, b in RESTARTS.items()] + list(SOF_CHAINS.values()):
        if todo & set(group):
            # Run prerequisites even if only a later member was asked for.
            last = max(i for i, d in enumerate(group) if d in todo)
            out.append(group[: last + 1])
            todo -= set(group)
    return out + [[d] for d in sorted(todo)]


def run_deck(exe: Path, deck: str, work: Path, legacy: bool, timeout: float) -> dict:
    here = work / deck
    shutil.rmtree(here, ignore_errors=True)
    here.mkdir(parents=True)
    for f in ALT.iterdir():
        shutil.copy(f, here / f.name)
    parent = next((a for a, b in RESTARTS.items() if deck in b), None)
    sof = next((k for k, v in SOF_CHAINS.items() if deck in v), None)
    opts: list[str] = []
    env = dict(os.environ)
    if legacy:
        env.update(DIRCTY=".", LOGNM="run.log", NPTPNM="run.nptp", DICTNM="run.dic",
                   PLTNM="run.plt", PUNCHNM="run.pun")
        env.update({f"FTN{i}": f"ftn{i}" for i in range(11, 24)})
        if sof:
            env["SOF1"] = str(work / f"{sof}.sof")
    else:
        opts = ["--log", "run.log", "--checkpoint", "run.nptp", "--dict", "run.dic",
                "--plot", "run.plt", "--punch", "run.pun"]
        if sof:
            opts += ["--sof", str(work / f"{sof}.sof")]
    if deck == "t00001a":
        # The deck carries its two INPUTT4 tapes as comments after ENDDATA.
        tapes = (INP / "t00001a.inp").read_text(encoding="latin-1").split("$  MOVE THE FOLLWING DATA")[1:]
        for unit, text in zip((15, 16), tapes):
            data = [ln for ln in text.splitlines()[1:] if not ln.startswith("$")]
            (here / f"ftn{unit}").write_text("\n".join(data) + "\n")
            opts += ["--unit", f"{unit}=ftn{unit}"]
    if parent:
        cards = (work / parent / "run.dic").read_text(encoding="latin-1").splitlines(True)
        if deck == "t03111b":  # its notes require dropping the entries past LABEL NEWM
            label = re.search(r"^ *(\d+) +LABEL +NEWM",
                              (work / parent / "run.out").read_text(encoding="latin-1"), re.M)
            for i, card in enumerate(cards):
                m = re.search(r"REENTER AT DMAP SEQUENCE NUMBER +(\d+)", card)
                if m and int(m[1]) > int(label[1]):
                    del cards[i:]
                    break
        (here / "RSCARDS").write_text("".join(cards), encoding="latin-1", newline="\n")
        shutil.copy(work / parent / "run.nptp", here / "run.optp")
        if legacy:
            env["OPTPNM"] = "run.optp"
        else:
            opts += ["--restart", "run.optp"]
    t0 = time.time()
    with open(INP / f"{deck}.inp", "rb") as si, open(here / "run.out", "wb") as so, \
            open(here / "run.err", "wb") as se:
        try:
            rc = subprocess.run([str(exe), *opts], stdin=si, stdout=so, stderr=se, cwd=here,
                                env=env, timeout=timeout).returncode
        except subprocess.TimeoutExpired:
            rc = -999
    r = compare(str(OUT / f"{deck}.out"), str(here / "run.out"))
    return {"deck": deck, "rc": rc, "sec": round(time.time() - t0, 1), "ended": r.ended,
            "ref_lines": r.ref_lines, "matched": r.matched, "extra": r.extra,
            "values": r.values, "bad": r.bad, "worst": r.worst, "flipped": r.flipped,
            "ref_fatal": r.ref_fatal, "new_fatal": r.new_fatal}


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("exe")
    ap.add_argument("decks", nargs="*")
    ap.add_argument("-j", type=int, default=max(1, (os.cpu_count() or 2) - 2))
    ap.add_argument("--work", help="keep the run directories here")
    ap.add_argument("--timeout", type=float, default=300)
    ap.add_argument("--legacy", action="store_true", help="drive a pre-2.0 binary through env vars")
    ap.add_argument("--json", help="write the raw results here")
    ap.add_argument("-v", action="store_true", help="list passing decks too")
    ns = ap.parse_intermixed_args()
    exe = Path(ns.exe).resolve()
    decks = ns.decks or sorted(p.stem for p in INP.glob("*.inp"))
    known_file = Path(__file__).parent / "known_differences.json"
    known = json.loads(known_file.read_text()) if known_file.exists() else {}
    if not ns.legacy:
        # Some differences are only accepted on a particular platform.
        version = subprocess.run([exe, "--version"], capture_output=True, text=True, timeout=60).stdout
        platform = version.partition("[")[2].partition("]")[0]
        known = {d: k for d, k in known.items() if platform in k.get("platforms", [platform])}
    tmp = Path(ns.work or tempfile.mkdtemp(prefix="nasdemo-")).resolve()

    def chain(group: list[str]) -> list[dict]:
        res = []
        for d in group:
            try:
                res.append(run_deck(exe, d, tmp, ns.legacy, ns.timeout))
            except Exception as e:  # a missing restart file must not hide the rest
                res.append({"deck": d, "error": repr(e)})
        return res

    with ThreadPoolExecutor(ns.j) as pool:
        rows = [r for rs in pool.map(chain, chains(decks)) for r in rs]
    if ns.json:
        Path(ns.json).write_text(json.dumps(rows, indent=1))

    ok = okknown = 0
    values = 0
    for r in sorted(rows, key=lambda r: r["deck"]):
        d = r["deck"]
        if "error" in r:
            print(f"FAIL  {d}: {r['error']}")
            continue
        want_rc = 1 if r["ref_fatal"] else 0
        why = []
        if r["rc"] != want_rc and not (ns.legacy and r["rc"] == 0):
            why.append(f"exit {r['rc']} (want {want_rc})")
        if len(r["ref_fatal"]) != len(r["new_fatal"]):
            why.append(f"fatal {r['new_fatal'][:2]}")
        if not r["ended"] and not r["ref_fatal"]:
            why.append("no END OF JOB")
        crash = bool(why)
        if r["matched"] < r["ref_lines"]:
            why.append(f"lines {r['matched']}/{r['ref_lines']}")
        if r["bad"]:
            why.append(f"{r['bad']}/{r['values']} values differ, worst {r['worst']:.2g}")
        values += r["values"]
        k = known.get(d)
        if not why:
            ok += 1
            if ns.v:
                print(f"ok    {d}: {r['values']} values, {r['sec']}s")
        elif k and not crash and r["ref_lines"] - r["matched"] <= k["lines"] and r["bad"] <= k["values"]:
            okknown += 1
            print(f"known {d}: {'; '.join(why)} | {k['reason']}")
        else:
            print(f"FAIL  {d}: {'; '.join(why)}  [{r['sec']}s]")
    print(f"\n{ok} match, {okknown} known differences, {len(rows) - ok - okknown} fail "
          f"of {len(rows)} decks; {values} values compared")
    if not ns.work:
        shutil.rmtree(tmp, ignore_errors=True)
    return 0 if ok + okknown == len(rows) else 1


if __name__ == "__main__":
    sys.exit(main())
