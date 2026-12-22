# CPU Cache Contention and Execution-Time Jitter

A reproducible C++17 & Python systems experiment demonstrating how **CPU cache interference**, **memory-bandwidth saturation**, **OS scheduler time-sharing**, and **heterogeneous core migration** inflate tail latency and execution-time variability (jitter).

---

## Quick Start (Run Experiment & Generate All Graphs)

### Prerequisites
- C++17 compiler (`clang++` or `g++`) with pthreads
- Python 3 with `pandas`, `numpy`, and `matplotlib`

### Run the Full Suite & Regenerate Graphs
```bash
./scripts/run_experiment.sh
```

This single command:
1. Compiles `src/benchmark.cpp` with `-O3 -std=c++17 -pthread` into `build/benchmark`.
2. Records your CPU & cache topology in `results/topology.txt`.
3. Runs the primary comparison (`separate_cores` vs. `shared_core`) plus 4 controlled ablation regimes, saving raw per-iteration CSVs and `results/summary.csv`.
4. Executes `scripts/analyze.py` to compute summary statistics and generate all 6 PNG graphs in `graphs/`.

### Customize Parameters or Re-Plot Only
```bash
# Override array size (MB per worker), warm-up count, or measured iterations
ARRAY_MB=16 WARMUP=30 ITERS=300 ./scripts/run_experiment.sh

# Regenerate graphs from existing CSVs in results/ without re-running the benchmark
python3 scripts/analyze.py
```

---

## Repository Structure

```text
cache-interference/
├── intent.md                       # Original experiment specification
├── src/
│   └── benchmark.cpp               # Portable C++17 benchmark (macOS & Linux)
├── scripts/
│   ├── run_experiment.sh           # Build, topology capture, benchmark suite, plotting
│   └── analyze.py                  # pandas/matplotlib analysis & PNG generation
├── results/
│   ├── topology.txt                # Captured CPU & cache hierarchy
│   ├── summary.csv                 # Aggregate metrics across all regimes
│   └── latencies_<mode>.csv        # Raw per-iteration wall/CPU/wait latencies
└── graphs/
    ├── 1_latency_distributions.png
    ├── 2_latency_over_time.png
    ├── 3_tail_latency_comparison.png
    ├── 4_cache_and_context_switches.png
    ├── 5_throughput_comparison.png
    └── 6_jitter_root_cause_decomposition.png
```

---

## Workload & Instrumentation Design

- **Memory footprint**: Each worker owns a page-aligned (`4096 B`) **8 MB** `uint64_t` buffer allocated separately to guarantee zero false sharing and zero data races.
- **Cache-pressure access pattern**: Rather than a naive sequential scan that Apple Silicon's stride prefetcher can mask, each iteration performs 2 deterministic passes across all 128-byte cache lines (`65,536` lines) using a fixed coprime stride (`7919` lines ≈ 1 MB jump per step), mixing 4 words per line into a deterministic checksum folded into an atomic sink (`__attribute__((noinline))`) so the compiler cannot optimize the work away.
- **Warm-up & synchronization**: All buffers are pre-touched before timing, and all threads pass through a warm-up phase (`30` iterations) and barrier before the timed window (`250` measured iterations per worker) begins.
- **Per-iteration latency decomposition**: Every iteration records both:
  - **Wall latency** (`std::chrono::steady_clock`) — total end-to-end iteration time.
  - **Active in-core CPU time** (`clock_gettime(CLOCK_THREAD_CPUTIME_ID)`) — time actually executing on a CPU core (includes L1/L2/SLC/DRAM stall cycles and core frequency, excludes time waiting on the OS runqueue).
  - **OS preemption wait** (`max(0, wall_ms - cpu_ms)`) — exact time spent descheduled in the OS runqueue mid-iteration.

---

## Hardware Topology & Platform Notes

Measurements below were collected locally on an **Apple M1 (`arm64`)** running **macOS 27.2.1** (no SMT/hyperthreading — every logical CPU is a distinct physical core, 128-byte cache lines, 16 GB unified LPDDR4X):

