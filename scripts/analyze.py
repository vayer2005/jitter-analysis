#!/usr/bin/env python3
"""
Analyze benchmark results and generate publication-quality PNG graphs for the
CPU Cache Contention and Execution-Time Jitter experiment.
"""

from pathlib import Path
import numpy as np
import pandas as pd
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

ROOT = Path(__file__).resolve().parent.parent
RESULTS = ROOT / "results"
GRAPHS = ROOT / "graphs"
GRAPHS.mkdir(exist_ok=True)

# Clean publication-style defaults
plt.rcParams.update({
    "figure.dpi": 150,
    "savefig.dpi": 200,
    "font.size": 10,
    "axes.titlesize": 12,
    "axes.titleweight": "bold",
    "axes.labelsize": 10,
    "axes.grid": True,
    "grid.alpha": 0.25,
    "axes.spines.top": False,
    "axes.spines.right": False,
})

COLORS = {
    "single_worker": "#2E86AB",
    "separate_cores": "#2A9D8F",
    "shared_core_alu": "#E9C46A",
    "shared_core": "#E76F51",
    "ecore_separate": "#457B9D",
    "ecore_shared": "#9B5DE5",
}

LABELS = {
    "single_worker": "Single Worker\n(1 P-core, 8 MB ≤ 12 MB L2)",
    "separate_cores": "Separate Cores (Config B)\n(2 P-cores, 16 MB > 12 MB L2)",
    "shared_core_alu": "Shared Core + ALU Only\n(2:1 sched, 0 co-runner cache)",
    "shared_core": "Shared Core (Config A)\n(2:1 sched + cache contention)",
    "ecore_separate": "Homogeneous E-Cores: Separate\n(2 E-cores, 0% P-core)",
    "ecore_shared": "Homogeneous E-Cores: Shared\n(8 threads / 4 E-cores, 0% P-core)",
}

SHORT_LABELS = {
    "single_worker": "Single Worker\n(Baseline)",
    "separate_cores": "Separate Cores\n(Config B)",
    "shared_core_alu": "Shared Core\n(ALU Co-Runners)",
    "shared_core": "Shared Core\n(Config A)",
    "ecore_separate": "E-Core Separate\n(Homogeneous)",
    "ecore_shared": "E-Core Shared\n(Homogeneous 2:1)",
}


def load_data():
    summary = pd.read_csv(RESULTS / "summary.csv").set_index("mode")
    dfs = {}
    for mode in summary.index:
        p = RESULTS / f"latencies_{mode}.csv"
        if p.exists():
            dfs[mode] = pd.read_csv(p)
    return summary, dfs


