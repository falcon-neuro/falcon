"""The viewer: the signals and events of the run that goes on, as a Capture shares them. The run is
stand_in_pipeline.py, which shares samples this file knows, so that nothing depends on the engine."""
import itertools
import math
import tempfile
from collections import Counter
from pathlib import Path

from designer_driver import RIGHT_BUTTON, Designer
from stand_in_pipeline import (CHANNEL_DELAY, SAMPLES_PER_SPIKE, SPIKE_MICROVOLTS,
                               noise_microvolts)
from viewer_run import LABEL_WIDTH, RATE, RowsPicture, events, samples, stand_in_run

CLOSEST_TICKS = 3  # pixels; a tick is a little wider than the slope it stands over


def test_viewer_without_a_run_says_what_to_do():
    with Designer() as designer:
        assert designer.state()["viewer"] is None
        designer.click("top_bar/viewer_switch")
        viewer = designer.state()["viewer"]
        assert viewer["note"] == "Run the pipeline to see its signals here."
        assert viewer["connections"] == []
        assert not designer.has_target("panel/Trigger")
        designer.click("top_bar/viewer_switch")
        assert designer.state()["viewer"] is None
        assert designer.has_target("panel/Trigger")


def test_samples_and_events_of_a_run_show():
    with stand_in_run(samples(), events()) as run:
        run.start()
        run.switch()
        run.show(8000)
        signal, spikes = run.connection("signal"), run.connection("spikes")
        assert signal["is_sample_stream"] and signal["channels"] == 2
        assert signal["missed"] == 0 and spikes["missed"] == 0
        # Two channels, and a spike of each at the start of every stretch.
        assert spikes["ticks"] == 2 * 8000 / SAMPLES_PER_SPIKE


def test_trace_has_no_holes():
    with stand_in_run(samples(channels=1)) as run:
        run.start()
        run.switch()
        # About three columns for two samples, so that each spike's steep sides lie between columns.
        run.set_slider("view_seconds", across=0.55)
        assert 500 < run.viewer()["view_seconds"] * RATE < 1500
        run.show(RATE)
        columns = [column for column in RowsPicture(run, "signal").columns if column]
        assert len(columns) > 1000
        for column in columns:
            assert column[-1] - column[0] + 1 == len(column), "a hole inside a column"
        # The gap where the sweep is lies between two columns that don't touch.
        apart = sum(1 for column, after in itertools.pairwise(columns)
                    if column[0] > after[-1] + 1 or after[0] > column[-1] + 1)
        assert apart <= 1, f"{apart} holes between two columns"


