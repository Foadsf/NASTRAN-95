"""Test the command line of nastran as a user or a script sees it.

usage: python tests/test_cli.py path/to/nastran [unittest options]
"""
from __future__ import annotations

import hashlib
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

EXE = ""
WINDOWS = os.name == "nt"
SLOW = float(os.environ.get("NASTRAN_TEST_SLOW", "1"))  # factor for emulated processors

ROD = """ID ROD,TEST
APP DISP
SOL 1,0
TIME 1
CEND
TITLE = ROD
LOAD = 1
DISP = ALL
BEGIN BULK
GRID,1,,0.,0.,0.,,123456
GRID,2,,10.,0.,0.,,23456
CROD,1,1,1,2
PROD,1,1,2.0
MAT1,1,3.0E7,,0.3
FORCE,1,2,0,6000.,1.,0.,0.
ENDDATA
"""
ANSWER = "1.000000E-03"  # displacement of point 2

PLOT = """NASTRAN FILES=PLT2
""" + ROD.replace("BEGIN BULK", """OUTPUT(PLOT)
PLOTTER NASTPLT
SET 1 = ALL
AXES Z,X,Y
VIEW 0.,0.,0.
FIND SCALE, ORIGIN 1, SET 1
PLOT STATIC DEFORMATION 0, SET 1, ORIGIN 1
BEGIN BULK""")


def big_deck(n: int = 45) -> str:
    """A plate that takes some seconds, to interrupt."""
    def g(i: int, j: int) -> int:
        return 1 + i + j * (n + 1)
    head = ROD.split("GRID,1")[0].replace("TIME 1", "TIME 50")
    rows = [f"GRID,{g(i, j)},,{i}.,{j}.,0.,,{'123456' if i == 0 else '6'}" for j in range(n + 1) for i in range(n + 1)]
    rows += [f"CQUAD4,{1 + i + j * n},1,{g(i, j)},{g(i + 1, j)},{g(i + 1, j + 1)},{g(i, j + 1)}"
             for j in range(n) for i in range(n)]
    return head + "\n".join(rows + ["PSHELL,1,1,0.1,1", "MAT1,1,1.+7,,0.3", f"FORCE,1,{g(n, n)},0,1.,0.,0.,1.",
                                    "ENDDATA", ""])


class Case(unittest.TestCase):
    def setUp(self) -> None:
        self.dir = Path(tempfile.mkdtemp(prefix="nastran test "))
        self.scratch = self.dir / "scratch"
        self.scratch.mkdir()
        self.addCleanup(shutil.rmtree, self.dir, ignore_errors=True)

    def env(self) -> dict[str, str]:
        names = {"RFDIR", "DIRCTY", "PLTNM", "PUNCHNM", "NPTPNM", "OPTPNM", "DICTNM", "LOGNM", "OCMEM", "DBMEM"}
        env = {k: v for k, v in os.environ.items() if k not in names and not re.match(r"(FTN|SOF)\d+$", k)}
        env.update(TMPDIR=str(self.scratch), TEMP=str(self.scratch), TMP=str(self.scratch))
        return env

    def run_it(self, *args: str, deck: str | bytes | None = "", timeout: float = 120,
               cwd: Path | None = None) -> subprocess.CompletedProcess[bytes]:
        data = deck.encode() if isinstance(deck, str) else deck
        p = subprocess.run([EXE, *map(str, args)], input=data, capture_output=True, env=self.env(),
                           cwd=cwd or self.dir, timeout=timeout * SLOW)
        self.assertEqual(list(self.scratch.iterdir()), [], "scratch files left behind")
        return p

    def solved(self, p: subprocess.CompletedProcess[bytes], out: bytes | None = None) -> None:
        self.assertEqual(p.returncode, 0, p.stderr.decode("latin-1") + p.stdout.decode("latin-1")[-1500:])
        self.assertIn(ANSWER, (p.stdout if out is None else out).decode("latin-1"))

    def write(self, name: str, text: str | bytes) -> Path:
        path = self.dir / name
        path.write_bytes(text.encode() if isinstance(text, str) else text)
        return path


