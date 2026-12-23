"""Check NASTRAN against closed-form answers and an independent solver.

The demonstration problems only show that this program prints what NASA's did.
These tests show that the answers are right.

usage: python tests/test_physics.py path/to/nastran [unittest options]
"""
from __future__ import annotations

import math
import os
import random
import re
import subprocess
import sys
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

EXE = ""
SLOW = float(os.environ.get("NASTRAN_TEST_SLOW", "1"))  # factor for emulated processors
NUM = r"[-+]?\d+\.\d*(?:E[-+]?\d+)?"


def solve(sol: str, case: str, bulk: list[str], execu: str = "") -> str:
    deck = (f"ID TEST,PHYSICS\nAPP DISP\nSOL {sol}\nTIME 10\n{execu}CEND\nTITLE = TEST\n"
            f"ECHO = NONE\n{case}\nBEGIN BULK\n" + "\n".join(bulk) + "\nENDDATA\n")
    p = subprocess.run([EXE, "-q"], input=deck.encode(), capture_output=True, timeout=300 * SLOW)
    out = p.stdout.decode("latin-1")
    if p.returncode:
        raise AssertionError(f"exit status {p.returncode}: {p.stderr.decode()}\n{out[-3000:]}")
    return out


def vectors(out: str, title: str) -> dict[int, list[float]]:
    """Rows of the first printed table with this title, by grid point."""
    spaced = re.escape(" ".join(title)).replace(r"\ \ \ ", r"\s+")
    rows: dict[int, list[float]] = {}
    inside = False
    for line in out.splitlines():
        if re.search(spaced, line):
            inside = True
        elif re.search(r"(?:\b[A-Z] ){6}", line):
            inside = False
        m = re.match(r"^.\s*(\d+)\s+G\s+(.*)", line)
        if inside and m:
            rows.setdefault(int(m[1]), [float(x) for x in re.findall(NUM, m[2])])
    return rows


def eigenvalues(out: str) -> list[float]:
    """Extracted roots, in the order of the mode number."""
    part = out.split("R E A L   E I G E N V A L U E S")[1]
    part = re.split(r"E I G E N V E C T O R", part)[0]
    rows = re.findall(rf"^.\s*(\d+)\s+(\d+)\s+({NUM})\s+({NUM})\s+({NUM})\s+({NUM})\s+({NUM})", part, re.M)
    found = {int(r[0]): float(r[2]) for r in rows}
    return [found[k] for k in sorted(found)]


def gauss(a: list[list[float]], b: list[float]) -> list[float]:
    n = len(b)
    a = [row[:] + [b[i]] for i, row in enumerate(a)]
    for i in range(n):
        p = max(range(i, n), key=lambda r: abs(a[r][i]))
        a[i], a[p] = a[p], a[i]
        for r in range(i + 1, n):
            f = a[r][i] / a[i][i]
            if f:
                for c in range(i, n + 1):
                    a[r][c] -= f * a[i][c]
    x = [0.0] * n
    for i in reversed(range(n)):
        x[i] = (a[i][n] - sum(a[i][c] * x[c] for c in range(i + 1, n))) / a[i][i]
    return x


