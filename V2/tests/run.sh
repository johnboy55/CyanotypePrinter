#!/bin/sh
# Runs the PC tests for the V2 firmware. Needs only g++ (or set CXX=clang++).
cd "$(dirname "$0")" || exit 1
out="${TMPDIR:-/tmp}/uv_v2_tests"
if ! cmp ../MainBoard/HeadLink.h ../PrintHead/HeadLink.h; then
  echo "FAIL: the two copies of HeadLink.h differ. Copy the newer one over the other and flash both boards."
  exit 1
fi
if ! cmp ../MainBoard/WifiWhy.h ../PrintHead/WifiWhy.h; then echo "FAIL: the two copies of WifiWhy.h differ."; exit 1; fi
${CXX:-g++} -std=c++17 -O1 -g -Wall -Wextra -fsanitize=address,undefined -o "$out" \
  test_core.cpp ../MainBoard/PrintPlan.cpp ../MainBoard/Bmp.cpp ../MainBoard/Settings.cpp && "$out" ../../SDCard