class Input(Case):
    def test_stdin_to_stdout(self) -> None:
        p = self.run_it(deck=ROD)
        self.solved(p)
        self.assertEqual(p.stderr, b"")
        self.assertIn(b"* * * END OF JOB * * *", p.stdout)

    def test_dash_and_file(self) -> None:
        self.solved(self.run_it("-", deck=ROD))
        self.solved(self.run_it(self.write("rod.inp", ROD)))

    def test_only_results_are_left_in_the_working_directory(self) -> None:
        before = sorted(self.dir.iterdir())
        self.solved(self.run_it(deck=ROD))
        self.assertEqual(sorted(self.dir.iterdir()), before)

    def test_line_endings_tabs_and_encodings(self) -> None:
        fixed = ROD.replace("GRID,1,,0.,0.,0.,,123456", "GRID\t1\t\t0.\t0.\t0.\t\t123456")
        for name, deck in {
            "crlf": ROD.replace("\n", "\r\n").encode(),
            "cr": ROD.replace("\n", "\r").encode(),
            "bom": b"\xef\xbb\xbf" + ROD.encode(),
            "ctrl-z": ROD.encode() + b"\x1a",
            "no newline at the end": ROD.rstrip().encode(),
            "tabs": fixed.encode(),
            "lower case": ROD.lower().encode(),
        }.items():
            with self.subTest(name):
                self.solved(self.run_it(deck=deck))

    def test_titles_keep_their_case(self) -> None:
        p = self.run_it(deck=ROD.replace("TITLE = ROD", "title = My Rod\nLabel=Second Line").replace("LOAD = 1", "load = 1"))
        self.solved(p)
        self.assertIn(b" My Rod ", p.stdout)
        self.assertIn(b"Second Line", p.stdout)

    def test_awkward_paths(self) -> None:
        folder = self.dir / "sp ace (1) \u00fcn\u00efcode"
        folder.mkdir()
        deck = folder / "my deck.inp"
        deck.write_text(ROD)
        out = folder / "my results.out"
        self.assertEqual(self.run_it(deck, "-o", out).returncode, 0)
        self.assertIn(ANSWER, out.read_text())
        out.unlink()
        self.solved(self.run_it("my deck.inp", "-omy results.out", cwd=folder), out.read_bytes())

    def test_long_path(self) -> None:
        folder = self.dir
        while len(str(folder)) < 190:
            folder = folder / ("d" * 30)
        folder.mkdir(parents=True)
        deck = folder / "deck.inp"
        deck.write_text(ROD)
        self.assertEqual(self.run_it(deck, "-o", folder / "deck.out").returncode, 0)
        self.assertIn(ANSWER, (folder / "deck.out").read_text())

    def test_readfile_is_relative_to_the_working_directory(self) -> None:
        head, bulk = ROD.split("BEGIN BULK\n")
        self.write("BULK.INC", bulk.replace("ENDDATA\n", ""))
        self.solved(self.run_it(deck=head + "BEGIN BULK\nREADFILE BULK.INC\nENDDATA\n"))


class Usage(Case):
    def test_help_and_version(self) -> None:
        p = self.run_it("--help")
        self.assertEqual(p.returncode, 0)
        self.assertIn(b"usage: nastran", p.stdout)
        for option in ("--version", "-V", "-v"):
            p = self.run_it(option)
            self.assertEqual(p.returncode, 0)
            self.assertRegex(p.stdout.decode(), r"^nastran \(NASTRAN-95\) \d+\.\d+\.\d+ \[.+\]\s*$")

    def test_usage_errors(self) -> None:
        deck = self.write("rod.inp", ROD)
        folder = self.dir / "folder"
        folder.mkdir()
        for args in (["--bogus"], ["-x"], ["--memory", "12"], ["--memory", "x"], ["--unit", "5=x"], ["--unit", "11"],
                     [deck, deck], ["-o"], ["no such file.inp"], [folder], ["--restart", "none.nptp", deck],
                     ["-o", deck, deck], ["--punch", "-", deck], ["--rfdir", folder, deck],
                     ["-o", folder / "no" / "out", deck]):
            with self.subTest(args):
                p = self.run_it(*args)
                self.assertEqual(p.returncode, 2, p.stderr)
                self.assertRegex(p.stderr, rb"^nastran: error: ")
                self.assertEqual(p.stdout, b"")
        self.assertEqual(deck.read_text(), ROD, "the input deck was damaged")

    def test_unusable_input(self) -> None:
        for deck in ("", "  \n\n", b"\x7fELF\0\0\0"):
            with self.subTest(deck):
                p = self.run_it(deck=deck)
                self.assertEqual(p.returncode, 2)
                self.assertRegex(p.stderr, rb"^nastran: error: ")

    def test_fatal_errors(self) -> None:
        for name, deck in {
            "bad card": ROD.replace("CROD,1,1,1,2", "CROX,1,1,1,2"),
            "missing property": ROD.replace("PROD,1,1,2.0\n", ""),
            "missing material": ROD.replace("MAT1,1,3.0E7,,0.3\n", ""),
            "bad rigid format": ROD.replace("SOL 1,0", "SOL 99,0"),
            "truncated deck": ROD.split("BEGIN BULK")[0],
            "not a deck": "hello world\n",
            "singular": ROD.replace("GRID,2,,10.,0.,0.,,23456", "GRID,2,,10.,0.,0.,,2356\nGRID,3,,1.,1.,1."),
        }.items():
            with self.subTest(name):
                p = self.run_it(deck=deck)
                self.assertEqual(p.returncode, 1, p.stdout.decode("latin-1")[-1500:])
                self.assertRegex(p.stderr, rb"nastran: ")
                self.assertNotIn(b"Fortran runtime error", p.stderr)

    def test_quiet(self) -> None:
        self.assertIn(b"--plot", self.run_it(deck=PLOT).stderr)
        self.assertEqual(self.run_it("-q", deck=PLOT).stderr, b"")