def plot_1_latency_distributions(summary, dfs):
    """Graph 1: Per-iteration latency distributions (Shared Core vs Separate Cores) with outliers visible."""
    modes = ["separate_cores", "shared_core"]
    data = [dfs[m]["wall_ms"].values for m in modes]
    labels = ["Separate Cores\n(Config B)", "Shared Core\n(Config A)"]
    colors = [COLORS[m] for m in modes]

    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(12, 5.2), gridspec_kw={"width_ratios": [1.15, 1]})

    # Left: Violin + Box + Jittered raw points (shows exact shape + every outlier)
    parts = ax1.violinplot(data, positions=[1, 2], widths=0.65, showmeans=False, showmedians=False, showextrema=False)
    for body, col in zip(parts["bodies"], colors):
        body.set_facecolor(col)
        body.set_alpha(0.28)
        body.set_edgecolor(col)
        body.set_linewidth(1.2)

    bp = ax1.boxplot(
        data,
        positions=[1, 2],
        widths=0.22,
        patch_artist=True,
        showfliers=True,
        flierprops=dict(marker="o", markersize=4, markerfacecolor="#333333", markeredgecolor="none", alpha=0.65),
        medianprops=dict(color="#111111", linewidth=2.0),
        whiskerprops=dict(color="#333333", linewidth=1.2),
        capprops=dict(color="#333333", linewidth=1.2),
    )
    for patch, col in zip(bp["boxes"], colors):
        patch.set_facecolor(col)
        patch.set_alpha(0.75)

    rng = np.random.default_rng(42)
    for idx, (vals, col) in enumerate(zip(data, colors), start=1):
        jitter = rng.normal(0, 0.045, size=len(vals))
        ax1.scatter(np.full_like(vals, idx) + jitter, vals, s=8, color=col, alpha=0.35, zorder=2)

    ax1.set_xticks([1, 2])
    ax1.set_xticklabels(labels, fontsize=10, fontweight="bold")
    ax1.set_ylabel("Per-Iteration Wall Latency (ms)")
    ax1.set_title("Per-Iteration Latency Distribution (with Outliers)")

    # Annotate median, std, CV cleanly without overlapping data points
    ymax = max(d.max() for d in data)
    for idx, m in enumerate(modes, start=1):
        row = summary.loc[m]
        txt = f"p50 = {row['wall_p50_ms']:.2f} ms\nσ = {row['wall_std_ms']:.2f} ms\nCV = {row['wall_cv']:.2f}"
        y_pos = row["wall_max_ms"] + ymax * 0.05 if idx == 1 else row["wall_max_ms"] + ymax * 0.03
        ax1.text(
            idx,
            y_pos,
            txt,
            ha="center",
            va="bottom",
            fontsize=8.5,
            bbox=dict(boxstyle="round,pad=0.3", facecolor="white", edgecolor=COLORS[m], alpha=0.95),
        )
    ax1.set_ylim(0, ymax * 1.28)

    # Right: Empirical CDF (log-x or linear) to clearly show multimodal jumps & tail spread
    for m, lbl, col in zip(modes, ["Separate Cores (Config B)", "Shared Core (Config A)"], colors):
        vals = np.sort(dfs[m]["wall_ms"].values)
        cdf = np.arange(1, len(vals) + 1) / len(vals)
        ax2.plot(vals, cdf * 100.0, label=lbl, color=col, linewidth=2.2)
    ax2.axhline(50, color="#888888", linestyle="--", linewidth=0.9, alpha=0.7)
    ax2.axhline(95, color="#888888", linestyle=":", linewidth=0.9, alpha=0.7)
    ax2.axhline(99, color="#888888", linestyle="-.", linewidth=0.9, alpha=0.7)
    ax2.text(ax2.get_xlim()[1] * 0.98, 51.5, "p50", ha="right", fontsize=8, color="#555555")
    ax2.text(ax2.get_xlim()[1] * 0.98, 95.8, "p95", ha="right", fontsize=8, color="#555555")
    ax2.text(ax2.get_xlim()[1] * 0.98, 99.5, "p99", ha="right", fontsize=8, color="#555555")
    ax2.set_xlabel("Per-Iteration Wall Latency (ms)")
    ax2.set_ylabel("Cumulative Percentage of Iterations (%)")
    ax2.set_title("Empirical Latency CDF (Multimodal Spread & Tail)")
    ax2.legend(loc="lower right", frameon=True)

    fig.suptitle("Graph 1: Per-Iteration Latency Distributions — Separate vs. Shared Core", fontsize=13, fontweight="bold", y=0.99)
    fig.tight_layout(rect=[0, 0, 1, 0.95])
    fig.savefig(GRAPHS / "1_latency_distributions.png")
    plt.close(fig)


def plot_2_latency_over_time(summary, dfs):
    """Graph 2: Latency over successive iterations (time series for both workers)."""
    fig, axes = plt.subplots(2, 1, figsize=(12, 6.2), sharex=True, sharey=True)
    modes = [("separate_cores", "Separate Cores (Config B)"), ("shared_core", "Shared Core (Config A)")]

    for ax, (m, title) in zip(axes, modes):
        df = dfs[m]
        for w, ls, alpha in [(0, "-", 0.85), (1, "--", 0.7)]:
            sub = df[df["worker_id"] == w].sort_values("iteration")
            ax.plot(
                sub["iteration"],
                sub["wall_ms"],
                linestyle=ls,
                linewidth=1.2,
                alpha=alpha,
                color=COLORS[m] if w == 0 else "#264653",
                label=f"Worker {w} (wall)",
            )
        p50 = summary.loc[m, "wall_p50_ms"]
        p99 = summary.loc[m, "wall_p99_ms"]
        ax.axhline(p50, color="#111111", linestyle=":", linewidth=1.0, alpha=0.6, label=f"p50 = {p50:.2f} ms")
        ax.axhline(p99, color="#B00020", linestyle="-.", linewidth=1.0, alpha=0.6, label=f"p99 = {p99:.2f} ms")
        ax.set_ylabel("Wall Latency (ms)")
        ax.set_title(f"{title}  (σ = {summary.loc[m, 'wall_std_ms']:.2f} ms, CV = {summary.loc[m, 'wall_cv']:.2f})")
        ax.legend(loc="upper right", ncol=4, fontsize=8.5, frameon=True)

    axes[-1].set_xlabel("Iteration Index (after warm-up)")
    fig.suptitle("Graph 2: Per-Iteration Execution Latency Over Time", fontsize=13, fontweight="bold", y=0.99)
    fig.tight_layout(rect=[0, 0, 1, 0.95])
    fig.savefig(GRAPHS / "2_latency_over_time.png")
    plt.close(fig)


