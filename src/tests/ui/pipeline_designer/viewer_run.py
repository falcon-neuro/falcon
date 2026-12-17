"""What the tests of the viewer run: a designer whose compiled pipeline is stand_in_pipeline.py,
which shares samples that the tests know."""
import itertools
import json
import os
import shutil
import tempfile
import time
from collections import Counter
from contextlib import contextmanager
from pathlib import Path

from designer_driver import Designer

SECONDS_FOR_A_CHANGE = 15
STAND_IN = Path(__file__).resolve().parent / "stand_in_pipeline.py"
RATE = 10000
LABEL_WIDTH = 48  # the channels' numbers, left of the rows

folder_numbers = itertools.count()


def samples(name="signal", channels=2, rate=RATE, ring_records=RATE, **more):
    return {"name": name, "kind": "samples", "channels": channels, "rate": rate,
            "ring_records": ring_records, **more}


def events(name="spikes", channels=2, ring_records=1024, **more):
    return {"name": name, "kind": "events", "channels": channels, "ring_records": ring_records,
            **more}


def new_folder():
    return f"viewer_test_{os.getpid()}_{next(folder_numbers)}"


def text_of(path):
    return path.read_text() if path.exists() else ""


class StandInRun:
    """A designer whose pipeline counts as compiled and is the stand-in."""

    def __init__(self, designer, directory):
        self.designer = designer
        self.directory = directory

    def emit_to(self, sample_count):
        """Has the pipeline share its samples up to this many."""
        written = self.directory / "emit_to.txt.new"
        written.write_text(str(sample_count))
        os.replace(written, self.directory / "emit_to.txt")

    def emit_unseen(self, sample_count):
        """Has the pipeline share its samples up to this many while no frame is drawn."""
        self.emit_to(sample_count)
        end = time.monotonic() + SECONDS_FOR_A_CHANGE
        while text_of(self.directory / "emitted.txt") != str(sample_count):
            assert time.monotonic() < end, f"the pipeline never shared {sample_count} samples"
            time.sleep(0.005)

    def viewer(self):
        self.designer.frames(1)
        return self.designer.state()["viewer"]

    def connection(self, name):
        for connection in self.viewer()["connections"]:
            if connection["name"] == name:
                return connection
        raise AssertionError(f"the viewer shows no {name}")

    def wait_until(self, is_reached, what):
        end = time.monotonic() + SECONDS_FOR_A_CHANGE
        while time.monotonic() < end:
            self.designer.frames(1)
            if is_reached():
                return
            time.sleep(0.005)
        viewer = self.viewer()
        if viewer is not None and viewer["channel_panel"] is not None:
            # Hundreds of numbers, over which nobody would find the rest.
            del viewer["channel_panel"]["hertz"], viewer["channel_panel"]["power"]
        raise AssertionError(f"never reached: {what}; the viewer: {viewer}, the log: "
                             f"{self.designer.state()['run']['lines']}")

    def start(self):
        """Starts the run, which shares nothing before emit_to()."""
        (self.directory / "emit_to.txt").write_text("0")
        self.designer.click("top_bar/run")
        self.wait_until(lambda: self.designer.state()["run"]["state"] == "running", "a run")

    def stop(self):
        self.designer.click("top_bar/run")
        self.wait_until(lambda: self.designer.state()["run"]["state"] == "none", "its end")

    def switch(self):
        """From the designer to the viewer or back."""
        self.designer.click("top_bar/viewer_switch")

    def wait_for_sample(self, sample, name="signal"):
        self.wait_until(lambda: any(connection["name"] == name
                                    and connection["last_sample"] == sample
                                    for connection in self.viewer()["connections"]),
                        f"sample {sample} of {name}")

    def show(self, sample_count):
        """Shares samples up to this many and waits until the viewer has them."""
        self.emit_to(sample_count)
        self.wait_for_sample(sample_count - 1)

    def set_slider(self, name, across):
        self.designer.click(f"viewer/{name}", across=across)
        # Away from the slider, whose tooltip would lie over the rows.
        self.designer.move_to((1.0, 999.0))
        self.designer.frames(3)


@contextmanager
def stand_in_run(*connections, home=None, folder=None):
    """The folder has a name of its own, since the runs of all tests share /dev/shm/falcon. Only a
    test that starts the same pipeline again gives it."""
    folder = folder or new_folder()
    own_home = tempfile.mkdtemp(prefix="falcon_ui_test_home_") if home is None else home
    directory = Path(own_home) / "falcon" / folder
    try:
        if not (directory / "pipeline").exists():
            with Designer(home=own_home, pipeline_folder=folder) as designer:
                generator = designer.add_processor("SignalGenerator", core=0)
                capture = designer.add_processor("Capture", core=1)
                designer.connect((generator, "output"), (capture, "inputs"))
                # It is written beside the thread of the UI.
                end = time.monotonic() + SECONDS_FOR_A_CHANGE
                while ".inputs = {" not in text_of(directory / "pipeline.cpp"):
                    assert time.monotonic() < end, "the pipeline was never written"
                    designer.frames(1)
            shutil.copy(directory / "pipeline.cpp", directory / ".last_compiled_pipeline.cpp")
            shutil.copy(STAND_IN, directory / "pipeline")
            (directory / "pipeline").chmod(0o755)
        (directory / "capture.json").write_text(json.dumps(connections))
        with Designer(home=own_home, pipeline_folder=folder) as designer:
            assert designer.state()["bar"] == "Compiled"
            yield StandInRun(designer, directory)
            assert "shader" not in designer.error_output(), designer.error_output()
    finally:
        # A stand-in that was killed leaves its block.
        shutil.rmtree(Path("/dev/shm/falcon") / folder, ignore_errors=True)
        if home is None:
            shutil.rmtree(own_home, ignore_errors=True)


class RowsPicture:
    """What is drawn in the rows of one connection: for each column of pixels, which pixels from
    its top down aren't the rows' ground."""

    def __init__(self, run, name):
        rows = run.designer.target(f"viewer/rows/{name}")
        width, _, pixels = run.designer.pixels()
        left, right = round(rows.left) + LABEL_WIDTH, round(rows.right)
        self.top, bottom = round(rows.top), round(rows.bottom)

        def pixel(across, down):
            start = (down * width + across) * 3
            return pixels[start:start + 3]

        ground = Counter(pixel(across, self.top + 1)
                         for across in range(left, right)).most_common(1)[0][0]
        self.columns = [[down - self.top for down in range(self.top, bottom)
                         if pixel(across, down) != ground] for across in range(left, right)]

    def tall_columns(self, lowest_share):
        """Where the drawing is at least this share of the tallest column's height."""
        tallest = max(len(column) for column in self.columns)
        return [across for across, column in enumerate(self.columns)
                if len(column) >= lowest_share * tallest]