| Cluster | Physical Cores | Private L1i / L1d (per core) | Shared L2 (per cluster) |
|---|---:|---|---|
| Performance (`perflevel0`, Firestorm) | 4 | 192 KB / 128 KB | **12 MB** (shared by 4 cores) |
| Efficiency (`perflevel1`, Icestorm) | 4 | 128 KB / 64 KB | **4 MB** (shared by 4 cores) |

### Platform-Specific Implementation Details (macOS vs. Linux)
1. **CPU Affinity**:
   - **Linux (`#ifdef __linux__`)**: Uses `pthread_setaffinity_np` to pin both workers to the same physical core (`core0`) for `shared_core`, and to two distinct physical cores (`core0`, `core1`) for `separate_cores`.
   - **macOS Apple Silicon (`#ifdef __APPLE__`)**: XNU does not support hard per-core pinning (`thread_policy_set(THREAD_AFFINITY_POLICY)` returns `KERN_NOT_SUPPORTED (46)`). Instead:
     - `separate_cores` runs 2 workers at `QOS_CLASS_USER_INTERACTIVE` (verified `99.7%` on 2 dedicated Firestorm P-cores via `ri_pcycles / ri_cycles`).
     - `shared_core` reproduces **2:1 physical-core time-sharing** by running the 2 measured workers alongside 14 identical cache-walking co-runners (16 runnable threads across 8 physical cores).
     - `ecore_separate` and `ecore_shared` launch under `taskpolicy -b`, clamping execution strictly to the 4 homogeneous Icestorm E-cores (`0.0%` P-core cycles) to eliminate P-core vs. E-core heterogeneity as a confounder.
2. **Hardware Performance Counters**:
   - **Linux**: Uses `perf_event_open` to collect `L1D` read misses, `LLC` read misses, cache references, cycles, instructions, and CPU migrations.
   - **macOS (unprivileged)**: Configurable PMU counters via `kperf` (`kpc_set_counting`) require root/entitlements. Without `sudo`, `proc_pid_rusage(RUSAGE_INFO_V6)` provides exact fixed hardware PMU counters (`ri_cycles`, `ri_instructions`, `ri_pcycles`, `ri_pinstructions`, `ri_runnable_time`), paired with `getrusage` involuntary preemptions (`ru_nivcsw`). Because every iteration executes the same deterministic instruction stream, **hardware CPI (`cycles / instructions`)** directly quantifies cache and memory stall inflation.

---

## Experimental Regimes & Summary Results

In addition to the two core configurations (`separate_cores` and `shared_core`), the suite runs four fast diagnostic controls (`single_worker`, `shared_core_alu`, `ecore_separate`, `ecore_shared`) to separate cache contention from OS scheduling and big.LITTLE core asymmetry:

| Mode | Workers (+Co-Runners) | Total Wall (ms) | Throughput (it/s) | Wall p50 / p95 / p99 (ms) | Wall Std / CV | Active CPU p50 / p99 (ms) | Preempt Wait Mean / p95 (ms) | Hardware CPI | P-Core % | Involuntary Preemptions (`nivcsw`) |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `single_worker` (8 MB ≤ 12 MB L2) | 1 (+0) | 76.8 | 3,256.2 | 0.28 / 0.40 / 0.45 | 0.04 / **0.14** | 0.28 / 0.45 | 0.00 / 0.00 | **0.45** | 100.0% | 1 |
| **`separate_cores` (Config B)** | **2 (+0)** | **177.9** | **2,810.4** | **0.68 / 0.91 / 1.36** | **0.13 / 0.18** | **0.68 / 1.34** | **0.00 / 0.00** | **1.10** | **99.7%** | **76** |
| `shared_core_alu` (2:1 sched, 0 co-runner cache) | 2 (+14 ALU) | 393.4 | 1,270.9 | 0.32 / 7.60 / 16.47 | 3.50 / **2.54** | 0.32 / 3.05 | 0.74 / 5.73 | 0.98 | 59.0% | 2,465 |
| **`shared_core` (Config A)** | **2 (+14 mem)** | **1,909.3** | **261.9** | **3.42 / 25.02 / 31.06** | **7.71 / 1.03** | **2.39 / 7.28** | **4.17 / 20.51** | **4.25** | **61.4%** | **11,430** |
| `ecore_separate` (Homogeneous 4 E-cores) | 2 (+0) | 1,683.9 | 296.9 | 5.82 / 9.72 / 34.45 | 5.22 / 0.78 | 4.60 / 5.70 | 2.12 / 4.73 | 3.44 | 0.0% | 5,014 |
| `ecore_shared` (Homogeneous 2:1 on 4 E-cores) | 2 (+6 mem) | 3,813.1 | 131.1 | 14.12 / 20.73 / 29.98 | 11.19 / 0.74 | 5.07 / 6.01 | 10.15 / 15.44 | 3.96 | 0.0% | 24,705 |

