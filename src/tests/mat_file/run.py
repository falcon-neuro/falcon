# /// script
# requires-python = ">=3.12"
# dependencies = ["h5py", "numpy"]
# ///
"""Checks the .mat files that Falcon writes (src/core/mat_file.cpp): mat_file_test.cpp in this
folder writes them, and h5py, which shares no code of Falcon's, reads them.

    uv run src/tests/mat_file/run.py

Build first (sh scripts/make.sh). The files stay in build/mat_file_test_files/, e.g. to open
finished.mat in MATLAB, which this test can't do. The exit code is 0 when no test failed.
"""

import pathlib
import shutil
import signal
import subprocess
import sys

import h5py
import numpy as np

REPOSITORY = pathlib.Path(__file__).resolve().parents[3]
TEST_PROGRAM = REPOSITORY / "build" / "mat_file_test"
FILES = REPOSITORY / "build" / "mat_file_test_files"
SECONDS_FOR_A_FILE = 60

# What mat_file_test.cpp writes.
CHANNELS = 3
SIGNAL_ROWS = 2500
FIRST_SAMPLE_NUMBER = 2**53 + 1

# MATLAB's class for each type of the limits_ variables, and NumPy's.
LIMIT_TYPES = {
    "uint8": np.uint8,
    "uint16": np.uint16,
    "uint32": np.uint32,
    "uint64": np.uint64,
    "int8": np.int8,
    "int16": np.int16,
    "int32": np.int32,
    "int64": np.int64,
    "single": np.float32,
    "double": np.float64,
}


def write_file(which_file: str) -> tuple[pathlib.Path, subprocess.CompletedProcess]:
    path = FILES / f"{which_file}.mat"
    return path, subprocess.run(
        [TEST_PROGRAM, which_file, path],
        capture_output=True,
        text=True,
        timeout=SECONDS_FOR_A_FILE,
        check=False,
    )


def expected_signal(row_count: int) -> np.ndarray:
    values = np.arange(row_count * CHANNELS, dtype=np.float32) + np.float32(0.5)
    return values.reshape(row_count, CHANNELS)


def check_variable(file: h5py.File, name: str, matlab_class: str, expected: np.ndarray) -> None:
    """expected is as MATLAB shows the variable, rows × columns, which HDF5 holds the other way."""
    variable = file[name]
    assert variable.attrs["MATLAB_class"] == matlab_class.encode(), f"{name}'s class"
    values = variable[()].T
    assert values.dtype == expected.dtype, f"{name} is {values.dtype}"
    assert values.shape == expected.shape, f"{name} is {values.shape}"
    assert np.array_equal(values, expected), f"{name}'s values"


def test_a_finished_file() -> None:
    path, result = write_file("finished")
    assert result.returncode == 0, result.stderr
    header = path.read_bytes()[:512]
    assert header.startswith(b"MATLAB 7.3 MAT-file, "), header
    assert header[116:128] == bytes(8) + b"\x00\x02IM", header
    with h5py.File(path) as file:
        check_variable(file, "signal", "single", expected_signal(SIGNAL_ROWS))
        check_variable(file, "signal_rate", "double", np.array([[30000.0]]))
        sample_numbers = np.arange(SIGNAL_ROWS, dtype=np.uint64) + np.uint64(FIRST_SAMPLE_NUMBER)
        check_variable(file, "signal_sample_numbers", "uint64", sample_numbers[:, None])
        is_spiking = np.arange(SIGNAL_ROWS)[:, None] % CHANNELS == np.arange(CHANNELS)
        check_variable(file, "spikes_channels", "logical", is_spiking.astype(np.uint8))
        assert file["spikes_channels"].attrs["MATLAB_int_decode"] == 1
        for matlab_class, numpy_type in LIMIT_TYPES.items():
            is_integer = np.issubdtype(numpy_type, np.integer)
            limits = np.iinfo(numpy_type) if is_integer else np.finfo(numpy_type)
            expected = np.array([[limits.min], [limits.max]], dtype=numpy_type)
            check_variable(file, f"limits_{matlab_class}", matlab_class, expected)


def test_a_variable_without_rows() -> None:
    with h5py.File(FILES / "finished.mat") as file:
        assert file["no_events"].attrs["MATLAB_class"] == b"logical"
        assert file["no_events"].attrs["MATLAB_empty"] == 1
        assert file["no_events"][()].tolist() == [0, CHANNELS]


def test_an_existing_file_is_refused() -> None:
    path = FILES / "finished.mat"
    content = path.read_bytes()
    _, result = write_file("finished")
    assert result.returncode == 1, result.returncode
    assert "File exists" in result.stderr, result.stderr
    assert path.read_bytes() == content, "the file that existed was changed"


def test_a_killed_program_leaves_what_it_flushed() -> None:
    path, result = write_file("killed")
    assert result.returncode == -signal.SIGKILL, result.stderr
    with h5py.File(path) as file:
        values = file["signal"][:, :SIGNAL_ROWS].T
        assert np.array_equal(values, expected_signal(SIGNAL_ROWS)), "the flushed rows"


def test_a_refused_write_is_told() -> None:
    _, result = write_file("past_limit")
    assert result.returncode == 1, result.returncode
    assert "can't write to the variable signal" in result.stderr, result.stderr
    assert "File too large" in result.stderr, result.stderr


def main() -> None:
    if len(sys.argv) != 1:
        sys.exit(__doc__)
    if not TEST_PROGRAM.exists():
        sys.exit(f"{TEST_PROGRAM} is missing: build first, with sh scripts/make.sh")
    shutil.rmtree(FILES, ignore_errors=True)
    FILES.mkdir()
    # In this order: the second and the third look at the first one's file.
    tests = [
        test_a_finished_file,
        test_a_variable_without_rows,
        test_an_existing_file_is_refused,
        test_a_killed_program_leaves_what_it_flushed,
        test_a_refused_write_is_told,
    ]
    failed_count = 0
    for test in tests:
        try:
            test()
            print(f"PASS  {test.__name__}")
        except (AssertionError, KeyError, OSError, subprocess.TimeoutExpired) as error:
            failed_count += 1
            print(f"FAIL  {test.__name__}\n    {type(error).__name__}: {error}")
    print(f"{len(tests) - failed_count} passed, {failed_count} failed")
    sys.exit(1 if failed_count > 0 else 0)


if __name__ == "__main__":
    main()
