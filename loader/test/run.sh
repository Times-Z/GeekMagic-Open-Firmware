#!/bin/sh
# Host test of the loader (needs g++, or CXX="zig c++"). The images must come from a build or from split_backup.py:
#   sh loader/test/run.sh firmware.bin littlefs.bin [firmware.bin littlefs.bin ...]
# The screens are saved in loader/build/screens/*.ppm
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$here/build/screens"
${CXX:-g++} -std=c++17 -O1 -Wall -Werror -I"$here/test/stub" "$here/test/loader_test.cpp" -o "$here/build/loader_test"
"$here/build/loader_test" "$here/build/screens" "$@"
