#!/usr/bin/env python3
"""Runs the tests of the pipeline designer, each against a Falcon of its own whose window isn't
shown (see designer_driver.py). Falcon has to be built first: sh scripts/make.sh.

usage: python3 src/tests/ui/pipeline_designer/run.py [--workers=N] [part of a test's name ...]

Without a name every test runs. A test is a function named test_... in a file named test_... in
this folder. The tests run at once, one worker for each CPU the machine has online, the isolated
ones too, unless --workers says how many; --workers=1 runs them one after the other in this
process. Their lines come in the tests' order whatever order they end in. The exit code is 0 when
no test failed that wasn't expected to.

The isolated CPUs are those an experiment runs on: no test should run while one does.
"""
import concurrent.futures
import importlib
import multiprocessing
import os
import sys
import time
import traceback
from pathlib import Path

FOLDER = Path(__file__).resolve().parent
sys.path.insert(0, str(FOLDER))
import designer_driver  # noqa: E402  (after the path it is found on)

FAILURE_PICTURES = designer_driver.REPOSITORY / "build" / "ui_test_failures"


def online_cpus():
    """Every CPU the machine has online, as Linux lists them, e.g. "0-15" or "0-3,8-11"."""
    cpus = []
    for cpu_range in Path("/sys/devices/system/cpu/online").read_text().strip().split(","):
        bounds = [int(bound) for bound in cpu_range.split("-")]
        cpus += range(bounds[0], bounds[-1] + 1)
    return cpus


def tests_to_run(name_parts):
    """The full names of the tests asked for, e.g. test_compile.test_panel_goes_when_..."""
    names = []
    for path in sorted(FOLDER.glob("test_*.py")):
        module = importlib.import_module(path.stem)
        for name, test in list(vars(module).items()):
            full_name = f"{path.stem}.{name}"
            is_wanted = not name_parts or any(part in full_name for part in name_parts)
            if name.startswith("test_") and callable(test) and is_wanted:
                names.append(full_name)
    return names


def run_test(full_name):
    """Runs one test and says how it went: its name, its seconds, its error or None, and why it
    is expected to fail or None."""
    module_name, test_name = full_name.split(".")
    test = getattr(importlib.import_module(module_name), test_name)
    designer_driver.PICTURE_ON_FAILURE = FAILURE_PICTURES / f"{full_name}.png"
    start = time.monotonic()
    try:
        test()
        error = None
    except Exception:  # a test may fail in any way, and the others still run
        error = traceback.format_exc()
    return full_name, time.monotonic() - start, error, getattr(test, "known_failure_reason", None)


def pin_worker_to_a_cpu(free_cpus):
    """Linux puts no process on an isolated CPU by itself, so each worker takes one CPU of its own
    for good, and the Falcon and the compiler it starts stay there too."""
    os.sched_setaffinity(0, {free_cpus.get()})


def report(result, counts):
    full_name, seconds, error, known_failure_reason = result
    if error is None and known_failure_reason is None:
        counts["passed"] += 1
        print(f"PASS           {full_name} ({seconds:.1f} s)", flush=True)
    elif error is None:
        counts["no longer failing"] += 1
        print(f"NO LONGER FAILS {full_name}: marked as a known failure ({known_failure_reason})",
              flush=True)
    elif known_failure_reason is not None:
        counts["known failures"] += 1
        print(f"KNOWN FAILURE  {full_name}: {known_failure_reason}", flush=True)
    else:
        counts["failed"] += 1
        print(f"FAIL           {full_name} ({seconds:.1f} s)", flush=True)
        print("    " + error.rstrip().replace("\n", "\n    "), flush=True)


def main():
    name_parts = []
    worker_count = None
    for argument in sys.argv[1:]:
        if argument.startswith("--workers="):
            worker_count = int(argument.removeprefix("--workers="))
        elif argument.startswith("-"):
            sys.exit(__doc__)
        else:
            name_parts.append(argument)
    cpus = online_cpus()
    worker_count = len(cpus) if worker_count is None else worker_count
    if not 1 <= worker_count <= len(cpus):
        sys.exit(f"--workers takes 1 to {len(cpus)}, one worker for each CPU at most")
    FAILURE_PICTURES.mkdir(parents=True, exist_ok=True)
    counts = {"passed": 0, "failed": 0, "known failures": 0, "no longer failing": 0}
    names = tests_to_run(name_parts)
    start = time.monotonic()
    if worker_count == 1:
        for full_name in names:
            report(run_test(full_name), counts)
    else:
        free_cpus = multiprocessing.Queue()
        for cpu in cpus[:worker_count]:
            free_cpus.put(cpu)
        with concurrent.futures.ProcessPoolExecutor(
                max_workers=worker_count, initializer=pin_worker_to_a_cpu,
                initargs=(free_cpus,)) as pool:
            for result in pool.map(run_test, names):
                report(result, counts)
    print(", ".join(f"{count} {what}" for what, count in counts.items())
          + f", in {time.monotonic() - start:.1f} s with {worker_count} workers")
    sys.exit(1 if counts["failed"] or counts["no longer failing"] else 0)


if __name__ == "__main__":
    main()
