#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <string>
#include <thread>
#include <vector>

#include <pthread.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <libproc.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <pthread/qos.h>
#include <sys/sysctl.h>
#elif defined(__linux__)
#include <linux/perf_event.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#endif

namespace {

constexpr size_t kCacheLineBytes = 128; // Safe for both x86 (64B) and Apple Silicon (128B)

struct Config {
    std::string mode = "separate_cores";
    // Modes:
    //   separate_cores    : 2 measured workers on separate physical cores
    //   shared_core       : 2 measured workers sharing core(s) (Linux: pinned to core0;
    //                       macOS: 2:1 physical-core oversubscription with identical cache-walking co-runners)
    //   single_worker     : 1 measured worker baseline (fits in 12 MB P-core L2)
    //   shared_core_alu   : 2 measured workers + pure-ALU register-only co-runners (2:1 scheduling, 0 extra cache load)
    //   ecore_separate    : 2 measured workers on homogeneous E-cores (run under `taskpolicy -b` on macOS)
    //   ecore_shared      : 2 measured workers + 6 identical co-runners on homogeneous 4 E-cores (`taskpolicy -b`)
    size_t array_mb = 8;
    int warmup_iters = 25;
    int measured_iters = 250;
    int core0 = 0;
    int core1 = 1;
    int co_runners = -1; // -1 = auto based on mode and CPU count
    std::string out_csv = "results/latencies.csv";
    std::string summary_csv = "results/summary.csv";
    bool append_summary = false;
};

struct alignas(kCacheLineBytes) WorkerBuffer {
    uint64_t* data = nullptr;
    size_t count = 0;
};

struct IterationSample {
    int worker_id;
    int iteration;
    uint64_t wall_ns;
    uint64_t cpu_ns;
    uint64_t checksum;
};

struct ProcessCounters {
    uint64_t cycles = 0;
    uint64_t instructions = 0;
    uint64_t p_cycles = 0;
    uint64_t p_instructions = 0;
    uint64_t runnable_ns = 0;
    uint64_t user_ns = 0;
    uint64_t sys_ns = 0;
    int64_t nvcsw = 0;
    int64_t nivcsw = 0;
    // Linux perf_event_open hardware counters (-1 when unavailable)
    int64_t l1d_misses = -1;
    int64_t llc_misses = -1;
    int64_t cache_refs = -1;
    int64_t cpu_migrations = -1;
};

inline uint64_t thread_cpu_ns() {
    timespec ts{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
}

#if defined(__APPLE__)
inline double mach_ticks_to_ns_scale() {
    static double scale = []() {
        mach_timebase_info_data_t tb{};
        mach_timebase_info(&tb);
        return static_cast<double>(tb.numer) / static_cast<double>(tb.denom);
    }();
    return scale;
}

ProcessCounters read_process_counters() {
    ProcessCounters pc{};
    rusage_info_v6 ri{};
    if (proc_pid_rusage(getpid(), RUSAGE_INFO_V6, reinterpret_cast<rusage_info_t*>(&ri)) == 0) {
        pc.cycles = ri.ri_cycles;
        pc.instructions = ri.ri_instructions;
        pc.p_cycles = ri.ri_pcycles;
        pc.p_instructions = ri.ri_pinstructions;
        double scale = mach_ticks_to_ns_scale();
        pc.runnable_ns = static_cast<uint64_t>(ri.ri_runnable_time * scale);
        pc.user_ns = static_cast<uint64_t>(ri.ri_user_time * scale);
        pc.sys_ns = static_cast<uint64_t>(ri.ri_system_time * scale);
    }
    rusage ru{};
    if (getrusage(RUSAGE_SELF, &ru) == 0) {
        pc.nvcsw = ru.ru_nvcsw;
        pc.nivcsw = ru.ru_nivcsw;
    }
    return pc;
}

int detect_ncpu() {
    int ncpu = 8;
    size_t sz = sizeof(ncpu);
    sysctlbyname("hw.ncpu", &ncpu, &sz, nullptr, 0);
    return ncpu;
}

int detect_ecpu() {
    int ecpu = 4;
    size_t sz = sizeof(ecpu);
    if (sysctlbyname("hw.perflevel1.physicalcpu", &ecpu, &sz, nullptr, 0) != 0) {
        ecpu = std::max(1, detect_ncpu() / 2);
    }
    return ecpu;
}

#elif defined(__linux__)

class LinuxPerfCounters {
public:
    void open_all() {
        fd_cycles_ = open_ev(PERF_TYPE_HARDWARE, PERF_COUNT_HW_CPU_CYCLES);
        fd_instr_ = open_ev(PERF_TYPE_HARDWARE, PERF_COUNT_HW_INSTRUCTIONS);
        fd_cache_refs_ = open_ev(PERF_TYPE_HARDWARE, PERF_COUNT_HW_CACHE_REFERENCES);
        fd_llc_misses_ = open_ev(PERF_TYPE_HW_CACHE,
            PERF_COUNT_HW_CACHE_LL | (PERF_COUNT_HW_CACHE_OP_READ << 8) | (PERF_COUNT_HW_CACHE_RESULT_MISS << 16));
        fd_l1d_misses_ = open_ev(PERF_TYPE_HW_CACHE,
            PERF_COUNT_HW_CACHE_L1D | (PERF_COUNT_HW_CACHE_OP_READ << 8) | (PERF_COUNT_HW_CACHE_RESULT_MISS << 16));
        fd_migrations_ = open_ev(PERF_TYPE_SOFTWARE, PERF_COUNT_SW_CPU_MIGRATIONS);
    }
    void reset_and_enable() {
        for (int fd : all_fds()) {
            if (fd >= 0) {
                ioctl(fd, PERF_EVENT_IOC_RESET, 0);
                ioctl(fd, PERF_EVENT_IOC_ENABLE, 0);
            }
        }
    }
    void disable() {
        for (int fd : all_fds()) {
            if (fd >= 0) ioctl(fd, PERF_EVENT_IOC_DISABLE, 0);
        }
    }
    void fill(ProcessCounters& pc) const {
        if (fd_cycles_ >= 0) pc.cycles = read_fd(fd_cycles_);
        if (fd_instr_ >= 0) pc.instructions = read_fd(fd_instr_);
        if (fd_cache_refs_ >= 0) pc.cache_refs = static_cast<int64_t>(read_fd(fd_cache_refs_));
        if (fd_llc_misses_ >= 0) pc.llc_misses = static_cast<int64_t>(read_fd(fd_llc_misses_));
        if (fd_l1d_misses_ >= 0) pc.l1d_misses = static_cast<int64_t>(read_fd(fd_l1d_misses_));
        if (fd_migrations_ >= 0) pc.cpu_migrations = static_cast<int64_t>(read_fd(fd_migrations_));
    }
    ~LinuxPerfCounters() {
        for (int fd : all_fds()) {
            if (fd >= 0) close(fd);
        }
    }

private:
    int fd_cycles_ = -1, fd_instr_ = -1, fd_cache_refs_ = -1;
    int fd_llc_misses_ = -1, fd_l1d_misses_ = -1, fd_migrations_ = -1;

    std::vector<int> all_fds() const {
        return {fd_cycles_, fd_instr_, fd_cache_refs_, fd_llc_misses_, fd_l1d_misses_, fd_migrations_};
    }

    static int open_ev(uint32_t type, uint64_t config) {
        perf_event_attr pe{};
        pe.type = type;
        pe.size = sizeof(pe);
        pe.config = config;
        pe.disabled = 1;
        pe.exclude_kernel = 0;
        pe.exclude_hv = 1;
        pe.inherit = 1;
        return static_cast<int>(syscall(__NR_perf_event_open, &pe, 0, -1, -1, 0));
    }

    static uint64_t read_fd(int fd) {
        uint64_t val = 0;
        if (read(fd, &val, sizeof(val)) != sizeof(val)) return 0;
        return val;
    }
};

ProcessCounters read_process_counters() {
    ProcessCounters pc{};
    rusage ru{};
    if (getrusage(RUSAGE_SELF, &ru) == 0) {
        pc.nvcsw = ru.ru_nvcsw;
        pc.nivcsw = ru.ru_nivcsw;
        pc.user_ns = ru.ru_utime.tv_sec * 1000000000ULL + ru.ru_utime.tv_usec * 1000ULL;
        pc.sys_ns = ru.ru_stime.tv_sec * 1000000000ULL + ru.ru_stime.tv_usec * 1000ULL;
    }
    return pc;
}

int detect_ncpu() { return static_cast<int>(sysconf(_SC_NPROCESSORS_ONLN)); }
int detect_ecpu() { return detect_ncpu(); }
#endif

// Deterministic cache-pressure kernel:
// Walks every 128-byte cache line in a fixed coprime stride to defeat naive sequential prefetching,
// touching all elements deterministically and mixing them into a checksum.
// Performs identical work on every iteration and cannot be optimized away.
__attribute__((noinline))
uint64_t run_array_checksum_iteration(const uint64_t* data, size_t count, uint64_t seed) {
    // Elements per 128-byte cache line = 16 uint64_t
    constexpr size_t kElemsPerLine = kCacheLineBytes / sizeof(uint64_t);
    const size_t num_lines = count / kElemsPerLine;
    // Fixed stride coprime to power-of-2 num_lines (7919 is prime & odd, jumps ~1 MB per step)
    const size_t line_stride = 7919;
    const size_t mask = num_lines - 1;

    uint64_t acc = seed ^ 0x9e3779b97f4a7c15ULL;
    size_t line = 0;

    // Two deterministic passes per iteration so each iteration lands in the ~2-5 ms range
    // (clearly exposing 10 ms OS scheduler quantum slicing as well as L1/L2/DRAM miss penalties).
    for (int pass = 0; pass < 2; ++pass) {
        for (size_t i = 0; i < num_lines; ++i) {
            const uint64_t* ptr = data + (line * kElemsPerLine);
            // Touch four words across the 128-byte line with a lightweight data-dependent mix
            uint64_t v0 = ptr[0];
            uint64_t v1 = ptr[4];
            uint64_t v2 = ptr[8];
            uint64_t v3 = ptr[12];
            uint64_t combined = (v0 ^ (v1 + 0x9e3779b97f4a7c15ULL)) + (v2 ^ (v3 << 7));
            acc = (acc * 6364136223846793005ULL + combined) ^ (acc >> 33);
            line = (line + line_stride) & mask;
        }
        line = (line + 17) & mask;
    }
    return acc;
}

// Pure-register ALU loop with zero memory/cache traffic (used in shared_core_alu control).
__attribute__((noinline))
uint64_t run_alu_spin_chunk(uint64_t state) {
    uint64_t x = state | 1ULL;
    uint64_t y = state ^ 0xdeadbeefcafebabeULL;
    for (int i = 0; i < 40000; ++i) {
        x = x * 6364136223846793005ULL + 1442695040888963407ULL;
        y ^= (x >> 13);
        y *= 0x2545F4914F6CDD1DULL;
    }
    return x ^ y;
}

WorkerBuffer alloc_worker_buffer(size_t array_mb, uint64_t worker_seed) {
    size_t bytes = array_mb * 1024ULL * 1024ULL;
    size_t count = bytes / sizeof(uint64_t);
    // Round down to power-of-two number of 128-byte cache lines for fast bitmask wrap
    constexpr size_t kElemsPerLine = kCacheLineBytes / sizeof(uint64_t);
    size_t num_lines = count / kElemsPerLine;
    size_t pow2_lines = 1;
    while ((pow2_lines << 1) <= num_lines) pow2_lines <<= 1;
    count = pow2_lines * kElemsPerLine;
    bytes = count * sizeof(uint64_t);

    void* ptr = nullptr;
    if (posix_memalign(&ptr, 4096, bytes) != 0 || !ptr) {
        std::cerr << "Failed to allocate " << bytes << " bytes\n";
        std::exit(1);
    }
    auto* arr = static_cast<uint64_t*>(ptr);
    uint64_t s = 0x123456789abcdef0ULL ^ (worker_seed * 0x9e3779b97f4a7c15ULL);
    for (size_t i = 0; i < count; ++i) {
        s = s * 6364136223846793005ULL + 1442695040888963407ULL;
        arr[i] = s;
    }
    return {arr, count};
}

void pin_or_configure_thread(const Config& cfg, int worker_idx) {
#if defined(__linux__)
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    int target_core = (cfg.mode == "shared_core" || cfg.mode == "shared_core_alu")
                          ? cfg.core0
                          : (worker_idx % 2 == 0 ? cfg.core0 : cfg.core1);
    CPU_SET(target_core, &cpuset);
    if (pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &cpuset) != 0) {
        std::cerr << "Warning: pthread_setaffinity_np failed for core " << target_core << "\n";
    }
#elif defined(__APPLE__)
    // Note: On Apple Silicon macOS, THREAD_AFFINITY_POLICY returns KERN_NOT_SUPPORTED (46).
    // For P-core modes we request QOS_CLASS_USER_INTERACTIVE so XNU schedules onto Firestorm P-cores;
    // for ecore_* modes the process is launched under `taskpolicy -b` which strictly clamps to Icestorm E-cores.
    (void)worker_idx;
    if (cfg.mode != "ecore_separate" && cfg.mode != "ecore_shared") {
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    }
#endif
}

double percentile_sorted(const std::vector<double>& sorted, double p) {
    if (sorted.empty()) return 0.0;
    double idx = (p / 100.0) * (sorted.size() - 1);
    size_t lo = static_cast<size_t>(std::floor(idx));
    size_t hi = static_cast<size_t>(std::ceil(idx));
    double frac = idx - lo;
    return sorted[lo] * (1.0 - frac) + sorted[hi] * frac;
}

Config parse_args(int argc, char** argv) {
    Config cfg;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::cerr << "Missing value for " << arg << "\n";
                std::exit(1);
            }
            return argv[++i];
        };
        if (arg == "--mode") cfg.mode = next();
        else if (arg == "--array-mb") cfg.array_mb = std::stoull(next());
        else if (arg == "--warmup") cfg.warmup_iters = std::stoi(next());
        else if (arg == "--iters") cfg.measured_iters = std::stoi(next());
        else if (arg == "--core0") cfg.core0 = std::stoi(next());
        else if (arg == "--core1") cfg.core1 = std::stoi(next());
        else if (arg == "--corunners") cfg.co_runners = std::stoi(next());
        else if (arg == "--out-csv") cfg.out_csv = next();
        else if (arg == "--summary-csv") cfg.summary_csv = next();
        else if (arg == "--append-summary") cfg.append_summary = true;
        else {
            std::cerr << "Unknown argument: " << arg << "\n";
            std::exit(1);
        }
    }
    return cfg;
}

} // namespace

