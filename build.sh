#!/bin/sh
# Build ./build/nastran with gfortran, CMake and make or ninja.
set -e
cd "$(dirname "$0")"
cmake -S . -B build "$@"
cmake --build build -j 4
./build/nastran --version
