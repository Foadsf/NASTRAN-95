# NASTRAN-95

NASA's general-purpose finite element program for structural analysis, in its last public release (COSMIC NASTRAN, 1995), as one self-contained executable for current systems. No installer, no runtime libraries, no data files, no environment variables:

```sh
nastran < deck.inp > deck.out
```

It covers static analysis, normal and complex modes, buckling, transient, frequency and random response, heat transfer, aeroelastic flutter, cyclic symmetry and substructuring.

## Download

Get the archive for your system from [Releases](https://github.com/Foadsf/NASTRAN-95/releases), unpack it and run `nastran`.

| System | Archive | Tested in CI on |
| :--- | :--- | :--- |
| Windows 10/11, x86-64 | `windows-x86_64.zip` | Windows Server 2022 and later, Windows 11 on ARM (emulated) |
| macOS, Apple silicon and Intel | `macos-universal.tar.gz` | macOS 26 on Apple silicon, macOS 15 on Intel |
| Linux, x86-64 | `linux-x86_64.tar.gz` | Ubuntu 24.04, Alpine, Debian 10, CentOS 7 |
| Linux, ARM 64-bit | `linux-arm64.tar.gz` | Ubuntu 24.04, Alpine, Debian 10 |
| Linux, x86 32-bit (SSE2) | `linux-i686.tar.gz` | Ubuntu 24.04 |
| Linux, ARMv7 hard float | `linux-armv7.tar.gz` | emulator |
| Linux, RISC-V 64-bit | `linux-riscv64.tar.gz` | emulator |
| Linux, POWER little-endian | `linux-ppc64le.tar.gz` | emulator |
| Linux, IBM Z | `linux-s390x.tar.gz` | emulator |

The Linux executables are fully static and do not depend on the distribution. The macOS executable is built for macOS 11, but nothing older than macOS 15 is tested. It is not signed by a registered developer: download it with `curl -LO`, or, if a browser downloaded it, run `xattr -d com.apple.quarantine nastran` once.

## Use

`examples/rod.inp` is a steel rod in tension, for which u = PL/(EA) = 0.01:

```text
$ nastran < examples/rod.inp
...
      POINT ID.   TYPE          T1             T2             T3             R1             R2             R3
             1      G      0.0            0.0            0.0            0.0            0.0            0.0
             2      G      1.000000E-02   0.0            0.0            0.0            0.0            0.0
```

The printed results go to stdout. Fatal messages also go to stderr, and the exit status tells a script what happened:

| Status | Meaning |
| :--- | :--- |
| 0 | the job ran to its end |
| 1 | NASTRAN reported a fatal error in the model or the solution |
| 2 | wrong option, or an input file that cannot be read |
| 3 | internal failure |

Other files are named by options (`nastran --help` lists all of them):

```sh
nastran deck.inp -o deck.out                           # files instead of pipes
nastran --punch deck.pun deck.inp -o deck.out          # punched cards
nastran --checkpoint a.nptp --dict a.dic a.inp         # NASTRAN FILES=NPTP, CHKPNT YES in the deck
nastran --restart a.nptp b.inp                         # NASTRAN FILES=OPTP and READFILE a.dic in the deck
nastran --sof model.sof phase1.inp                     # substructuring
nastran --unit 15=matrix.dat deck.inp                  # Fortran units 11 to 23
nastran --memory 60M big.inp                           # open core in 4-byte words (default 16M); faster above 20,000 DOF
```

Decks may have any line ending, tabs, and lower-case letters. The solver works in a private temporary directory that is removed afterwards, also when the job is interrupted, so any number of jobs can run at the same time. The environment variables of the original scripts (`RFDIR`, `NPTPNM`, `PLTNM`, `FTN11`, `SOF1`, `DBMEM`, `OCMEM`, ...) still work.

### Plots

A deck with `NASTRAN FILES=PLT2` and an `OUTPUT(PLOT)` or `OUTPUT(XYOUT)` packet writes a plot file. `nastran plot` turns it into SVG or PostScript:

```sh
nastran --plot plate.plt examples/plate.inp -o plate.out
nastran plot plate.plt > plate.svg
nastran plot -f ps plate.plt > plate.ps
nastran --plot - examples/plate.inp -o plate.out | nastran plot > plate.svg
```

### Manual

The NASTRAN User's Manual is part of the executable:

```sh
nastran doc                # sections
nastran doc CQUAD4         # a bulk data card, control card or module
nastran doc 3017           # a message number
nastran doc -k flutter     # search
```

The complete manuals are in this repository: [Programmer's Manual](NASTRAN%20Programmers%20Manual.pdf), [User's Manual](NASTRAN%20Users%20Manual%202.pdf). `inp/` holds NASA's 132 demonstration decks.

## How far to trust it

`tests/run_demos.py` runs all 132 demonstration problems and compares every printed number, more than 400,000, with the output NASA produced on a SUN in 1995. 122 problems match. The other 10 are listed with the reason in [tests/known_differences.json](tests/known_differences.json): round-off in values that are zero, output that depends on the machine, one iteration that finds a different set of repeated roots, and three problems (`d10021a`, `d10022a`, `d14011a`) whose 1995 output is wrong while this program agrees with the published solution.

`tests/test_physics.py` compares results with closed-form solutions (rod, beam, column buckling, spring-mass chain, plate modes) and 60 random spring networks with an independent solver. `tests/test_cli.py` tests the command line. CI runs all three on the packaged archive for every platform above, and for macOS on the Apple silicon and Intel halves before they are joined into one file.

This is still a program from 1995. Its elements and algorithms have the limits described in the manuals, stress recovery is in single precision, and `NASTRAN` cards that refer to a particular computer have no effect. Two of its limits often surprise: the `TIME` card is the CPU time after which a job stops, in minutes, and printing ends the job after 20,000 lines unless the case control deck has a `MAXLINES` card. Check important results independently.

### Corrected defects

Versions of the 1995 source, including release v1.0.0 of this repository, can give wrong answers without a message:

- **Static displacements about 1 % wrong for some models.** The symmetric decomposition that is used by default (`SMC2RD` and its three variants) lost terms for some sparsity patterns. `DIAG 44` avoids it in older builds. NASA's own demonstration problem `d01011a` shows it.
- XY plots in the print file were blank, scratch files were not recognised by name, and substructure prefixes were garbled on little-endian machines.
- Restarts failed for dates after 1999.
- File names longer than 72 characters were cut off, so that different scratch files could share one name.
- Results changed in the last digits with the C library, which a few problems magnify.

## Build

You need gfortran, a C compiler and CMake 3.16 or later; on Windows, use the MSYS2 UCRT64 packages.

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure     # needs Python 3.9 or later
```

Do not raise the optimisation level of the whole program: the old code aliases arguments and reads past declared array bounds, and does not survive `-O1`. The numerical kernels are compiled with `-O2`. `CMakeLists.txt` explains this and the other flags.

| Directory | Contents |
| :--- | :--- |
| `mis/`, `mds/`, `bd/`, `bin/nastrn.f` | the solver: machine-independent and machine-dependent routines, block data, main program |
| `cli/` | command line driver, plot converter and manual reader |
| `rf/`, `um/` | rigid formats and User's Manual, embedded in the executable |
| `inp/`, `alt/`, `demoout/` | demonstration problems, their include files and reference results |
| `examples/`, `tests/` | small examples and the test suite |
| `utility/` | original stand-alone utilities, not built |

## Licence

NASTRAN-95 is distributed under the [NASA Open Source Agreement 1.3](NASA%20Open%20Source%20Agreement-NASTRAN%2095.doc). `cli/mathf.c` contains code from the ARM optimized routines under the [MIT licence](cli/LICENSE-arm-optimized-routines.txt).
