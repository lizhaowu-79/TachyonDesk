#!/bin/sh
set -e
cd "$(dirname "$0")"
CXX=${CXX:-g++}
OUT=${TMPDIR:-/tmp}/agent_proto_test
$CXX -std=c++17 -O1 -g -Wall -Wextra ${EXTRA_FLAGS} -pthread \
	agent_proto_test.cpp ../../common/AgentProto.cpp ../../common/ExtChannel.cpp -o "$OUT"
"$OUT"
