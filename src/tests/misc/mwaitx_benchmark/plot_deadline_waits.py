# /// script
# requires-python = ">=3.12"
# dependencies = ["numpy", "matplotlib"]
# ///
"""Plots the waits that mwaitx_benchmark's long run saved (deadline_waits.csv) into two PNG files
beside it:
- lateness_distribution.png: for each way of waiting, the share of waits that woke at least a given
  time past their deadline, so the rare late wakes show as the tail on the right;
- worst_per_second.png: the latest wake in each second of the run (each second used one way of
  waiting), one panel per way, to show whether the late wakes come at random or at regular moments.

    uv run src/tests/misc/mwaitx_benchmark/plot_deadline_waits.py <the run's folder>
"""

import argparse
import pathlib

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
import numpy as np  # noqa: E402

# The mode's name in the CSV, its label, its colour (the first three slots of a palette whose
# three colours stay apart for colour-blind readers too).
SERIES = [
    ("spin", "Spin", "#257de0"),
    ("mwaitx C0", "MWAITX alone", "#f47230"),
    ("mwaitx early", "MWAITX, then spin the last microsecond", "#00b894"),
]
TEXT_PRIMARY = "#191919"
TEXT_SECONDARY = "#666666"
GRID_COLOUR = "#e8e8e8"
SURFACE_COLOUR = "#ffffff"
NANOSECOND_TICKS = [10, 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000]


def read_waits(csv_path):
    mode_names = np.loadtxt(csv_path, delimiter=",", skiprows=1, usecols=0, dtype=str)
    values = np.loadtxt(csv_path, delimiter=",", skiprows=1, usecols=(1, 2, 3))
    return mode_names, values[:, 0], values[:, 1]


def style_axes(axes):
    axes.set_facecolor(SURFACE_COLOUR)
    for side in ("top", "right"):
        axes.spines[side].set_visible(False)
    for side in ("left", "bottom"):
        axes.spines[side].set_color(TEXT_SECONDARY)
        axes.spines[side].set_linewidth(0.8)
    axes.tick_params(colors=TEXT_SECONDARY, labelsize=9)
    axes.grid(True, which="major", color=GRID_COLOUR, linewidth=0.8)
    axes.set_axisbelow(True)


def set_nanosecond_ticks(axis, lowest, highest):
    ticks = [tick for tick in NANOSECOND_TICKS if lowest <= tick <= highest]
    axis.set_ticks(ticks)
    axis.set_ticklabels([f"{tick:,}" for tick in ticks])
    axis.set_minor_locator(matplotlib.ticker.NullLocator())


def add_title(figure, title, subtitle):
    figure.text(0.07, 0.95, title, fontsize=13, color=TEXT_PRIMARY, weight="bold", ha="left")
    figure.text(0.07, 0.91, subtitle, fontsize=9.5, color=TEXT_SECONDARY, ha="left")


