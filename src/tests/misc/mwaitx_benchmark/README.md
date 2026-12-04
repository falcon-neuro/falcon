# MWAITX benchmark

Measures how fast a core wakes, and how much power it draws while it waits, when it waits in one of three ways:
- **spin**: a loop that keeps checking;
- **spin with PAUSE**: the same loop with a short pause instruction in it;
- **MWAITX**: AMD's hardware wait, usable outside the kernel. The core rests until a watched cache line is written, or until its own timer runs out.

It waits for two kinds of thing: **another core's write** (like a trigger arriving through a ring) and **a known time** (like the end of a pulse). What the results mean for Falcon is in **Hardware wait** in `docs/ongoing_work/beyond_prototype.md`.

## Files

- `mwaitx_benchmark.cpp`: the benchmark, a program of its own, outside Falcon's build.
- `plot_deadline_waits.py`: plots the waits that a long run saved.
- `results/`: runs kept for reference, each in a folder named after its date.

## How to run it

From the repository's root, with no pipeline running:

```
g++ -std=c++23 -O2 -pthread src/tests/misc/mwaitx_benchmark/mwaitx_benchmark.cpp -o build/mwaitx_benchmark
sudo ./build/mwaitx_benchmark
```

It takes about 2 minutes and prints six tables: waking on a write and waking at a known time, each with short waits (200 µs), with long waits (1 ms to 1 s), and with the other cores busy.
- Root is needed only to read the CPU's energy counter, for the watts.
- The waiting core is 2 and the writing core 3, both isolated; `--waiter-core` and `--writer-core` choose others.
- The last two tables keep every core that isn't isolated busy for about 25 s, so the desktop stalls meanwhile.
- `--early-ns` sets how long before a known time MWAITX hands over to a spin (default 1000).
- `--long-waits-only` prints only the long waits for another core's write (1 ms to 1 s), in about 15 s.
- `--core-power` (needs `sudo`) prints only the waiting core's own power, from its energy counter, while it sleeps, waits in MWAITX and spins, 5 s each, and the lowest clock level the core is allowed.

**The long run** repeats only the wait for a known time with the other cores busy, for as many seconds as asked, switching between spin, MWAITX alone and MWAITX-then-spin every second. It saves every wait to `deadline_waits.csv` (about 45 MB for 5 minutes, not kept in git), and the kernel's interrupt counts before and after:

```
./build/mwaitx_benchmark --long-run-seconds 300 --save-dir <folder>
uv run src/tests/misc/mwaitx_benchmark/plot_deadline_waits.py <folder>
```

## Results

Measured on 2 December 2026 on a 9950X3D, cores 0 to 7 isolated. What they mean is in **Hardware wait** in `docs/ongoing_work/beyond_prototype.md`.
- `results/2026-12-02_all_tables/`: the six tables, run with `sudo`.
- `results/2026-12-02_busy_deadline_5min/`: a 5-minute long run, without `sudo` (no watts), with its two plots and the interrupt counts.
- `results/2026-12-02_clock_pinned/`: the long waits with the waiting and writing cores' lowest clock raised to their highest, and the waiting core's power with and without that.
