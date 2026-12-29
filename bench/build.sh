#!/bin/sh
# Build rhodesia on Linux/WSL without cmake.
# Usage: bench/build.sh <eigen_dir> <out> [opt flags, default -O3 -march=native]
OPT=${3:--O3 -march=native}
g++ -std=c++20 $OPT -DNDEBUG -I"$(dirname "$0")/../include" -I"$1" "$(dirname "$0")/../src/main.cpp" -o "$2"