def plot_lateness_distribution(mode_names, lateness_nanoseconds, output_path):
    figure, axes = plt.subplots(figsize=(10, 5.8), dpi=150)
    figure.patch.set_facecolor(SURFACE_COLOUR)
    figure.subplots_adjust(top=0.80, left=0.13, right=0.97, bottom=0.11)
    style_axes(axes)
    smallest_share = 1.0
    for mode_name, label, colour in SERIES:
        lateness = lateness_nanoseconds[mode_names == mode_name]
        if lateness.size == 0:
            continue
        distinct_values, counts = np.unique(lateness, return_counts=True)
        waits_below = np.concatenate(([0], np.cumsum(counts)[:-1]))
        share_at_least = (lateness.size - waits_below) / lateness.size
        smallest_share = min(smallest_share, share_at_least[-1])
        axes.step(distinct_values, share_at_least, where="post", color=colour, linewidth=2,
                  label=f"{label} ({lateness.size:,} waits)")
    axes.set_xscale("log")
    axes.set_yscale("log")
    set_nanosecond_ticks(axes.xaxis, lateness_nanoseconds.min(), lateness_nanoseconds.max() * 1.5)
    share_ticks = [10.0**-power for power in range(0, 8) if 10.0**-power >= smallest_share / 2]
    axes.set_yticks(share_ticks)
    axes.set_yticklabels(["all" if share == 1 else f"1 in {round(1 / share):,}" for share in share_ticks])
    axes.yaxis.set_minor_locator(matplotlib.ticker.NullLocator())
    axes.set_xlabel("Woke at least this late past the deadline (ns)", color=TEXT_SECONDARY, fontsize=10)
    axes.set_ylabel("Share of waits", color=TEXT_SECONDARY, fontsize=10)
    add_title(figure, "How late each way of waiting wakes",
              "Lines further right wake later; the right-hand tail is the rare late wakes.")
    legend = figure.legend(loc="upper left", bbox_to_anchor=(0.065, 0.895), ncol=3, frameon=False, fontsize=9)
    for text in legend.get_texts():
        text.set_color(TEXT_PRIMARY)
    figure.savefig(output_path, facecolor=SURFACE_COLOUR)
    plt.close(figure)


def plot_worst_per_second(mode_names, elapsed_seconds, lateness_nanoseconds, output_path):
    # The run switches its way of waiting every second, so each stretch of one mode is one second.
    stretch_starts = np.flatnonzero(np.concatenate(([True], mode_names[1:] != mode_names[:-1])))
    stretch_ends = np.concatenate((stretch_starts[1:], [mode_names.size]))
    figure, all_axes = plt.subplots(len(SERIES), 1, figsize=(10, 7.5), dpi=150, sharex=True, sharey=True)
    figure.patch.set_facecolor(SURFACE_COLOUR)
    figure.subplots_adjust(top=0.86, left=0.12, right=0.97, bottom=0.08, hspace=0.35)
    worst_overall = lateness_nanoseconds.max()
    for axes, (mode_name, label, colour) in zip(all_axes, SERIES):
        style_axes(axes)
        stretch_times = []
        stretch_worst = []
        for start, end in zip(stretch_starts, stretch_ends):
            if mode_names[start] != mode_name:
                continue
            stretch_times.append(elapsed_seconds[start:end].mean())
            stretch_worst.append(lateness_nanoseconds[start:end].max())
        axes.scatter(stretch_times, stretch_worst, s=14, color=colour, zorder=3)
        axes.set_title(label, loc="left", fontsize=10, color=TEXT_PRIMARY)
        axes.set_yscale("log")
        set_nanosecond_ticks(axes.yaxis, 10, worst_overall * 1.5)
    all_axes[len(SERIES) // 2].set_ylabel("Latest wake in that second (ns past the deadline)",
                                          color=TEXT_SECONDARY, fontsize=10)
    all_axes[-1].set_xlabel("Time into the run (s)", color=TEXT_SECONDARY, fontsize=10)
    add_title(figure, "The latest wake in each second",
              "Each dot is one second of the run; the run switched its way of waiting every second.")
    figure.savefig(output_path, facecolor=SURFACE_COLOUR)
    plt.close(figure)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("run_folder", type=pathlib.Path, help="folder holding deadline_waits.csv")
    arguments = parser.parse_args()
    mode_names, elapsed_seconds, lateness_nanoseconds = read_waits(arguments.run_folder / "deadline_waits.csv")
    plot_lateness_distribution(mode_names, lateness_nanoseconds,
                               arguments.run_folder / "lateness_distribution.png")
    plot_worst_per_second(mode_names, elapsed_seconds, lateness_nanoseconds,
                          arguments.run_folder / "worst_per_second.png")
    print(f"wrote {arguments.run_folder / 'lateness_distribution.png'} and "
          f"{arguments.run_folder / 'worst_per_second.png'}")


if __name__ == "__main__":
    main()
