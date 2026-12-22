# Experiment: CPU Cache Contention and Execution-Time Jitter

## Objective

Build a reproducible systems experiment demonstrating how resource contention, particularly CPU cache interference, can increase execution-time variability (jitter).

Compare two execution configurations:

1. **Shared-core configuration:** Two threads execute on the same physical CPU core, causing time-sharing through OS scheduling.
2. **Separate-core configuration:** Two threads execute concurrently on separate physical CPU cores.

The goal is to investigate whether separating workloads across independent execution resources reduces cache interference and improves execution-time predictability.

## 1. Workload

Implement two CPU-intensive worker threads in C++.

Each thread should repeatedly iterate over its own large array, performing a deterministic computation on every element.

Requirements:
- Use arrays significantly larger than the L1/L2 cache to create meaningful cache pressure.
- Give each thread its own array to avoid false sharing and data races.
- Use a deterministic access pattern.
- Perform enough iterations to generate statistically meaningful measurements.
- Prevent compiler optimizations from eliminating the computation.
- Ensure both threads perform equivalent amounts of work.

For example, each worker can repeatedly calculate a checksum over its assigned array.

## 2. Experimental configurations

### Configuration A: Shared physical core

Pin both worker threads to the same physical CPU core using CPU affinity.

This forces them to share execution time through OS scheduling and potentially compete for cache resources.

### Configuration B: Separate physical cores

Pin each worker thread to a different physical CPU core.

Both threads should execute concurrently without competing for execution time on the same core.

Where possible, select cores on the same CPU socket to control for NUMA effects.

Document the CPU topology and verify that the selected cores are genuinely separate physical cores rather than SMT siblings.

## 3. Measurements

For each configuration, collect:

- Total execution time.
- Individual worker execution times.
- Per-iteration execution latency.
- Throughput (iterations per second).
- Mean latency.
- Median latency (p50).
- p95 latency.
- p99 latency.
- Standard deviation.
- Coefficient of variation (standard deviation / mean).

Run enough iterations to produce meaningful latency distributions.

Use a high-resolution monotonic clock. Minimize measurement overhead and exclude initialization and warm-up periods.

## 4. Cache-related measurements

Where supported, use Linux performance counters (`perf stat` / `perf_event_open`) to collect:

- L1 data cache misses.
- LLC (last-level cache) misses.
- Cache references.
- Instructions executed.
- CPU cycles.
- Context switches.
- CPU migrations.

Explain any hardware-specific limitations in the available counters.

## 5. Graphs and visualization

Generate publication-quality graphs comparing the two configurations.

At minimum, produce:

**Graph 1: Latency distributions**
- Plot per-iteration execution latency for both configurations.
- Use box plots or violin plots.
- Make outliers visible.

**Graph 2: Latency over time**
- Plot execution latency across successive iterations.
- Show whether one configuration experiences more variability or occasional spikes.

**Graph 3: Tail latency comparison**
- Compare p50, p95, and p99 latency across configurations.

**Graph 4: Cache misses**
- Compare LLC cache misses per iteration.
- Include context-switch counts if available.

**Graph 5: Throughput**
- Compare total throughput between configurations.

Use Python (pandas and matplotlib) for data processing and visualization. Save all graphs as PNG files.

## 6. Experimental