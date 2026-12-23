#!/bin/sh
# Optional full-model checks need the patched NAM core and its dependencies.
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
nam=NeuralAmpModelerCore
gc=-Wl,--gc-sections
if [ "$(uname)" = Darwin ]; then gc=-Wl,-dead_strip; fi
"${CXX:-c++}" -std=c++17 -O2 -ffunction-sections -fdata-sections "$gc" \
    -DHOST_BUILD -DNAM_SAMPLE_FLOAT -DNAM_ENABLE_A2_FAST -DNAM_ENABLE_A2_INT16=1 \
    -I. -I"$nam" -I"$nam/Dependencies/eigen" -I"$nam/Dependencies/nlohmann" \
    tests/test_a2_int16.cpp "$nam/NAM/dsp.cpp" "$nam/NAM/wavenet/a2_fast.cpp" \
    IrBenchmark.cpp PartitionedConvolver.cpp RealFft128.cpp -o "$tmp/test_a2"
"$tmp/test_a2"