class Files(Case):
    def test_plot(self) -> None:
        plt = self.dir / "rod.plt"
        self.solved(self.run_it("--plot", plt, deck=PLOT))
        svg = self.run_it("plot", plt)
        self.assertEqual(svg.returncode, 0, svg.stderr)
        self.assertTrue(svg.stdout.lstrip().startswith((b"<?xml", b"<svg")))
        self.assertTrue(svg.stdout.rstrip().endswith(b"</svg>"))
        ps = self.run_it("plot", "-f", "ps", deck=plt.read_bytes())
        self.assertEqual(ps.returncode, 0, ps.stderr)
        self.assertTrue(ps.stdout.startswith(b"%!PS"))
        self.assertTrue(ps.stdout.rstrip().endswith(b"%%EOF"))
        # The plot file itself can be piped when the print file is not.
        piped = self.run_it("--plot", "-", "-o", "rod.out", deck=PLOT)
        self.assertEqual(piped.returncode, 0)
        self.assertEqual(len(piped.stdout), plt.stat().st_size)
        self.assertEqual(self.run_it("plot", deck=b"not a plot file").returncode, 2)

    def test_punch(self) -> None:
        deck = ROD.replace("DISP = ALL", "DISP(PRINT,PUNCH) = ALL")
        self.solved(self.run_it("--punch", "rod.pun", deck=deck))
        self.assertIn("$DISPLACEMENTS", (self.dir / "rod.pun").read_text())
        p = self.run_it("--punch", "-", "-o", "rod.out", deck=deck)
        self.assertEqual(p.stdout, (self.dir / "rod.pun").read_bytes())
        self.assertIn(ANSWER, (self.dir / "rod.out").read_text())

    def test_checkpoint_and_restart(self) -> None:
        deck = "NASTRAN FILES=NPTP\n" + ROD.replace("TIME 1", "TIME 1\nCHKPNT YES")
        self.solved(self.run_it("--checkpoint", "rod.nptp", "--dict", "rod.dic", deck=deck))
        tape = self.dir / "rod.nptp"
        digest = hashlib.sha256(tape.read_bytes()).hexdigest()
        head = ROD.split("BEGIN BULK")[0].replace("APP DISP", "READFILE rod.dic\nAPP DISP").replace("ID ROD,TEST\n", "")
        # A change of the load only: the stiffness matrix comes from the checkpoint.
        restart = "NASTRAN FILES=OPTP\nID ROD,TEST\n" + head.replace("LOAD = 1", "LOAD = 2") + \
            "BEGIN BULK\nFORCE,2,2,0,12000.,1.,0.,0.\nENDDATA\n"
        p = self.run_it("--restart", tape, deck=restart)
        self.assertEqual(p.returncode, 0, p.stderr + p.stdout[-3000:])
        self.assertIn(b"2.000000E-03", p.stdout)
        self.assertEqual(hashlib.sha256(tape.read_bytes()).hexdigest(), digest, "the old problem tape was modified")

    def test_scratch_directory_options(self) -> None:
        other = self.dir / "other scratch"
        other.mkdir()
        self.solved(self.run_it("--scratch", other, deck=ROD))
        self.assertEqual(list(other.iterdir()), [])
        p = self.run_it("--scratch", other, "--keep-scratch", deck=ROD)
        self.solved(p)
        self.assertEqual(len(list(other.iterdir())), 1)
        self.assertIn(b"scratch files are in", p.stderr)

    def test_long_scratch_path(self) -> None:
        """Data that does not fit in memory goes to files, whose names were once cut off."""
        folder = self.dir
        while len(str(folder)) < (180 if WINDOWS else 600):
            folder = folder / ("s" * 40)
        folder.mkdir(parents=True)
        deck = big_deck(24)
        runs = [self.run_it("-q", *args, deck=deck) for args in ([], ["--memory", "134M", "--scratch", folder])]
        self.assertEqual([p.returncode for p in runs], [0, 0], runs[1].stderr)
        tables = [re.search(rb"D I S P L A C E M E N T(.*)END OF JOB", p.stdout, re.S) for p in runs]
        self.assertTrue(tables[0] and tables[1])
        self.assertEqual(*(m[1] for m in tables if m))
        self.assertEqual([p for p in self.dir.rglob("*") if p.is_file()], [])

    def test_memory(self) -> None:
        for words in ("1M", "60M", "130M"):
            with self.subTest(words):
                self.solved(self.run_it("--memory", words, deck=ROD))


