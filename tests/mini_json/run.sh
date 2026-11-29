#!/bin/sh
set -e
cd "$(dirname "$0")"
CXX=${CXX:-g++}
OUT=${TMPDIR:-/tmp}/mini_json_test
$CXX -std=c++17 -O1 -g -Wall -Wextra ${EXTRA_FLAGS} \
	mini_json_test.cpp ../../common/MiniJson.cpp -o "$OUT"
"$OUT"