int main(int argc, char** argv) {
    Config cfg = parse_args(argc, argv);

    const int num_measured = (cfg.mode == "single_worker") ? 1 : 2;
    int num_corunners = cfg.co_runners;
    if (num_corunners < 0) {
#if defined(__linux__)
        // On Linux we have hard per-core pinning, so 0 extra co-runners are needed for shared_core
        num_corunners = 0;
#else
        const int ncpu = detect_ncpu();
        const int ecpu = detect_ecpu();
        if (cfg.mode == "shared_core" || cfg.mode == "shared_core_alu") {
            // 2:1 physical-core oversubscription across all physical cores (e.g., 16 threads on 8-core M1)
            num_corunners = std::max(0, 2 * ncpu - num_measured);
        } else if (cfg.mode == "ecore_shared") {
            // 2:1 physical-core oversubscription strictly across the 4 homogeneous E-cores (8 threads on 4 E-cores)
            num_corunners = std::max(0, 2 * ecpu - num_measured);
        } else {
            num_corunners = 0;
        }
#endif
    }

    const bool alu_corunners = (cfg.mode == "shared_core_alu");

    // Pre-allocate and touch all buffers BEFORE timing begins (excludes page faults & initialization)
    std::vector<WorkerBuffer> measured_bufs(num_measured);
    for (int i = 0; i < num_measured; ++i) {
        measured_bufs[i] = alloc_worker_buffer(cfg.array_mb, static_cast<uint64_t>(i + 1));
    }
    std::vector<WorkerBuffer> corunner_bufs;
    if (!alu_corunners && num_corunners > 0) {
        corunner_bufs.resize(num_corunners);
        for (int i = 0; i < num_corunners; ++i) {
            corunner_bufs[i] = alloc_worker_buffer(cfg.array_mb, static_cast<uint64_t>(100 + i));
        }
    }

    const int total_threads = num_measured + num_corunners;
    std::atomic<int> ready_warmup{0};
    std::atomic<bool> start_warmup{false};
    std::atomic<int> done_warmup{0};
    std::atomic<bool> start_measure{false};
    std::atomic<bool> stop_corunners{false};
    std::atomic<uint64_t> global_sink{0};

    std::vector<std::vector<IterationSample>> samples(num_measured);
    std::vector<double> worker_total_ms(num_measured, 0.0);
    for (int i = 0; i < num_measured; ++i) {
        samples[i].reserve(cfg.measured_iters);
    }

    // Spawn co-runner threads (active throughout warmup and measurement)
    std::vector<std::thread> corunner_threads;
    corunner_threads.reserve(num_corunners);
    for (int c = 0; c < num_corunners; ++c) {
        corunner_threads.emplace_back([&, c]() {
            pin_or_configure_thread(cfg, num_measured + c);
            ready_warmup.fetch_add(1, std::memory_order_release);
            while (!start_warmup.load(std::memory_order_acquire)) {}
            uint64_t acc = static_cast<uint64_t>(c + 77);
            while (!stop_corunners.load(std::memory_order_relaxed)) {
                if (alu_corunners) {
                    acc = run_alu_spin_chunk(acc);
                } else {
                    acc = run_array_checksum_iteration(corunner_bufs[c].data, corunner_bufs[c].count, acc);
                }
            }
            global_sink.fetch_xor(acc, std::memory_order_relaxed);
        });
    }

    // Spawn measured worker threads
    std::vector<std::thread> worker_threads;
    worker_threads.reserve(num_measured);
    for (int w = 0; w < num_measured; ++w) {
        worker_threads.emplace_back([&, w]() {
            pin_or_configure_thread(cfg, w);
            ready_warmup.fetch_add(1, std::memory_order_release);
            while (!start_warmup.load(std::memory_order_acquire)) {}

            uint64_t acc = static_cast<uint64_t>(w + 1);
            // Warm-up iterations (excluded from measurement)
            for (int it = 0; it < cfg.warmup_iters; ++it) {
                acc = run_array_checksum_iteration(measured_bufs[w].data, measured_bufs[w].count, acc);
            }

            // Synchronize measured workers before timed window begins
            done_warmup.fetch_add(1, std::memory_order_release);
            while (!start_measure.load(std::memory_order_acquire)) {}

            auto worker_t0 = std::chrono::steady_clock::now();
            for (int it = 0; it < cfg.measured_iters; ++it) {
                auto t0 = std::chrono::steady_clock::now();
                uint64_t c0 = thread_cpu_ns();

                acc = run_array_checksum_iteration(measured_bufs[w].data, measured_bufs[w].count, acc);

                uint64_t c1 = thread_cpu_ns();
                auto t1 = std::chrono::steady_clock::now();

                uint64_t wall_ns = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
                uint64_t cpu_ns = (c1 >= c0) ? (c1 - c0) : 0;

                samples[w].push_back({w, it, wall_ns, cpu_ns, acc});
            }
            auto worker_t1 = std::chrono::steady_clock::now();
            worker_total_ms[w] = std::chrono::duration<double, std::milli>(worker_t1 - worker_t0).count();
            global_sink.fetch_xor(acc, std::memory_order_relaxed);
        });
    }

    // Release warmup
    while (ready_warmup.load(std::memory_order_acquire) < total_threads) {
        std::this_thread::yield();
    }
    start_warmup.store(true, std::memory_order_release);

    // Wait for measured workers to finish warmup
    while (done_warmup.load(std::memory_order_acquire) < num_measured) {
        std::this_thread::yield();
    }

#if defined(__linux__)
    LinuxPerfCounters perf;
    perf.open_all();
    perf.reset_and_enable();
#endif

    // Snapshot counters and start measurement window
    ProcessCounters cnt_start = read_process_counters();
    auto total_t0 = std::chrono::steady_clock::now();
    start_measure.store(true, std::memory_order_release);

    for (auto& t : worker_threads) t.join();
    auto total_t1 = std::chrono::steady_clock::now();
    ProcessCounters cnt_end = read_process_counters();

#if defined(__linux__)
    perf.disable();
    perf.fill(cnt_end);
#endif

    stop_corunners.store(true, std::memory_order_release);
    for (auto& t : corunner_threads) t.join();

    // Free buffers
    for (auto& b : measured_bufs) free(b.data);
    for (auto& b : corunner_bufs) free(b.data);

    // Compute aggregate statistics
    const double total_wall_ms = std::chrono::duration<double, std::milli>(total_t1 - total_t0).count();
    const int total_measured_iters = num_measured * cfg.measured_iters;
    const double throughput_ips = total_measured_iters / (total_wall_ms / 1000.0);

    std::vector<double> wall_ms_all;
    std::vector<double> cpu_ms_all;
    std::vector<double> wait_ms_all;
    wall_ms_all.reserve(total_measured_iters);
    cpu_ms_all.reserve(total_measured_iters);
    wait_ms_all.reserve(total_measured_iters);

    for (int w = 0; w < num_measured; ++w) {
        for (const auto& s : samples[w]) {
            double wms = s.wall_ns / 1e6;
            double cms = s.cpu_ns / 1e6;
            wall_ms_all.push_back(wms);
            cpu_ms_all.push_back(cms);
            wait_ms_all.push_back(std::max(0.0, wms - cms));
        }
    }

    auto compute_stats = [](std::vector<double> vals) {
        std::sort(vals.begin(), vals.end());
        double mean = std::accumulate(vals.begin(), vals.end(), 0.0) / vals.size();
        double sq = 0.0;
        for (double v : vals) sq += (v - mean) * (v - mean);
        double stddev = std::sqrt(sq / (vals.size() > 1 ? vals.size() - 1 : 1));
        struct S { double mean, p50, p95, p99, max_v, stddev, cv; };
        return S{mean, percentile_sorted(vals, 50), percentile_sorted(vals, 95),
                 percentile_sorted(vals, 99), vals.back(), stddev, mean > 0 ? stddev / mean : 0.0};
    };

    auto ws = compute_stats(wall_ms_all);
    auto cs = compute_stats(cpu_ms_all);
    auto qws = compute_stats(wait_ms_all);

    const uint64_t d_cycles = (cnt_end.cycles >= cnt_start.cycles) ? (cnt_end.cycles - cnt_start.cycles) : 0;
    const uint64_t d_instr = (cnt_end.instructions >= cnt_start.instructions) ? (cnt_end.instructions - cnt_start.instructions) : 0;
    const uint64_t d_pcycles = (cnt_end.p_cycles >= cnt_start.p_cycles) ? (cnt_end.p_cycles - cnt_start.p_cycles) : 0;
    const uint64_t d_runnable_ns = (cnt_end.runnable_ns >= cnt_start.runnable_ns) ? (cnt_end.runnable_ns - cnt_start.runnable_ns) : 0;
    const int64_t d_nvcsw = cnt_end.nvcsw - cnt_start.nvcsw;
    const int64_t d_nivcsw = cnt_end.nivcsw - cnt_start.nivcsw;
    const double cpi = d_instr > 0 ? static_cast<double>(d_cycles) / d_instr : 0.0;
    const double p_core_pct = d_cycles > 0 ? (100.0 * static_cast<double>(d_pcycles) / d_cycles) : 0.0;

    // Write per-iteration CSV
    {
        std::ofstream f(cfg.out_csv);
        f << "mode,worker_id,iteration,wall_ms,cpu_ms,preempt_wait_ms,checksum\n";
        f << std::fixed << std::setprecision(6);
        for (int w = 0; w < num_measured; ++w) {
            for (const auto& s : samples[w]) {
                double wms = s.wall_ns / 1e6;
                double cms = s.cpu_ns / 1e6;
                double pms = std::max(0.0, wms - cms);
                f << cfg.mode << "," << s.worker_id << "," << s.iteration << ","
                  << wms << "," << cms << "," << pms << "," << s.checksum << "\n";
            }
        }
    }

    // Write summary CSV
    {
        bool need_header = !cfg.append_summary;
        if (cfg.append_summary) {
            std::ifstream check(cfg.summary_csv);
            need_header = !check.good() || check.peek() == std::ifstream::traits_type::eof();
        }
        std::ofstream f(cfg.summary_csv, cfg.append_summary ? std::ios::app : std::ios::trunc);
        if (need_header) {
            f << "mode,num_measured_workers,num_corunners,array_mb,measured_iters_per_worker,"
              << "total_wall_ms,worker0_ms,worker1_ms,throughput_ips,"
              << "wall_mean_ms,wall_p50_ms,wall_p95_ms,wall_p99_ms,wall_max_ms,wall_std_ms,wall_cv,"
              << "cpu_mean_ms,cpu_p50_ms,cpu_p95_ms,cpu_p99_ms,cpu_std_ms,cpu_cv,"
              << "wait_mean_ms,wait_p95_ms,wait_p99_ms,"
              << "cycles,instructions,cpi,p_core_pct,runnable_ms,nvcsw,nivcsw,"
              << "l1d_misses,llc_misses,cache_refs,cpu_migrations,sink\n";
        }
        f << std::fixed << std::setprecision(6);
        double w0_ms = num_measured >= 1 ? worker_total_ms[0] : 0.0;
        double w1_ms = num_measured >= 2 ? worker_total_ms[1] : 0.0;
        f << cfg.mode << "," << num_measured << "," << num_corunners << ","
          << cfg.array_mb << "," << cfg.measured_iters << ","
          << total_wall_ms << "," << w0_ms << "," << w1_ms << "," << throughput_ips << ","
          << ws.mean << "," << ws.p50 << "," << ws.p95 << "," << ws.p99 << "," << ws.max_v << "," << ws.stddev << "," << ws.cv << ","
          << cs.mean << "," << cs.p50 << "," << cs.p95 << "," << cs.p99 << "," << cs.stddev << "," << cs.cv << ","
          << qws.mean << "," << qws.p95 << "," << qws.p99 << ","
          << d_cycles << "," << d_instr << "," << cpi << "," << p_core_pct << ","
          << (d_runnable_ns / 1e6) << "," << d_nvcsw << "," << d_nivcsw << ","
          << cnt_end.l1d_misses << "," << cnt_end.llc_misses << "," << cnt_end.cache_refs << ","
          << cnt_end.cpu_migrations << "," << global_sink.load() << "\n";
    }

    // Concise stdout report
    std::cout << std::fixed << std::setprecision(3)
              << "[" << cfg.mode << "] workers=" << num_measured << " corunners=" << num_corunners
              << " | total=" << total_wall_ms << "ms thr=" << throughput_ips << " it/s"
              << " | wall(p50/p95/p99/cv)=" << ws.p50 << "/" << ws.p95 << "/" << ws.p99 << "/" << ws.cv
              << " | cpu_p50=" << cs.p50 << "ms wait_p95=" << qws.p95 << "ms"
              << " | CPI=" << cpi << " P-core=" << p_core_pct << "% nivcsw=" << d_nivcsw << "\n";

    return 0;
}