class Processes(Case):
    def test_reader_that_stops_early(self) -> None:
        with subprocess.Popen([EXE], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              env=self.env()) as p:
            assert p.stdin and p.stdout and p.stderr
            p.stdin.write(big_deck(20).encode())
            p.stdin.close()
            p.stdout.read(100)
            p.stdout.close()
            p.stderr.read()
            p.wait(60 * SLOW)
        self.assertNotEqual(p.returncode, 0)
        self.assertEqual(list(self.scratch.iterdir()), [])

    @unittest.skipUnless(WINDOWS, "Windows console events")
    def test_console_break(self) -> None:
        deck = self.write("big.inp", big_deck(90))
        p = subprocess.Popen([EXE, str(deck), "-o", "big.out"], env=self.env(), cwd=self.dir,
                             creationflags=getattr(subprocess, "CREATE_NEW_PROCESS_GROUP"))
        time.sleep(1.5 * SLOW)
        self.assertIsNone(p.poll(), "finished before it could be interrupted")
        p.send_signal(getattr(signal, "CTRL_BREAK_EVENT"))
        self.assertEqual(p.wait(20 * SLOW), 128 + signal.SIGINT)
        self.assertEqual(list(self.scratch.iterdir()), [])

    @unittest.skipIf(WINDOWS, "POSIX signals")
    def test_interrupt(self) -> None:
        for sig in (signal.SIGINT, signal.SIGTERM):
            with self.subTest(sig):
                deck = self.write("big.inp", big_deck(90))
                p = subprocess.Popen([EXE, str(deck), "-o", "big.out"], env=self.env(), cwd=self.dir)
                time.sleep(1.0 * SLOW)
                self.assertIsNone(p.poll(), "finished before it could be interrupted")
                p.send_signal(sig)
                self.assertEqual(p.wait(20 * SLOW), 128 + sig)
                self.assertEqual(list(self.scratch.iterdir()), [])

    def test_concurrent_runs(self) -> None:
        runs = [subprocess.Popen([EXE, "-q"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, env=self.env(), cwd=self.dir)
                for _ in range(6)]
        for i, p in enumerate(runs):
            assert p.stdin
            p.stdin.write(ROD.replace("6000.", f"{(i + 1) * 6000}.").encode())
            p.stdin.close()
            p.stdin = None
        for i, p in enumerate(runs):
            out, _ = p.communicate(timeout=60 * SLOW)
            self.assertEqual(p.returncode, 0)
            self.assertIn(f"{i + 1}.000000E-03", out.decode("latin-1"))
        self.assertEqual(list(self.scratch.iterdir()), [])


class Manual(Case):
    def test_topics(self) -> None:
        for topic, text in {"CBAR": "Simple Beam Element Connection", "cquad4": "CQUAD4", "3017": "3017"}.items():
            with self.subTest(topic):
                p = self.run_it("doc", topic)
                self.assertEqual(p.returncode, 0, p.stderr)
                self.assertIn(text, p.stdout.decode("utf-8"))
        self.assertEqual(self.run_it("doc").returncode, 0)
        self.assertEqual(self.run_it("doc", "NOSUCHTOPIC").returncode, 1)


if __name__ == "__main__":
    EXE = str(Path(sys.argv.pop(1)).resolve())
    unittest.main()