def plot_3_tail_latency(summary):
    """Graph 3: p50, p95, and p99 tail latency comparison."""
    metrics = [("wall_p50_ms", "p50 (Median)"), ("wall_p95_ms", "p95"), ("wall_p99_ms", "p99")]
    x = np.arange(len(metrics))
    width = 0.34

    sep_vals = [summary.loc["separate_cores", k] for k, _ in metrics]
    sh_vals = [summary.loc["shared_core", k] for k, _ in metrics]

    fig, ax = plt.subplots(figsize=(9.5, 5.0))
    b1 = ax.bar(x - width / 2, sep_vals, width, label="Separate Cores (Config B)", color=COLORS["separate_cores"], edgecolor="#1b4332")
    b2 = ax.bar(x + width / 2, sh_vals, width, label="Shared Core (Config A)", color=COLORS["shared_core"], edgecolor="#7f2b16")

    for bars in (b1, b2):
        for bar in bars:
            h = bar.get_height()
            ax.text(bar.get_x() + bar.get_width() / 2, h + max(sh_vals) * 0.015, f"{h:.2f} ms", ha="center", va="bottom", fontsize=9, fontweight="bold")

    # Ratio callouts
    for i, (s, sh) in enumerate(zip(sep_vals, sh_vals)):
        ratio = sh / s if s > 0 else 0
        ax.text(x[i], max(s, sh) + max(sh_vals) * 0.09, f"{ratio:.1f}× higher", ha="center", va="bottom",
                fontsize=9, color="#9B2226", fontweight="bold")

    ax.set_xticks(x)
    ax.set_xticklabels([lbl for _, lbl in metrics], fontsize=10.5, fontweight="bold")
    ax.set_ylabel("Per-Iteration Wall Latency (ms)")
    ax.set_ylim(0, max(sh_vals) * 1.24)
    ax.set_title("Graph 3: Tail Latency Comparison (p50, p95, p99)")
    ax.legend(loc="upper left", frameon=True)
    fig.tight_layout()
    fig.savefig(GRAPHS / "3_tail_latency_comparison.png")
    plt.close(fig)


def plot_4_cache_and_csw(summary):
    """Graph 4: Cache pressure (LLC misses on Linux; hardware CPI & memory-stall CPU time on macOS) + Context switches."""
    modes = [m for m in ["single_worker", "separate_cores", "shared_core"] if m in summary.index]
    x = np.arange(len(modes))
    labels = [SHORT_LABELS[m] for m in modes]
    colors = [COLORS[m] for m in modes]

    has_llc = all(summary.loc[m, "llc_misses"] >= 0 for m in modes)

    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(12, 5.0))

    if has_llc:
        vals = [
            summary.loc[m, "llc_misses"] / (summary.loc[m, "num_measured_workers"] * summary.loc[m, "measured_iters_per_worker"])
            for m in modes
        ]
        ylabel = "LLC Cache Misses / Iteration"
        title1 = "Last-Level Cache (LLC) Misses per Iteration"
        fmt = lambda v: f"{v/1e3:.1f}k"
    else:
        # On Apple Silicon without root, kpc LLC counters are kernel-gated;
        # hardware PMU CPI (ri_cycles / ri_instructions) from identical instructions directly captures cache-miss stall inflation!
        vals = [summary.loc[m, "cpi"] for m in modes]
        ylabel = "Hardware CPI (Cycles / Instruction)"
        title1 = "Memory-Stall Inflation via Hardware PMU CPI\n(Same Instructions/Iter; Higher CPI = More Cache/DRAM Stalls)"
        fmt = lambda v: f"{v:.2f}"

    bars1 = ax1.bar(x, vals, width=0.55, color=colors, edgecolor="#222222", linewidth=0.8)
    for bar, v in zip(bars1, vals):
        ax1.text(bar.get_x() + bar.get_width() / 2, v + max(vals) * 0.02, fmt(v), ha="center", va="bottom", fontsize=9.5, fontweight="bold")
    ax1.set_xticks(x)
    ax1.set_xticklabels(labels, fontsize=9.5, fontweight="bold")
    ax1.set_ylabel(ylabel)
    ax1.set_ylim(0, max(vals) * 1.2)
    ax1.set_title(title1)

    # Right panel: Involuntary context switches (per thread and total process)
    nivcsw_total = [summary.loc[m, "nivcsw"] for m in modes]
    total_threads = [summary.loc[m, "num_measured_workers"] + summary.loc[m, "num_corunners"] for m in modes]
    nivcsw_per_thread = [tot / nt for tot, nt in zip(nivcsw_total, total_threads)]

    bars2 = ax2.bar(x, nivcsw_total, width=0.55, color=colors, edgecolor="#222222", linewidth=0.8)
    for bar, tot, pt in zip(bars2, nivcsw_total, nivcsw_per_thread):
        ax2.text(
            bar.get_x() + bar.get_width() / 2,
            tot + max(nivcsw_total) * 0.02,
            f"{int(tot)}\n({pt:.1f}/thr)",
            ha="center",
            va="bottom",
            fontsize=9,
            fontweight="bold",
        )
    ax2.set_xticks(x)
    ax2.set_xticklabels(labels, fontsize=9.5, fontweight="bold")
    ax2.set_ylabel("Involuntary Context Switches (Preemptions)")
    ax2.set_ylim(0, max(nivcsw_total) * 1.25 + 1)
    ax2.set_title("OS Involuntary Preemptions (getrusage ru_nivcsw)")

    fig.suptitle("Graph 4: Cache-Stall Pressure (Hardware PMU) & OS Context Switches", fontsize=13, fontweight="bold", y=0.99)
    fig.tight_layout(rect=[0, 0, 1, 0.94])
    fig.savefig(GRAPHS / "4_cache_and_context_switches.png")
    plt.close(fig)