---

## Generated Graphs

### Graph 1: Per-Iteration Latency Distributions
Shows violin, box, raw jittered samples (outliers visible), and empirical CDF comparing `separate_cores` vs. `shared_core`.

![Graph 1: Per-Iteration Latency Distributions](graphs/1_latency_distributions.png)

### Graph 2: Execution Latency Over Time
Shows successive per-iteration wall latency for both workers, exposing quiet, tightly bounded execution on separate cores versus recurrent 10–40 ms preemption spikes under shared-core contention.

![Graph 2: Execution Latency Over Time](graphs/2_latency_over_time.png)

### Graph 3: Tail Latency Comparison (p50, p95, p99)
Under `shared_core`, median latency increases **5.0×**, p95 increases **27.5×**, and p99 increases **22.8×**.

![Graph 3: Tail Latency Comparison](graphs/3_tail_latency_comparison.png)

### Graph 4: Cache-Stall Pressure (Hardware PMU CPI) & Involuntary Context Switches
With identical instructions executed per iteration, hardware CPI rises from `0.45` (`single_worker`) → `1.10` (`separate_cores`) → `4.25` (`shared_core`), while involuntary preemptions rise **150×** (`76 → 11,430`). On Linux, `scripts/analyze.py` automatically plots raw `LLC misses per iteration` when available.

![Graph 4: Cache-Stall Pressure and Context Switches](graphs/4_cache_and_context_switches.png)

### Graph 5: Total Throughput Comparison
Separate physical cores sustain **10.73×** higher measured throughput (`2,810.4` vs. `261.9` iterations/sec).

![Graph 5: Throughput Comparison](graphs/5_throughput_comparison.png)

### Graph 6: Root-Cause Decomposition Across All 6 Controlled Regimes
Separates mean wall latency into **Active In-Core CPU Time** vs. **OS Scheduler Runqueue Wait** and compares relative (`CV`) and tail (`p99 − p50`) jitter across all controls.

![Graph 6: Root-Cause Decomposition of Jitter](graphs/6_jitter_root_cause_decomposition.png)

---

## Why the Jitter & Time Distributions Differ (Root-Cause Analysis)

Comparing the primary configurations against the four ablation controls isolates **seven distinct causes**:

1. **OS Scheduler Preemption & Quantum Slicing (primary driver of tail spikes)**
   - `separate_cores` sees **0.0%** of iterations with `> 0.5 ms` runqueue wait (`wait_p95 = 0.000 ms`, `nivcsw = 76`).
   - `shared_core` sees **47.2%** of iterations preempted (`wait > 0.5 ms`), **27.2%** waiting `> 5 ms`, and `wait_p95 = 20.51 ms` (`nivcsw = 11,430`).
   - XNU slices runnable threads in ~10 ms quanta: iterations finishing within one quantum take ~2–3 ms, while iterations crossing 1–2 quantum boundaries wait 10–30 ms on the runqueue, producing **55.6% of mean wall time** (`4.17 / 7.49 ms`) and the dramatic right tail in Graphs 1–3.