def test_columns_drawn_bit_by_bit_are_those_drawn_at_once():
    for across in (0.76, 0.5):  # more samples than columns, and fewer
        with stand_in_run(samples(lost=[(1700, 1900), (7001, 7002)], is_noise=True)) as run:
            run.start()
            run.switch()
            run.set_slider("view_seconds", across=across)
            # Further than the view is long, so that the sweep comes round.
            view_samples = round(run.viewer()["view_seconds"] * RATE)
            shared = 1
            while shared < view_samples * 1.3 + 2000:
                shared += 1 + shared * 7 % max(view_samples // 12, 2)
                if not (1700 <= shared - 1 < 1900 or shared - 1 == 7001):
                    run.show(shared)
            bit_by_bit = RowsPicture(run, "signal").columns
            run.set_slider("view_seconds", across=0.3)
            run.set_slider("view_seconds", across=across)
            assert abs(run.viewer()["view_seconds"] * RATE - view_samples) < 1
            assert RowsPicture(run, "signal").columns == bit_by_bit


def test_tick_of_an_event_stands_over_its_spike():
    with stand_in_run(samples(channels=1), events(channels=1)) as run:
        run.start()
        run.switch()
        run.show(RATE - SAMPLES_PER_SPIKE // 2)
        spikes = RowsPicture(run, "signal").tall_columns(0.8)
        ticks = RowsPicture(run, "spikes").tall_columns(0.8)
        assert len(ticks) >= 9
        for across in spikes:
            assert min(abs(across - tick) for tick in ticks) <= CLOSEST_TICKS
        for across in ticks:
            assert min(abs(across - spike) for spike in spikes) <= CLOSEST_TICKS


def test_lost_samples_leave_an_empty_stretch():
    with stand_in_run(samples(channels=1, lost=[(3000, 5000)])) as run:
        run.start()
        run.switch()
        run.show(RATE)
        columns = RowsPicture(run, "signal").columns
        empty = [across for across, column in enumerate(columns) if not column]
        assert abs(len(empty) / len(columns) - 0.2) < 0.02
        assert abs(empty[len(empty) // 2] / len(columns) - 0.4) < 0.02


def test_many_lost_samples_leave_an_empty_stretch_too():
    with stand_in_run(samples(channels=1, ring_records=3 * RATE, lost=[(2000, 12000)])) as run:
        run.start()
        run.switch()
        run.set_slider("view_seconds", across=0.8)
        seconds = run.viewer()["view_seconds"]
        sample_count = round(seconds * RATE)
        assert sample_count > 15000
        run.show(2000)
        run.show(sample_count)
        columns = RowsPicture(run, "signal").columns
        empty = sum(1 for column in columns if not column)
        assert abs(empty / len(columns) - 10000 / sample_count) < 0.02


def test_other_lengths_of_time_show_at_once_what_came_before():
    with stand_in_run(samples(channels=1)) as run:
        run.start()
        run.switch()
        for sample_count in range(5000, 35000, 5000):
            run.show(sample_count)
        for across in (0.02, 0.4, 0.85, 0.6):
            seconds_before = run.viewer()["view_seconds"]
            run.set_slider("view_seconds", across=across)
            seconds = run.viewer()["view_seconds"]
            assert seconds != seconds_before
            assert run.connection("signal")["last_sample"] == 29999
            columns = RowsPicture(run, "signal").columns
            drawn = sum(1 for column in columns if column) / len(columns)
            expected = min(1.0, 30000 / (seconds * RATE))
            # A view of few samples has no line from its latest sample to its oldest.
            expected -= 1 / max(seconds * RATE, 2)
            assert drawn > expected - 0.03, (seconds, drawn)


def test_shortest_view_draws_lines_between_its_samples():
    with stand_in_run(samples(channels=1, rate=30000, ring_records=30000)) as run:
        run.start()
        run.switch()
        run.set_slider("view_seconds", across=0.001)
        assert abs(run.viewer()["view_seconds"] - 0.0001) < 0.00002
        # The spike's last sample, then 0 again.
        run.show(SAMPLES_PER_SPIKE + 6)
        columns = [column for column in RowsPicture(run, "signal").columns if column]
        assert len(columns) > 500
        middles = {column[0] for column in columns}
        assert len(middles) > 10, "no slope between two samples"


def test_still_picture_of_a_few_samples_has_no_gap():
    with stand_in_run(samples(channels=2, rate=30000, ring_records=30000, is_noise=True)) as run:
        run.start()
        run.switch()
        for sample_count in range(5000, 35000, 5000):
            run.show(sample_count)
        # Around the middle of what came, by the mouse.
        reading_at(run, "signal", 1, 0.37)
        for notches in (12, 10, 8, 4, 3, 2):
            run.designer.turn_wheel(notches, held_keys="Ctrl")
            if run.viewer()["view_seconds"] * 30000 < 600:
                reading = reading_at(run, "signal", 1, 0.002)
                assert reading["microvolts"] is not None
                run.designer.move_to((1.0, 999.0))
                run.designer.frames(3)
                assert all(RowsPicture(run, "signal").columns), run.viewer()["view_seconds"]
            reading_at(run, "signal", 1, 0.37)
        assert run.viewer()["view_seconds"] * 30000 < 5
        # By the slider, from a picture that was frozen as it was.
        run.designer.click("viewer/freeze")
        run.set_slider("view_seconds", across=0.6)
        run.designer.click("viewer/freeze")
        run.set_slider("view_seconds", across=0.05)
        assert run.viewer()["view_seconds"] * 30000 < 10
        assert all(RowsPicture(run, "signal").columns)


def test_frozen_picture_stays_while_the_run_goes_on():
    with stand_in_run(samples(), events()) as run:
        run.start()
        run.switch()
        run.show(5500)
        run.designer.click("viewer/freeze")
        assert run.viewer()["is_frozen"]
        run.designer.move_to((1.0, 999.0))
        run.designer.frames(3)
        before = RowsPicture(run, "signal").columns
        run.emit_unseen(60000)
        run.designer.frames(5)
        assert run.connection("signal")["last_sample"] == 5499
        assert RowsPicture(run, "signal").columns == before
        run.designer.click("viewer/freeze")
        run.wait_for_sample(59999)
        assert not run.viewer()["is_frozen"]
        assert run.connection("signal")["missed"] == 0
        assert run.connection("spikes")["missed"] == 0


def drag_rows(run, share_of_the_view):
    """Drags the rows sideways, to the right where the share is positive."""
    rows = run.designer.target("viewer/rows/signal")
    width = rows.width - LABEL_WIDTH
    start = rows.left + LABEL_WIDTH + width * (0.1 if share_of_the_view > 0 else 0.9)
    middle = (rows.top + rows.bottom) / 2
    run.designer.move_to((start, middle))
    run.designer.frames(1)
    run.designer.command("mouse_down 0")
    run.designer.drag_to((start + width * share_of_the_view, middle))
    run.designer.drop()
    run.designer.move_to((1.0, 999.0))
    run.designer.frames(3)


def expected_spikes(end_sample, view_samples):
    """Where in the view, as shares of its width, the spikes of channel 0 are."""
    first_sample = end_sample - view_samples
    return [(sample - first_sample) / view_samples
            for sample in range(0, end_sample, SAMPLES_PER_SPIKE) if sample >= first_sample]


def test_frozen_picture_can_be_dragged_to_look_back():
    with stand_in_run(samples(channels=1), events(channels=1)) as run:
        run.start()
        run.switch()
        for sample_count in range(5000, 30000, 5000):
            run.show(sample_count)
        run.show(25500)
        run.designer.click("viewer/freeze")
        for share, expected_seconds in ((0.5, 0.5), (0.7, 1.2), (-0.4, 0.8)):
            drag_rows(run, share)
            seconds_back = run.viewer()["seconds_back"]
            assert abs(seconds_back - expected_seconds) < 0.01
            expected = expected_spikes(25500 - round(seconds_back * RATE), RATE)
            for name in ("signal", "spikes"):
                columns = RowsPicture(run, name)
                found = [across / len(columns.columns) for across in columns.tall_columns(0.8)]
                for place in expected:
                    assert min(abs(place - other) for other in found) < 0.003, (name, place)
                for place in found:
                    assert min(abs(place - other) for other in expected) < 0.003, (name, place)
        # No further than the run's first sample, nor past its latest.
        for _ in range(4):
            drag_rows(run, 0.8)
        assert abs(run.viewer()["seconds_back"] - 1.55) < 0.0001
        assert all(RowsPicture(run, "signal").columns[1:])
        for _ in range(4):
            drag_rows(run, -0.8)
        assert run.viewer()["seconds_back"] == 0
        run.designer.click("viewer/freeze")
        assert run.viewer()["seconds_back"] is None


def test_drag_freezes_a_moving_picture():
    with stand_in_run(samples(), events()) as run:
        run.start()
        run.switch()
        for sample_count in range(5000, 30000, 5000):
            run.show(sample_count)
        # A click with a hand that isn't quite still, a drag downwards, the wheel and a touchpad's
        # scrolling don't.
        for offset in ((0, 0), (3, 2), (2, 60)):
            reading_at(run, "signal", 1, 0.3)
            start = run.designer._mouse
            run.designer.command("mouse_down 0")
            run.designer.drag_to((start[0] + offset[0], start[1] + offset[1]))
            run.designer.drop()
            assert not run.viewer()["is_frozen"], offset
        reading_at(run, "signal", 1, 0.3)
        run.designer.turn_wheel(1)
        assert not run.viewer()["is_frozen"]
        for share, sample_count in ((0.5, 25500), (0.25, 26000)):
            drag_rows(run, share)
            assert run.viewer()["is_frozen"]
            assert abs(run.viewer()["seconds_back"] - share) < 0.01
            last_sample = run.connection("signal")["last_sample"]
            run.emit_unseen(sample_count)
            run.designer.frames(5)
            assert run.connection("signal")["last_sample"] == last_sample
            # Back to the run.
            run.designer.click("viewer/freeze")
            assert not run.viewer()["is_frozen"]
            assert run.viewer()["seconds_back"] is None
            run.wait_for_sample(sample_count - 1)


def test_picture_dragged_bit_by_bit_is_the_one_drawn_at_once():
    for across in (0.62, 0.45):  # more samples than columns, and fewer
        with stand_in_run(samples(lost=[(21300, 21400)], is_noise=True)) as run:
            run.start()
            run.switch()
            for sample_count in range(5000, 30000, 5000):
                run.show(sample_count)
            run.set_slider("view_seconds", across=across)
            assert run.viewer()["view_seconds"] < 0.5
            run.designer.click("viewer/freeze")
            reading_at(run, "signal", 1, 0.5)
            run.designer.turn_wheel(12, held_keys="Shift")
            for share in (0.03, 0.011, -0.07, 0.2, 0.004, -0.3, 0.15, 0.6, -0.02):
                drag_rows(run, share)
            bit_by_bit = RowsPicture(run, "signal").columns
            seconds_back = run.viewer()["seconds_back"]
            # Further than the view is long, and back.
            reading_at(run, "signal", 1, 0.5)
            run.designer.turn_wheel(15, held_keys="Shift")
            run.designer.turn_wheel(-15, held_keys="Shift")
            run.designer.move_to((1.0, 999.0))
            run.designer.frames(3)
            assert abs(run.viewer()["seconds_back"] - seconds_back) < 1e-9
            assert RowsPicture(run, "signal").columns == bit_by_bit


def test_middle_of_the_view_stays_when_the_length_of_time_changes_while_looking_back():
    with stand_in_run(samples(channels=1)) as run:
        run.start()
        run.switch()
        for sample_count in range(5000, 30000, 5000):
            run.show(sample_count)
        run.designer.click("viewer/freeze")
        drag_rows(run, 0.5)
        before = run.viewer()
        middle = before["seconds_back"] + before["view_seconds"] / 2
        run.set_slider("view_seconds", across=0.6)
        after = run.viewer()
        assert after["view_seconds"] < 0.5
        assert abs(after["seconds_back"] + after["view_seconds"] / 2 - middle) < 0.0001


def reading_at(run, name, channel, share_of_the_view):
    """What the viewer says lies under the mouse at this place of a channel's row."""
    rows = run.designer.target(f"viewer/rows/{name}")
    across = rows.left + LABEL_WIDTH + (rows.width - LABEL_WIDTH) * share_of_the_view
    run.designer.move_to((across, rows.top + rows.height * (channel + 0.5) / 2))
    run.designer.frames(2)
    return run.viewer()["reading"]


def test_still_picture_tells_what_lies_under_the_mouse():
    with stand_in_run(samples(), events()) as run:
        run.start()
        run.switch()
        for sample_count in range(5000, 30000, 5000):
            run.show(sample_count)
        run.show(25500)
        assert reading_at(run, "signal", 1, 0.3) is None, "it reads while the run goes on"
        run.designer.click("viewer/freeze")
        # The sweep is at 0.55 of the view: what lies left of it came after what lies right of it.
        spike_middle = CHANNEL_DELAY + 2
        for sample in (20000, 21000 + spike_middle, 25000 + spike_middle, 16000 + spike_middle,
                       18500):
            for name in ("signal", "spikes"):
                reading = reading_at(run, name, 1, (sample + 0.5) % RATE / RATE)
                assert reading["name"] == name and reading["channel"] == 1
                assert abs(reading["sample"] - sample) <= 5
                assert abs(reading["seconds_before_latest"] -
                           (25499 - reading["sample"]) / RATE) < 1e-9
                if name == "spikes":
                    assert reading["microvolts"] is None
                elif sample % SAMPLES_PER_SPIKE == spike_middle:
                    assert reading["microvolts"][0] == SPIKE_MICROVOLTS
                else:
                    assert reading["microvolts"] == [0, 0]
        drag_rows(run, 0.4)
        first_sample = 25499 - round(run.viewer()["seconds_back"] * RATE) - (RATE - 1)
        rows = run.designer.target("viewer/rows/signal")
        columns = rows.width - LABEL_WIDTH
        samples_per_column = RATE / columns
        spikes_read = 0
        for spike in (13000 + CHANNEL_DELAY, 16000 + CHANNEL_DELAY, 20000 + CHANNEL_DELAY):
            for pixels_beside in range(-4, 5):
                share = (spike + 2.5 - first_sample) / RATE + pixels_beside / columns
                reading = reading_at(run, "signal", 1, share)
                assert abs(reading["sample"] - (first_sample + share * RATE)) <= \
                    1.5 * samples_per_column
                # How far the sample in the column's middle is from the spike's samples.
                distance = max(spike - reading["sample"], reading["sample"] - (spike + 4), 0)
                if distance == 0:
                    assert reading["microvolts"][0] == SPIKE_MICROVOLTS
                    spikes_read += 1
                elif distance > samples_per_column / 2 + 2:
                    assert reading["microvolts"] == [0, 0]
        assert spikes_read >= 2


def values_of_column(last_in_view, column_from_the_right, columns):
    """The lowest and the highest value of channel 1's noise in a column of a still picture of
    RATE samples, as ephys_viewer.md has it: its own samples, and the lines to those beside it up
    to its edges."""
    column = last_in_view % RATE * columns // RATE - column_from_the_right
    # Places before 0 are the end of the sweep before.
    sweep_start = last_in_view - last_in_view % RATE
    left_edge = column * RATE / columns
    right_edge = (column + 1) * RATE / columns
    first, end = math.ceil(left_edge), math.ceil(right_edge)
    is_last = column_from_the_right == 0
    if is_last:
        end = last_in_view - sweep_start + 1

    def noise(place):
        return noise_microvolts(sweep_start + place, 1)

    values = [noise(place) for place in range(first, end)]
    values.append(noise(first - 1) + (noise(first) - noise(first - 1)) * (left_edge - first + 1))
    if not is_last:
        values.append(noise(end - 1) + (noise(end) - noise(end - 1)) * (right_edge - end + 1))
    return min(values), max(values)


def test_every_column_of_a_still_picture_has_the_values_of_its_samples():
    with stand_in_run(samples(is_noise=True)) as run:
        run.start()
        run.switch()
        for sample_count in range(5000, 30000, 5000):
            run.show(sample_count)
        run.designer.click("viewer/freeze")
        rows = run.designer.target("viewer/rows/signal")
        columns = round(rows.width) - LABEL_WIDTH
        for share in (0.37, 0.201, 0.0123, 0.05, 0.11, -0.08, -0.02):
            drag_rows(run, share)
            last_in_view = 24999 - round(run.viewer()["seconds_back"] * RATE)
            for from_the_right in (0, 1, 2, 500):
                reading = reading_at(run, "signal", 1, 1 - (from_the_right + 0.5) / columns)
                lowest, highest = values_of_column(last_in_view, from_the_right, columns)
                assert abs(reading["microvolts"][0] - lowest) < 0.5, from_the_right
                assert abs(reading["microvolts"][1] - highest) < 0.5, from_the_right
                assert abs(last_in_view - reading["sample"] -
                           from_the_right * RATE / columns) <= RATE / columns


def test_wheel_with_ctrl_changes_the_length_of_time_around_the_mouse():
    with stand_in_run(samples()) as run:
        run.start()
        run.switch()
        for sample_count in range(5000, 30000, 5000):
            run.show(sample_count)
        run.show(25500)
        # A picture that moves is frozen: sample 23000 is at 0.3 of its 1 s then, and stays there.
        reading_at(run, "signal", 1, 0.3)
        run.designer.turn_wheel(5, held_keys="Ctrl")
        viewer = run.viewer()
        assert viewer["is_frozen"]
        assert abs(viewer["view_seconds"] - 1 / 1.25 ** 5) < 1e-4
        assert abs(viewer["reading"]["sample"] - 23000) <= 10
        run.designer.turn_wheel(-5, held_keys="Ctrl")
        assert abs(run.viewer()["view_seconds"] - 1) < 1e-4
        run.designer.click("viewer/freeze")
        assert run.viewer()["seconds_back"] is None
        run.designer.click("viewer/freeze")
        # Before the first drag too, while the latest sample isn't at the right end yet.
        sample = reading_at(run, "signal", 1, 0.3)["sample"]
        for notches in (5, 5, -3, 4):
            run.designer.turn_wheel(notches, held_keys="Ctrl")
            viewer = run.viewer()
            assert abs(viewer["reading"]["sample"] - sample) <= 5, notches
            assert run.connection("signal")["last_sample"] == 25499
        assert viewer["view_seconds"] < 0.1
        for _ in range(8):
            run.designer.turn_wheel(-9, held_keys="Ctrl")
        viewer = run.viewer()
        assert viewer["view_seconds"] == viewer["longest_view_seconds"]
        assert viewer["seconds_back"] == 0


def zoom_drag(run, name, share_of_the_view, *offsets):
    """Presses the right button on channel 1 of these rows, drags to each offset in pixels from
    there, one after the other, and lets go. Gives the viewer's state at each offset."""
    reading_at(run, name, 1, share_of_the_view)
    start = run.designer._mouse
    run.designer.command(f"mouse_down {RIGHT_BUTTON}")
    states = []
    for across, down in offsets:
        run.designer.drag_to((start[0] + across, start[1] + down))
        states.append(run.viewer())
    run.designer.command(f"mouse_up {RIGHT_BUTTON}")
    run.designer.frames(3)
    return states


def scale_of(run, name):
    return run.connection(name)["microvolts_per_half_row"]


def test_right_button_dragged_sideways_zooms_into_the_time_under_it():
    with stand_in_run(samples(), events()) as run:
        run.start()
        run.switch()
        for sample_count in range(5000, 30000, 5000):
            run.show(sample_count)
        run.show(25500)
        # A picture that moves is frozen: sample 23000 is at 0.3 of its 1 s then, and stays there.
        states = zoom_drag(run, "signal", 0.3, (100, 0), (-50, 0), (200, 0))
        for state, doublings in zip(states, (1, -0.5, 2)):
            assert state["is_frozen"]
            assert abs(state["view_seconds"] - 2 ** -doublings) < 1e-3 * state["view_seconds"]
        assert abs(reading_at(run, "signal", 1, 0.3)["sample"] - 23000) <= 15
        zoom_drag(run, "signal", 0.3, (-200, 0))
        # So that the signal goes on at both sides of the view: at its end, what is under the mouse
        # can't stay there.
        drag_rows(run, 0.5)
        for name in ("signal", "spikes"):
            sample = reading_at(run, name, 1, 0.3)["sample"]
            seconds = run.viewer()["view_seconds"]
            # Up and down changes nothing once the drag went sideways.
            zoom_drag(run, name, 0.3, (40, 0), (250, 90))
            assert abs(run.viewer()["view_seconds"] - seconds / 2 ** 2.5) < 1e-3 * seconds
            assert abs(reading_at(run, name, 1, 0.3)["sample"] - sample) <= 5, name
            assert scale_of(run, "signal") == 100
            zoom_drag(run, name, 0.3, (-250, 0))
            assert abs(run.viewer()["view_seconds"] - seconds) < 1e-3 * seconds
            assert abs(reading_at(run, name, 1, 0.3)["sample"] - sample) <= 20, name


def test_right_button_dragged_up_or_down_changes_the_scale_of_its_signal():
    with stand_in_run(samples(), samples(name="filtered"), events()) as run:
        run.start()
        run.switch()
        run.show(5500)
        seconds = run.viewer()["view_seconds"]
        zoom_drag(run, "filtered", 0.3, (0, -40), (90, -100))
        assert abs(scale_of(run, "filtered") - 50) < 0.1
        assert scale_of(run, "signal") == 100
        zoom_drag(run, "filtered", 0.3, (0, 200))
        assert abs(scale_of(run, "filtered") - 200) < 0.4
        # Events have no scale.
        zoom_drag(run, "spikes", 0.3, (0, 100))
        assert abs(scale_of(run, "filtered") - 200) < 0.4
        assert scale_of(run, "signal") == 100
        # A press without a drag, or a drag with the button up, changes nothing.
        zoom_drag(run, "signal", 0.3, (1, 1))
        reading_at(run, "signal", 1, 0.8)
        assert scale_of(run, "signal") == 100
        assert run.viewer()["view_seconds"] == seconds
        # None of it freezes the picture, so that a scale can be set while the signal comes.
        assert not run.viewer()["is_frozen"]


def test_wheel_with_shift_moves_a_still_picture():
    with stand_in_run(samples()) as run:
        run.start()
        run.switch()
        for sample_count in range(5000, 30000, 5000):
            run.show(sample_count)
        reading_at(run, "signal", 1, 0.3)
        # A picture that moves is frozen.
        run.designer.turn_wheel(3, held_keys="Shift")
        assert run.viewer()["is_frozen"]
        assert abs(run.viewer()["seconds_back"] - 0.3) < 1e-6
        run.designer.click("viewer/freeze")
        assert not run.viewer()["is_frozen"]
        run.designer.click("viewer/freeze")
        reading_at(run, "signal", 1, 0.3)
        run.designer.turn_wheel(3)
        assert run.viewer()["seconds_back"] is None, "the wheel alone moves the picture"
        run.designer.turn_wheel(3, held_keys="Shift")
        assert abs(run.viewer()["seconds_back"] - 0.3) < 1e-6
        run.designer.turn_wheel(-1, held_keys="Shift")
        assert abs(run.viewer()["seconds_back"] - 0.2) < 1e-6


def test_what_came_while_frozen_shows_once_the_run_has_ended():
    with stand_in_run(samples(), events()) as run:
        run.start()
        run.switch()
        run.show(5500)
        run.designer.click("viewer/freeze")
        run.emit_unseen(9000)
        run.designer.frames(5)
        run.stop()
        assert run.viewer()["is_frozen"] and run.viewer()["is_run_over"]
        assert run.connection("signal")["last_sample"] == 5499
        run.designer.click("viewer/freeze")
        run.wait_for_sample(8999)
        assert run.connection("spikes")["ticks"] == 2 * 9000 / SAMPLES_PER_SPIKE
        drag_rows(run, 0.3)
        assert run.viewer()["seconds_back"] == 0, "the whole run is in view"


def test_what_a_run_showed_last_stays_until_the_next_one():
    with stand_in_run(samples(), events()) as run:
        run.start()
        run.switch()
        run.show(8000)
        run.stop()
        assert run.viewer()["is_run_over"]
        assert run.connection("signal")["last_sample"] == 7999
        assert run.connection("spikes")["ticks"] == 16
        run.start()
        run.show(3000)
        assert not run.viewer()["is_run_over"]
        assert run.connection("spikes")["ticks"] == 6


def test_run_that_starts_while_the_designer_is_shown_is_not_taken_for_the_one_before():
    with stand_in_run(samples()) as run:
        run.start()
        run.switch()
        run.show(8000)
        run.switch()
        run.stop()
        run.start()
        run.switch()
        run.show(2000)


def test_samples_that_come_while_the_designer_is_shown_are_there_afterwards():
    with stand_in_run(samples(channels=1), events(channels=1)) as run:
        run.start()
        run.switch()
        run.show(2000)
        run.switch()
        for sample_count in range(8000, 50001, 6000):
            run.emit_unseen(sample_count)
            run.designer.frames(3)
        assert run.designer.state()["viewer"] is None
        run.switch()
        run.wait_for_sample(49999)
        assert run.connection("signal")["missed"] == 0
        assert run.connection("spikes")["missed"] == 0
        run.set_slider("view_seconds", across=0.95)
        view_samples = run.viewer()["view_seconds"] * RATE
        assert 15000 < view_samples < 30 * RATE
        columns = RowsPicture(run, "signal").columns
        drawn = sum(1 for column in columns if column) / len(columns)
        assert drawn > min(50000 / view_samples, 1) - 0.01


def test_samples_that_pass_while_the_picture_is_frozen_do_not_count_as_missed():
    with stand_in_run(samples(channels=1)) as run:
        run.start()
        run.switch()
        run.show(2000)
        run.designer.click("viewer/freeze")
        run.switch()
        run.emit_unseen(50000)
        run.designer.frames(5)
        run.switch()
        assert run.connection("signal")["last_sample"] == 1999
        run.designer.click("viewer/freeze")
        run.wait_for_sample(49999)
        assert run.connection("signal")["missed"] == 0


def test_keys_go_from_event_to_event():
    with stand_in_run(samples(channels=1), events(channels=1)) as run:
        run.start()
        run.switch()
        for sample_count in range(5000, 30000, 5000):
            run.show(sample_count)
        run.show(25500)

        def go(direction):
            run.designer.click(f"viewer/{direction}_event/spikes")
            run.designer.move_to((1.0, 999.0))
            run.designer.frames(2)
            viewer = run.viewer()
            assert viewer["is_frozen"]
            # In the middle, unless the history ends before.
            middle = 25499 - (viewer["seconds_back"] + viewer["view_seconds"] / 2) * RATE
            return viewer["marked_event"], middle

        assert go("earlier") == (25000, 25499 - RATE / 2)
        for sample in range(24000, -1, -1000):
            marked, middle = go("earlier")
            assert marked == sample
            nearest_middle = min(max(sample, RATE / 2), 25499 - RATE / 2)
            assert abs(middle - nearest_middle) <= 1.5
        assert go("earlier")[0] == 0, "there is none before the first"
        assert go("later")[0] == 1000
        run.designer.click("viewer/freeze")
        assert run.viewer()["marked_event"] is None
        assert run.viewer()["seconds_back"] is None
        # The first of those in view.
        assert go("later")[0] == 16000


def test_samples_that_the_viewer_comes_too_late_for_are_counted():
    with stand_in_run(samples(channels=1, ring_records=1000)) as run:
        run.start()
        run.switch()
        run.show(500)
        run.emit_unseen(20000)
        run.wait_for_sample(19999)
        assert run.connection("signal")["missed"] >= 20000 - 500 - 1000


def test_events_of_another_clock_are_left_out_and_counted():
    with stand_in_run(samples(), events(), events(name="foreign", clock_offset=10**9)) as run:
        run.start()
        run.switch()
        run.show(8000)
        assert run.connection("foreign")["ticks"] == 0
        assert run.connection("foreign")["ahead"] == 2 * 8000 / SAMPLES_PER_SPIKE
        assert run.connection("spikes")["ahead"] == 0
        assert run.connection("spikes")["ticks"] == 2 * 8000 / SAMPLES_PER_SPIKE


def test_events_before_the_first_sample_wait_for_it():
    with stand_in_run(samples(lost=[(0, 3000)]), events()) as run:
        run.start()
        run.switch()
        run.emit_unseen(2500)
        run.wait_until(lambda: run.viewer()["connections"], "the connections")
        run.designer.frames(5)
        assert run.connection("spikes")["ticks"] == 0
        assert run.connection("spikes")["ahead"] == 0
        run.show(8000)
        assert run.connection("spikes")["ahead"] == 0
        assert run.connection("spikes")["ticks"] == 2 * 8000 / SAMPLES_PER_SPIKE


def test_view_is_as_long_as_the_gpu_has_the_memory_for():
    # 30 s of this stream are 59 GB.
    with stand_in_run(samples(channels=4096, rate=120000, ring_records=64)) as run:
        run.start()
        run.switch()
        run.show(32)
        viewer = run.viewer()
        assert 0.05 < viewer["longest_view_seconds"] < 30
        run.set_slider("view_seconds", across=0.999)
        viewer = run.viewer()
        assert viewer["view_seconds"] <= viewer["longest_view_seconds"]
        run.show(48)


def test_rows_are_48_pixels_high_until_the_user_changes_them():
    with stand_in_run(samples(channels=8)) as run:
        run.start()
        run.switch()
        run.show(1000)
        assert run.viewer()["row_height"] == 48
        run.designer.click("viewer/fit_rows")
        fitting = run.viewer()["row_height"]
        assert fitting > 48
        rows = run.designer.target("viewer/rows/signal")
        assert rows.bottom < 1000, "the last channel lies outside the window"
        run.set_slider("row_height", across=0.2)
        assert run.viewer()["row_height"] < fitting
        run.designer.click("viewer/fit_rows")
        assert run.viewer()["row_height"] == fitting


def test_each_stream_has_a_scale_of_its_own():
    with stand_in_run(samples(channels=1), samples(name="filtered", channels=1)) as run:
        run.start()
        run.switch()
        run.show(5500)
        heights = {name: max(len(column) for column in RowsPicture(run, name).columns)
                   for name in ("signal", "filtered")}
        assert heights["signal"] == heights["filtered"]
        run.set_slider("microvolts/filtered", across=0.7)
        assert run.connection("signal")["microvolts_per_half_row"] == 100
        assert run.connection("filtered")["microvolts_per_half_row"] > 200
        assert max(len(column) for column in RowsPicture(run, "signal").columns) == \
            heights["signal"]
        assert max(len(column) for column in RowsPicture(run, "filtered").columns) < \
            heights["filtered"] / 2
        # The spikes go down to -80 µV.
        run.designer.click("viewer/fit_microvolts/filtered")
        assert run.connection("filtered")["microvolts_per_half_row"] == 100


def test_scale_fits_what_is_in_view():
    with stand_in_run(samples(channels=2, microvolts=-1234.0)) as run:
        run.start()
        run.switch()
        run.designer.frames(5)
        run.emit_unseen(90)
        run.wait_for_sample(89)
        # Of 0 and -1234 µV, then, with the first spike out of view, of 0 alone.
        run.designer.click("viewer/fit_microvolts/signal")
        assert run.connection("signal")["microvolts_per_half_row"] == 2000
        run.set_slider("view_seconds", across=0.2)
        assert run.viewer()["view_seconds"] * RATE < 80
        run.designer.click("viewer/fit_microvolts/signal")
        assert run.connection("signal")["microvolts_per_half_row"] == 2000


def test_click_on_a_heading_folds_its_rows_away():
    with stand_in_run(samples(channels=8), events(channels=8)) as run:
        run.start()
        run.switch()
        run.show(5500)
        row_height = run.viewer()["row_height"]
        rows_below = run.designer.target("viewer/rows/spikes")
        run.designer.click("viewer/heading/signal", across=0.1)
        assert not run.designer.has_target("viewer/rows/signal")
        assert run.designer.target("viewer/rows/spikes").top < rows_below.top
        assert run.viewer()["row_height"] >= row_height
        # Its samples are taken all the same, and the events still lie on its time axis.
        run.show(8000)
        ticks = run.connection("spikes")["ticks"]
        assert ticks == 8 * 8
        run.stop()
        run.start()
        run.show(3000)
        assert not run.designer.has_target("viewer/rows/signal")
        run.designer.click("viewer/heading/signal", across=0.1)
        assert any(RowsPicture(run, "signal").columns)
        run.designer.click("viewer/heading/spikes", across=0.1)
        assert run.connection("spikes")["ticks"] == 0


def test_channels_below_the_window_are_drawn_once_scrolled_to():
    with stand_in_run(samples(channels=64)) as run:
        run.start()
        run.switch()
        run.show(RATE)
        run.set_slider("row_height", across=0.8)
        rows = run.designer.target("viewer/rows/signal")
        assert rows.bottom > 5000
        row_pitch = rows.height / 64
        run.designer.move_to((800.0, 600.0))
        for _ in range(5):
            run.designer.turn_wheel(-7)
            rows = run.designer.target("viewer/rows/signal")
            channel = int((600.0 - rows.top) / row_pitch)
            assert channel > 0
            row_top = round(rows.top + channel * row_pitch)
            width, _, pixels = run.designer.pixels()
            # A quarter of the row under its middle, where a spike alone reaches.
            start = round(row_top + 0.7 * row_pitch) * width * 3
            line = [pixels[start + 3 * across:start + 3 * across + 3]
                    for across in range(round(rows.left) + LABEL_WIDTH, round(rows.right))]
            ground = Counter(line).most_common(1)[0][0]
            spikes = [across for across, pixel in enumerate(line) if pixel != ground]
            place = channel * CHANNEL_DELAY % SAMPLES_PER_SPIKE
            expected = [(place + first) / RATE * len(line)
                        for first in range(0, RATE, SAMPLES_PER_SPIKE)]
            assert len(spikes) >= len(expected), channel
            for across in spikes:
                assert min(abs(across - other) for other in expected) <= CLOSEST_TICKS, channel


def test_settings_are_there_again_at_the_next_start():
    with tempfile.TemporaryDirectory() as home:
        with stand_in_run(samples(), home=home) as run:
            run.start()
            run.switch()
            run.show(1000)
            run.set_slider("view_seconds", across=0.3)
            run.set_slider("microvolts/signal", across=0.7)
            run.set_slider("row_height", across=0.4)
            viewer = run.viewer()
            assert viewer["view_seconds"] != 1
        remembered = Path(home) / "falcon" / ".config" / "ui_state.txt"
        assert "viewer_microvolts capture.signal: " in remembered.read_text()
        with stand_in_run(samples(), home=home) as run:
            run.start()
            run.switch()
            run.show(1000)
            assert abs(run.viewer()["view_seconds"] - viewer["view_seconds"]) < 1e-6
            assert run.viewer()["row_height"] == viewer["row_height"]
            microvolts = viewer["connections"][0]["microvolts_per_half_row"]
            assert microvolts > 200
            assert abs(run.connection("signal")["microvolts_per_half_row"] / microvolts - 1) < 1e-5