def plot_5_throughput(summary):
    """Graph 5: Total throughput comparison (iterations per second for the 2 measured workers)."""
    modes = ["separate_cores", "shared_core"]
    vals = [summary.loc[m, "throughput_ips"] for m in modes]
    labels = ["Separate Cores\n(Config B)", "Shared Core\n(Config A)"]
    colors = [COLORS[m] for m in modes]

    fig, ax = plt.subplots(figsize=(8.2, 4.8))
    bars = ax.bar([0, 1], vals, width=0.48, color=colors, edgecolor="#222222", linewidth=0.8)
    for bar, v in zip(bars, vals):
        ax.text(bar.get_x() + bar.get_width() / 2, v + max(vals) * 0.02, f"{v:.1f} it/s", ha="center", va="bottom", fontsize=10.5, fontweight="bold")

    speedup = vals[0] / vals[1] if vals[1] > 0 else 0
    ax.annotate(
        f"Separate cores achieve\n{speedup:.2f}× higher throughput",
        xy=(0, vals[0] * 0.85),
        xytext=(0.55, vals[0] * 0.82),
        fontsize=10,
        fontweight="bold",
        color="#1D3557",
        bbox=dict(boxstyle="round,pad=0.35", facecolor="#F1FAEE", edgecolor="#457B9D"),
        arrowprops=dict(arrowstyle="->", color="#457B9D", lw=1.5),
    )

    ax.set_xticks([0, 1])
    ax.set_xticklabels(labels, fontsize=10.5, fontweight="bold")
    ax.set_ylabel("Measured Throughput (Iterations / Second)")
    ax.set_ylim(0, max(vals) * 1.18)
    ax.set_title("Graph 5: Total Measured Throughput Comparison")
    fig.tight_layout()
    fig.savefig(GRAPHS / "5_throughput_comparison.png")
    plt.close(fig)