2. **Shared L2 Cache Capacity Thrashing (present even on separate cores)**
   - Comparing `single_worker` (8 MB working set) to `separate_cores` (2 × 8 MB = 16 MB) isolates pure shared-L2 interference with zero core sharing (`wait_p95 = 0.000 ms`, `P-core = 99.7%`).
   - One 8 MB array fits in the P-core cluster's **12 MB shared L2** (`CPI = 0.45`, `cpu_p50 = 0.28 ms`). Two workers total **16 MB > 12 MB**, continually evicting each other's cache lines into SLC/DRAM and raising **CPI by 2.44×** (`0.45 → 1.10`) and **median latency by 2.41×** (`0.28 → 0.68 ms`).

3. **L1/L2/SLC Eviction & Unified DRAM Bandwidth Saturation (`shared_core_alu` vs. `shared_core`)**
   - Both regimes have the exact same 2:1 oversubscription and ~60% P-core share, yet `shared_core_alu` uses 14 register-only co-runners (`0` cache footprint) while `shared_core` uses 14 memory-walking co-runners (**128 MB** aggregate footprint > 12 MB L2 + 8 MB SLC).
   - Saturating M1's unified LPDDR4X memory controller inflates **hardware CPI to `4.25`** (3.86× over `separate_cores`, 9.4× over `single_worker`) and pushes **active `cpu_p50` up 7.5×** over `shared_core_alu` (`0.32 → 2.39 ms`).
   - Crucially, slower in-core execution **compounds OS preemption**: stretching each iteration from `0.32 ms` to `2.39–7.28 ms` makes it nearly **5× more likely** to get caught by a scheduler quantum boundary (`47.2%` vs. `9.8%` preempted iterations).

4. **Heterogeneous Core Asymmetry & P↔E Migration (Apple Silicon big.LITTLE bimodality)**
   - Exceeding 4 runnable threads causes XNU to schedule work across both fast Firestorm P-cores (12 MB L2) and slower Icestorm E-cores (4 MB L2).
   - Even excluding OS wait, active `cpu_ms` becomes bimodal: in `shared_core_alu`, `cpu_p50 = 0.32 ms` (P-core hitting L2) vs. `cpu_p99 = 3.05 ms` (E-core spilling its 4 MB L2); in `shared_core`, `cpu_p25 = 2.28 ms` (DRAM-bound P-core) vs. `cpu_p95 = 6.96 ms` (DRAM-bound E-core / mid-iteration migration).

5. **Post-Preemption Microarchitectural Cold-Start**
   - In the homogeneous `ecore_separate` vs. `ecore_shared` control (`0.0%` P-core, removing big.LITTLE heterogeneity), moving from 2 to 8 threads still raises active `cpu_p50` by **+10.3%** (`4.60 → 5.07 ms`) and CPI by **+15.2%** (`3.44 → 3.96`) due to L1d/TLB/branch-predictor/prefetcher refill after each of the `24,705` preemptions plus shared DRAM queuing.

6. **Background OS Daemons, Timer Interrupts & Background Throttling**
   - Minor tail jitter in `single_worker` (`CV = 0.14`) and `separate_cores` (`CV = 0.18`) stems from macOS timer interrupts, system daemons, and brief DVFS shifts.
   - Under `taskpolicy -b` (`ecore_separate`), even 2 threads on 4 E-cores experience `wait_mean = 2.12 ms` and `5,014` preemptions because macOS shares E-cores with background system daemons and applies background duty-cycle throttling.

7. **Relative (`CV`) vs. Absolute (`σ`, `p99`) Jitter**
   - `shared_core_alu` shows the highest **CV** (`2.54` vs. `1.03`) even though `shared_core` has **2.2× larger absolute standard deviation** (`7.71 ms` vs. `3.50 ms`) and **1.9× worse p99** (`31.06 ms` vs. `16.47 ms`). Because unpreempted P-core iterations in `shared_core_alu` remain ultra-fast (`0.32 ms`), the mean stays low (`1.38 ms`) while occasional 16 ms preemption/E-core spikes dominate `σ / μ`; in `shared_core`, DRAM saturation shifts *every* iteration upward (`mean = 7.49 ms`), inflating the denominator of `CV`.
