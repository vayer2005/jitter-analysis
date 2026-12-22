#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

mkdir -p build results graphs

echo "==> Compiling src/benchmark.cpp..."
clang++ -O3 -std=c++17 -pthread -Wall -Wextra src/benchmark.cpp -o build/benchmark

echo "==> Capturing CPU & cache topology..."
{
  echo "=== Date ==="
  date
  echo "=== OS ==="
  uname -a
  if [[ "$(uname -s)" == "Darwin" ]]; then
    sw_vers
    echo "=== Apple Silicon / sysctl CPU & Cache Topology ==="
    sysctl machdep.cpu.brand_string hw.ncpu hw.memsize hw.cachelinesize \
           hw.perflevel0.name hw.perflevel0.physicalcpu hw.perflevel0.logicalcpu \
           hw.perflevel0.l1icachesize hw.perflevel0.l1dcachesize hw.perflevel0.l2cachesize hw.perflevel0.cpusperl2 \
           hw.perflevel1.name hw.perflevel1.physicalcpu hw.perflevel1.logicalcpu \
           hw.perflevel1.l1icachesize hw.perflevel1.l1dcachesize hw.perflevel1.l2cachesize hw.perflevel1.cpusperl2 \
           2>/dev/null || true
  else
    lscpu || true
  fi
} > results/topology.txt

ARRAY_MB="${ARRAY_MB:-8}"
WARMUP="${WARMUP:-30}"
ITERS="${ITERS:-250}"

rm -f results/summary.csv results/latencies_*.csv

echo "==> Running Experiment Suite (array=${ARRAY_MB}MB/worker, warmup=${WARMUP}, iters=${ITERS})..."

# 1. Baseline: Single worker on 1 P-core (8 MB fits inside 12 MB P-core L2)
./build/benchmark --mode single_worker --array-mb "$ARRAY_MB" --warmup "$WARMUP" --iters "$ITERS" \
  --out-csv results/latencies_single_worker.csv --summary-csv results/summary.csv --append-summary

# 2. Primary Config B: Separate physical cores (2 workers on 2 dedicated P-cores, 16 MB > 12 MB shared L2)
./build/benchmark --mode separate_cores --array-mb "$ARRAY_MB" --warmup "$WARMUP" --iters "$ITERS" \
  --out-csv results/latencies_separate_cores.csv --summary-csv results/summary.csv --append-summary

# 3. Ablation: Shared-core 2:1 OS time-sharing with PURE-ALU co-runners (0 extra cache footprint)
./build/benchmark --mode shared_core_alu --array-mb "$ARRAY_MB" --warmup "$WARMUP" --iters "$ITERS" \
  --out-csv results/latencies_shared_core_alu.csv --summary-csv results/summary.csv --append-summary

# 4. Primary Config A: Shared-core 2:1 OS time-sharing + cache-thrashing co-runners
./build/benchmark --mode shared_core --array-mb "$ARRAY_MB" --warmup "$WARMUP" --iters "$ITERS" \
  --out-csv results/latencies_shared_core.csv --summary-csv results/summary.csv --append-summary

# 5 & 6. Homogeneous E-core controls (eliminates P-core vs E-core heterogeneity on Apple Silicon)
if [[ "$(uname -s)" == "Darwin" ]]; then
  taskpolicy -b ./build/benchmark --mode ecore_separate --array-mb "$ARRAY_MB" --warmup "$WARMUP" --iters "$ITERS" \
    --out-csv results/latencies_ecore_separate.csv --summary-csv results/summary.csv --append-summary

  taskpolicy -b ./build/benchmark --mode ecore_shared --array-mb "$ARRAY_MB" --warmup "$WARMUP" --iters "$ITERS" \
    --out-csv results/latencies_ecore_shared.csv --summary-csv results/summary.csv --append-summary
fi

echo "==> Running Python analysis and generating graphs..."
python3 scripts/analyze.py

echo "==> Done! Outputs saved in results/ and graphs/"