def plot_6_root_cause_decomposition(summary, dfs):
    """Graph 6: Ablation study decomposing Wall Latency into Active CPU Time vs OS Preemption Wait,
    isolating L2/DRAM contention, OS time-sharing, co-runner cache eviction, and P/E-core heterogeneity."""
    order = [m for m in [
        "single_worker",
        "separate_cores",
        "shared_core_alu",
        "shared_core",
        "ecore_separate",
        "ecore_shared",
    ] if m in summary.index]

    x = np.arange(len(order))
    cpu_means = [summary.loc[m, "cpu_mean_ms"] for m in order]
    wait_means = [summary.loc[m, "wait_mean_ms"] for m in order]
    wall_stds = [summary.loc[m, "wall_std_ms"] for m in order]
    wall_cvs = [summary.loc[m, "wall_cv"] for m in order]
    pcore_pcts = [summary.loc[m, "p_core_pct"] for m in order]

    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(15.5, 5.8), gridspec_kw={"width_ratios": [1.15, 1]})

    # Left: Stacked bar of mean wall latency = Active CPU time + OS Runqueue Wait time
    b_cpu = ax1.bar(x, cpu_means, width=0.56, label="Active In-Core CPU Time (L1/L2/DRAM stalls + core speed)", color="#264653")
    b_wait = ax1.bar(x, wait_means, bottom=cpu_means, width=0.56, label="OS Scheduler Runqueue Wait (Preemption stalls)", color="#E76F51")

    totals = [c + w for c, w in zip(cpu_means, wait_means)]
    for i, (c, w, tot, p) in enumerate(zip(cpu_means, wait_means, totals, pcore_pcts)):
        ax1.text(i, tot + max(totals) * 0.02, f"{tot:.2f} ms\n(P: {p:.0f}%)", ha="center", va="bottom", fontsize=8.3, fontweight="bold")
        if w > max(totals) * 0.06:
            ax1.text(i, c + w / 2, f"+{w:.2f}", ha="center", va="center", color="white", fontsize=8, fontweight="bold")

    ax1.set_xticks(x)
    ax1.set_xticklabels([SHORT_LABELS[m] for m in order], fontsize=8.5, fontweight="bold", rotation=18, ha="right")
    ax1.set_ylabel("Mean Per-Iteration Latency (ms)")
    ax1.set_ylim(0, max(totals) * 1.25)
    ax1.set_title("Mean Latency Decomposition: Active CPU vs. OS Wait")
    ax1.legend(loc="upper left", fontsize=8.5, frameon=True)

    # Right: Jitter magnitude (CV and p99-p50 tail spread) across all 6 regimes
    tail_spread = [summary.loc[m, "wall_p99_ms"] - summary.loc[m, "wall_p50_ms"] for m in order]
    bars = ax2.bar(x, wall_cvs, width=0.54, color=[COLORS[m] for m in order], edgecolor="#222222", linewidth=0.8)
    for bar, cv, sp in zip(bars, wall_cvs, tail_spread):
        ax2.text(
            bar.get_x() + bar.get_width() / 2,
            cv + max(wall_cvs) * 0.02,
            f"CV={cv:.2f}\nΔp99={sp:.1f}ms",
            ha="center",
            va="bottom",
            fontsize=8.2,
            fontweight="bold",
        )
    ax2.set_xticks(x)
    ax2.set_xticklabels([SHORT_LABELS[m] for m in order], fontsize=8.5, fontweight="bold", rotation=18, ha="right")
    ax2.set_ylabel("Coefficient of Variation (σ / μ)")
    ax2.set_ylim(0, max(wall_cvs) * 1.28)
    ax2.set_title("Execution-Time Jitter (CV & p99−p50 Spread)")

    fig.suptitle("Graph 6: Root-Cause Decomposition of Jitter Across Controlled Regimes", fontsize=13, fontweight="bold", y=0.99)
    fig.tight_layout(rect=[0, 0, 1, 0.94])
    fig.savefig(GRAPHS / "6_jitter_root_cause_decomposition.png")
    plt.close(fig)


def print_report(summary):
    cols = [
        "total_wall_ms", "worker0_ms", "worker1_ms", "throughput_ips",
        "wall_mean_ms", "wall_p50_ms", "wall_p95_ms", "wall_p99_ms", "wall_std_ms", "wall_cv",
        "cpu_mean_ms", "cpu_p50_ms", "cpu_p99_ms", "wait_mean_ms", "wait_p95_ms",
        "cpi", "p_core_pct", "nivcsw", "nvcsw",
    ]
    present = [c for c in cols if c in summary.columns]
    pd.set_option("display.max_columns", 30)
    pd.set_option("display.width", 220)
    print("\n=== EXPERIMENT SUMMARY TABLE ===")
    print(summary[present].round(3).to_string())


def main():
    summary, dfs = load_data()
    print_report(summary)
    plot_1_latency_distributions(summary, dfs)
    plot_2_latency_over_time(summary, dfs)
    plot_3_tail_latency(summary)
    plot_4_cache_and_csw(summary)
    plot_5_throughput(summary)
    plot_6_root_cause_decomposition(summary, dfs)
    print("\nSaved 6 graphs to:", GRAPHS)


if __name__ == "__main__":
    main()