def spring_network(n: int, seed: int) -> tuple[list[str], list[float]]:
    """A random network of springs, and its displacements from a dense solver."""
    rnd = random.Random(seed)
    ids = rnd.sample(range(1, 5 * n), n)  # numbering unrelated to the topology
    k = [[0.0] * n for _ in range(n)]
    f = [0.0] * n
    bulk = [f"GRID,{g},,{i}.0,0.,0.,,23456" for i, g in enumerate(ids)]
    links = [(i, rnd.randrange(i)) for i in range(1, n)]
    links += [tuple(rnd.sample(range(n), 2)) for _ in range(rnd.randrange(n))]
    links += [(i, None) for i in rnd.sample(range(n), max(1, n // 8))]
    for e, (i, j) in enumerate(links, 1):
        s = rnd.randint(1, 9999)
        k[i][i] += s
        if j is None:
            bulk.append(f"CELAS2,{e},{s}.0,{ids[i]},1")
        else:
            k[j][j] += s
            k[i][j] -= s
            k[j][i] -= s
            bulk.append(f"CELAS2,{e},{s}.0,{ids[i]},1,{ids[j]},1")
    for i in rnd.sample(range(n), max(1, n // 3)):
        f[i] = float(rnd.randint(-99, 99) or 1)
        bulk.append(f"FORCE,1,{ids[i]},0,{f[i]},1.,0.,0.")
    x = gauss(k, f)
    return bulk, [x[ids.index(g)] for g in sorted(ids)]


def plate(n: int, side: float = 10.0) -> list[str]:
    """Square plate of n x n CQUAD4, clamped at x = 0; E = 1e7, nu = 0.3, t = 0.1."""
    def g(i: int, j: int) -> int:
        return 1 + i + j * (n + 1)
    b = [f"GRID,{g(i, j)},,{side * i / n:.4f},{side * j / n:.4f},0.,,{'123456' if i == 0 else '6'}"
         for j in range(n + 1) for i in range(n + 1)]
    b += [f"CQUAD4,{1 + i + j * n},1,{g(i, j)},{g(i + 1, j)},{g(i + 1, j + 1)},{g(i, j + 1)}"
          for j in range(n) for i in range(n)]
    return b + ["PSHELL,1,1,0.1,1,,1", "MAT1,1,1.0E7,,0.3,2.5E-4"]


class Statics(unittest.TestCase):
    def test_rod(self) -> None:
        out = solve("1,0", "LOAD=1\nDISP=ALL\nSTRESS=ALL\nSPCF=ALL", [
            "GRID,1,,0.,0.,0.,,123456", "GRID,2,,10.,0.,0.,,23456",
            "CROD,1,1,1,2", "PROD,1,1,2.0", "MAT1,1,3.0E7,,0.3", "FORCE,1,2,0,6000.,1.,0.,0."])
        self.assertAlmostEqual(vectors(out, "DISPLACEMENT")[2][0], 6000 * 10 / (2 * 3e7), delta=1e-9)
        self.assertRegex(out, r"\n.\s+1\s+3\.000000E\+03")  # stress P/A
        spcf = vectors(out, "FORCES")
        self.assertAlmostEqual(spcf[1][0], -6000.0, places=2)

    def test_cantilever_beam(self) -> None:
        n, length, load, ei = 10, 100.0, 50.0, 3e7 * 2.0
        bulk = [f"GRID,{i + 1},,{length * i / n},0.,0.,,{'123456' if i == 0 else '345'}" for i in range(n + 1)]
        bulk += [f"CBAR,{i},1,{i},{i + 1},0.,1.,0.,1" for i in range(1, n + 1)]
        bulk += ["PBAR,1,1,1.0,2.0,2.0,1.0", "MAT1,1,3.0E7,,0.3", f"FORCE,1,{n + 1},0,{load},0.,1.,0."]
        d = vectors(solve("1,0", "LOAD=1\nDISP=ALL", bulk), "DISPLACEMENT")
        for i in range(n + 1):
            x = length * i / n
            y = load * x * x * (3 * length - x) / (6 * ei)
            self.assertAlmostEqual(d[i + 1][1], y, delta=1e-5 * load * length**3 / (3 * ei))

    def test_random_spring_networks(self) -> None:
        """Every sparsity pattern takes another path through the matrix decomposition."""
        def one(seed: int) -> float:
            bulk, want = spring_network(random.Random(seed).choice([4, 9, 17, 30, 60, 120]), seed)
            d = vectors(solve("1,0", "LOAD=1\nDISP=ALL", bulk), "DISPLACEMENT")
            got = [d[g][0] for g in sorted(d)]
            self.assertEqual(len(got), len(want))
            top = max(map(abs, want))
            return max(abs(p - q) for p, q in zip(got, want)) / top
        with ThreadPoolExecutor(os.cpu_count()) as pool:
            for seed, err in enumerate(pool.map(one, range(60))):
                self.assertLess(err, 2e-6, f"network {seed}")

    def test_both_decompositions_agree(self) -> None:
        """DIAG 44 selects the older symmetric decomposition, separate code."""
        n = 24
        bulk = plate(n) + [f"FORCE,1,{(j + 1) * (n + 1)},0,{(1 if 0 < j < n else .5) / n:.6f},0.,0.,1."
                           for j in range(n + 1)]
        new, old = (vectors(solve("1,0", "LOAD=1\nDISP=ALL", bulk, x), "DISPLACEMENT")
                    for x in ("", "DIAG 44\n"))
        self.assertEqual(len(new), (n + 1) ** 2)
        for g in new:
            self.assertAlmostEqual(new[g][2], old[g][2], delta=1e-7)
        # Between the beam solution with and without lateral contraction.
        beam = 1.0 * 10**3 / (3 * 1e7 * 10 * 0.1**3 / 12)
        tip = new[(n + 1) * (n // 2 + 1)][2]
        self.assertTrue(0.91 * beam < tip < beam, tip / beam)


class Dynamics(unittest.TestCase):
    N = 12

    def chain(self) -> tuple[list[str], list[float]]:
        """Fixed-free chain of equal masses and springs: k = 1000, m = 0.5."""
        n = self.N
        bulk = [f"GRID,{i},,{i}.,0.,0.,,23456" for i in range(1, n + 1)] + ["CELAS2,1,1000.,1,1"]
        bulk += [f"CELAS2,{i},1000.,{i - 1},1,{i},1" for i in range(2, n + 1)]
        bulk += [f"CONM2,{100 + i},{i},0,0.5" for i in range(1, n + 1)]
        want = [4 * 1000 / 0.5 * math.sin((2 * r - 1) * math.pi / (2 * (2 * n + 1))) ** 2 for r in range(1, n + 1)]
        return bulk, want

    def modes(self, eigr: list[str], bulk: list[str]) -> list[float]:
        return eigenvalues(solve("3,0", "METHOD=1\nDISP=NONE", bulk + eigr))

    def test_chain_givens(self) -> None:
        bulk, want = self.chain()
        got = self.modes(["EIGR,1,GIV,0.,100.,,3,,,+E", "+E,MAX"], bulk)
        self.assertEqual(len(got), self.N)
        for p, q in zip(got, want):
            self.assertAlmostEqual(p / q, 1.0, delta=1e-5)

    def test_chain_inverse_power(self) -> None:
        bulk, want = self.chain()
        got = self.modes(["EIGR,1,INV,0.,8.,4,8,,,+E", "+E,MAX"], bulk)
        wanted = [q for q in want if math.sqrt(q) / (2 * math.pi) < 8]
        self.assertGreaterEqual(len(wanted), 4)
        self.assertGreaterEqual(len(got), len(wanted))
        for p, q in zip(got, wanted):
            self.assertAlmostEqual(p / q, 1.0, delta=1e-4)

    def test_chain_feer(self) -> None:
        bulk, want = self.chain()
        got = self.modes(["EIGR,1,FEER,0.,,,4,,,+E", "+E,MAX"], bulk)
        self.assertGreaterEqual(len(got), 4)
        for p, q in zip(got[:4], want):
            self.assertAlmostEqual(p / q, 1.0, delta=1e-4)

    def test_plate_first_mode(self) -> None:
        """Square cantilever plate: omega a^2 sqrt(rho h / D) = 3.47 (Leissa)."""
        d = 1e7 * 0.1**3 / (12 * (1 - 0.3**2))
        want = (3.47 / 100) ** 2 * d / (2.5e-4 * 0.1)
        inv = self.modes(["EIGR,1,INV,0.,150.,3,6,,,+E", "+E,MAX"], plate(12))
        feer = self.modes(["EIGR,1,FEER,0.,,,3,,,+E", "+E,MAX"], plate(12))
        self.assertAlmostEqual(inv[0] / want, 1.0, delta=0.03)
        for p, q in zip(inv[:3], feer[:3]):
            self.assertAlmostEqual(p / q, 1.0, delta=1e-4)


class Stability(unittest.TestCase):
    def test_euler_column(self) -> None:
        """Pinned column under a unit load: critical factor pi^2 EI / L^2."""
        n, length, ei = 16, 100.0, 1e7 * 0.5
        want = math.pi**2 * ei / length**2
        bulk = [f"GRID,{i + 1},,{length * i / n},0.,0.,,{'12345' if i == 0 else '2345' if i == n else '345'}"
                for i in range(n + 1)]
        bulk += [f"CBAR,{i},1,{i},{i + 1},0.,1.,0.,1" for i in range(1, n + 1)]
        bulk += ["PBAR,1,1,1.0,0.5,0.5", "MAT1,1,1.0E7,,0.3", f"FORCE,1,{n + 1},0,1.,-1.,0.,0.",
                 f"EIGB,2,INV,0.1,{2 * want:.1f},1,1,0,,+B", "+B,MAX"]
        out = solve("5,0", "SUBCASE 1\nLOAD=1\nSUBCASE 2\nMETHOD=2", bulk)
        self.assertAlmostEqual(eigenvalues(out)[0] / want, 1.0, delta=2e-3)


if __name__ == "__main__":
    EXE = str(Path(sys.argv.pop(1)).resolve())
    unittest.main()
