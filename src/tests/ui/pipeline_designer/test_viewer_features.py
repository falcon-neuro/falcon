"""What the viewer adds to the traces: events marked on them, the rows' order, the filter for the
picture, each channel's noise, and the panel of one channel with its detections and its spectrum."""
import math
import tempfile
from collections import Counter
from pathlib import Path

from stand_in_pipeline import SAMPLES_PER_SPIKE, SPIKE_MICROVOLTS, signal_microvolts
from viewer_run import (LABEL_WIDTH, RATE, RowsPicture, events, new_folder, samples,
                        stand_in_run)

OUTSIDE_THE_ROWS = (1.0, 999.0)


def choose(run, box, choice):
    """Picks a choice of one of the viewer's lists."""
    run.designer.click(f"viewer/{box}")
    run.designer.frames(3)
    run.designer.click(f"viewer/{box}/{choice}")
    run.designer.move_to(OUTSIDE_THE_ROWS)
    run.designer.frames(4)


def open_filter(run, name="signal"):
    run.designer.click(f"viewer/filter/{name}")
    run.designer.frames(3)


def close_list(run):
    run.designer.click_at(OUTSIDE_THE_ROWS)
    run.designer.frames(4)


def write_band(run, lowest, highest, name="signal"):
    """Writes the two edges into the filter of a signal and closes it. Says what the filter then
    complains about."""
    open_filter(run, name)
    for edge, text in (("lowest", lowest), ("highest", highest)):
        run.designer.click(f"viewer/filter/{name}/{edge}")
        run.designer.key("Ctrl+A")
        run.designer.key("Delete")
        if text:
            run.designer.type_text(text)
    run.designer.frames(3)
    problem = run.designer.target(f"viewer/filter/{name}/highest").note
    close_list(run)
    return problem


def switch_filter(run, switch, name="signal"):
    """Clicks "band" or "average" in the filter of a signal and closes it."""
    open_filter(run, name)
    run.designer.click(f"viewer/filter/{name}/{switch}")
    close_list(run)


def show_on(run, events_name, signal_name):
    choose(run, f"signal_of_events/{events_name}", signal_name)


def place_of_label(run, name, row):
    rows = run.designer.target(f"viewer/rows/{name}")
    row_count = len(run.connection(name)["rows"])
    return (rows.left + 10.0, rows.top + rows.height * (row + 0.5) / row_count)


def open_panel_of(run, name, row):
    run.designer.click_at(place_of_label(run, name, row))
    run.designer.move_to(OUTSIDE_THE_ROWS)
    run.designer.frames(4)


def write_channels(run, field, text, name="signal"):
    """Opens the list of a signal's channels, writes into one of its fields and closes it. Says
    what the field then complains about."""
    run.designer.click(f"viewer/channels/{name}")
    run.designer.frames(3)
    run.designer.click(f"viewer/{field}/{name}")
    run.designer.key("Ctrl+A")
    run.designer.key("Delete")
    if text:
        run.designer.type_text(text)
    run.designer.frames(3)
    problem = run.designer.target(f"viewer/{field}/{name}").note
    run.designer.click_at(OUTSIDE_THE_ROWS)
    run.designer.frames(3)
    return problem


def is_close(values, expected, most_apart):
    return len(values) == len(expected) and all(
        abs(value - other) <= most_apart for value, other in zip(values, expected))


# ------------------------------------------------------------------ the traces


def test_few_samples_have_a_dot_each():
    with stand_in_run(samples(channels=1, microvolts=0.0)) as run:
        run.start()
        run.switch()
        run.set_slider("view_seconds", across=0.25)
        view_samples = round(run.viewer()["view_seconds"] * RATE)
        assert 10 < view_samples < 60
        run.show(5000)
        columns = RowsPicture(run, "signal").columns
        line_height = min(len(column) for column in columns if column)
        dots = [across for across, column in enumerate(columns) if len(column) > line_height + 1]
        starts = [across for across in dots if across - 1 not in dots]
        # The oldest sample's dot lies in the sweep's gap.
        assert view_samples - 2 <= len(starts) <= view_samples, starts
        pixels_per_sample = len(columns) / view_samples
        for before, after in zip(starts, starts[1:]):
            samples_apart = (after - before) / pixels_per_sample
            assert abs(samples_apart - round(samples_apart)) < 0.1, starts


def test_many_samples_have_no_dots():
    with stand_in_run(samples(channels=1, microvolts=0.0)) as run:
        run.start()
        run.switch()
        run.show(RATE)
        assert {len(column) for column in RowsPicture(run, "signal").columns if column} == {1}


def colour_of_trace(run, row, row_count):
    """The colour that most of a row has besides its ground."""
    rows = run.designer.target("viewer/rows/signal")
    width, _, pixels = run.designer.pixels()
    pitch = rows.height / row_count
    top = round(rows.top + row * pitch) + 2
    counts = Counter()
    for down in range(top, top + round(pitch) - 5):
        start = (down * width + round(rows.left) + LABEL_WIDTH) * 3
        line = pixels[start:start + 600 * 3]
        counts.update(line[place:place + 3] for place in range(0, len(line), 3))
    return counts.most_common(2)[1][0]


def test_six_colours_of_the_traces_take_turns_from_row_to_row():
    with stand_in_run(samples(channels=14, microvolts=0.0)) as run:
        run.start()
        run.switch()
        run.show(9500)
        recorded = [colour_of_trace(run, row, 14) for row in range(14)]
        assert len(set(recorded)) == 6
        assert recorded == (recorded[:6] * 3)[:14]
        # By the rows as they stand, not by the channels' numbers.
        write_channels(run, "channel_order", "13-0")
        assert [colour_of_trace(run, row, 14) for row in range(14)] == recorded
        # No colour of a filtered signal is one of a recorded one.
        write_band(run, "", "4000")
        run.wait_until(lambda: run.connection("signal")["is_filtered"], "the filter")
        run.designer.frames(3)
        filtered = [colour_of_trace(run, row, 14) for row in range(14)]
        assert filtered == (filtered[:6] * 3)[:14]
        assert len(set(recorded + filtered)) == 12


# ------------------------------------------------------------------ events on the traces


def marked_rows(run, name, row_count, columns_without_marks):
    """In which rows of a signal something is drawn that wasn't before."""
    picture = RowsPicture(run, name)
    row_pitch = run.designer.target(f"viewer/rows/{name}").height / row_count
    rows = set()
    for column, before in zip(picture.columns, columns_without_marks):
        rows |= {int(down / row_pitch) for down in set(column) - set(before)}
    return rows


def test_events_are_marked_on_the_traces_of_the_signal_picked_for_them():
    # Each event stands for one channel alone: the others have no mark where it is.
    with stand_in_run(samples(channels=8, microvolts=0.0), samples(name="other", channels=8),
                      events(channels=3)) as run:
        run.start()
        run.switch()
        run.show(8500)
        spikes = run.connection("spikes")
        assert spikes["shown_on"] is None and spikes["ticks_on_traces"] == 0
        assert run.designer.target("viewer/events_on_traces").note == "disabled"
    with stand_in_run(samples(channels=8, microvolts=0.0), samples(name="other", channels=8),
                      events(channels=8)) as run:
        run.start()
        run.switch()
        run.show(8500)
        # Only the ticks of the rows in the window are counted.
        run.designer.click("viewer/fit_rows")
        run.designer.move_to(OUTSIDE_THE_ROWS)
        run.designer.frames(3)
        unmarked = RowsPicture(run, "signal").columns
        other_unmarked = RowsPicture(run, "other").columns
        show_on(run, "spikes", "signal")
        spikes = run.connection("spikes")
        assert spikes["shown_on"] == "capture.signal"
        assert spikes["ticks"] == 8 * 8 + 5  # the last stretch is cut short
        assert spikes["ticks_on_traces"] == spikes["ticks"]
        assert marked_rows(run, "signal", 8, unmarked) == set(range(8))
        assert RowsPicture(run, "other").columns == other_unmarked
        # At the first event of channel 2, its row alone.
        columns = RowsPicture(run, "signal").columns
        across = int(200 / RATE * len(columns))
        row_pitch = run.designer.target("viewer/rows/signal").height / 8
        new_pixels = set(columns[across]) - set(unmarked[across])
        assert {int(down / row_pitch) for down in new_pixels} == {2}

        run.designer.click("viewer/events_on_traces")
        run.designer.move_to(OUTSIDE_THE_ROWS)
        run.designer.frames(3)
        assert not run.viewer()["is_showing_events_on_traces"]
        assert run.connection("spikes")["ticks_on_traces"] == 0
        assert run.connection("spikes")["ticks"] == spikes["ticks"]
        assert RowsPicture(run, "signal").columns == unmarked
        run.designer.click("viewer/events_on_traces")
        show_on(run, "spikes", "other")
        assert run.connection("spikes")["shown_on"] == "capture.other"
        assert RowsPicture(run, "signal").columns == unmarked
        show_on(run, "spikes", "none")
        assert run.connection("spikes")["shown_on"] is None
        assert run.connection("spikes")["ticks_on_traces"] == 0
        assert RowsPicture(run, "other").columns == other_unmarked


def test_signal_with_other_channels_than_the_events_cannot_be_picked():
    with stand_in_run(samples(channels=4), samples(name="other", channels=2),
                      events(channels=2)) as run:
        run.start()
        run.switch()
        run.show(2000)
        run.designer.click("viewer/signal_of_events/spikes")
        run.designer.frames(3)
        assert run.designer.target("viewer/signal_of_events/spikes/signal").note == "disabled"
        assert run.designer.target("viewer/signal_of_events/spikes/other").note == "enabled"
        run.designer.click("viewer/signal_of_events/spikes/signal")
        assert run.connection("spikes")["shown_on"] is None
        run.designer.click("viewer/signal_of_events/spikes/other")
        assert run.connection("spikes")["shown_on"] == "capture.other"


def test_events_without_channels_are_marked_on_every_row():
    with stand_in_run(samples(channels=3, microvolts=0.0), events(name="ripples", channels=0)) as run:
        run.start()
        run.switch()
        run.show(8500)
        unmarked = RowsPicture(run, "signal").columns
        show_on(run, "ripples", "signal")
        ripples = run.connection("ripples")
        assert ripples["rows"] == [0]
        assert ripples["ticks"] == 9
        assert ripples["ticks_on_traces"] == 3 * 9
        assert marked_rows(run, "signal", 3, unmarked) == {0, 1, 2}


def test_events_of_a_second_clock_show_with_the_signal_of_that_clock():
    clock_offset = 10 * RATE
    for is_frozen in (False, True):
        with stand_in_run(samples(), samples(name="second", clock_offset=clock_offset),
                          events(clock_offset=clock_offset)) as run:
            run.start()
            run.switch()
            run.show(8500)
            # Beside the first signal they lie seconds ahead.
            assert run.connection("spikes")["ahead"] == 2 * 9
            assert run.connection("spikes")["ticks"] == 0
            if is_frozen:
                run.designer.click("viewer/freeze")
            show_on(run, "spikes", "second")
            spikes = run.connection("spikes")
            assert spikes["ahead"] == 0 and spikes["missed"] == 0
            assert spikes["ticks"] == spikes["ticks_on_traces"] == 2 * 9


# ------------------------------------------------------------------ the rows


def test_rows_follow_the_order_that_the_user_writes():
    with stand_in_run(samples(channels=8), events(channels=8)) as run:
        run.start()
        run.switch()
        run.show(8500)
        in_order = list(range(8))
        assert run.connection("signal")["rows"] == in_order
        show_on(run, "spikes", "signal")
        # Those that the list leaves out come after it.
        assert write_channels(run, "channel_order", "7-5, 0") == ""
        assert run.connection("signal")["rows"] == [7, 6, 5, 0, 1, 2, 3, 4]
        assert run.connection("spikes")["rows"] == [7, 6, 5, 0, 1, 2, 3, 4]
        assert run.connection("spikes")["ticks"] == 8 * 8 + 5
        # Its trace and its ticks moved with the channel: the first spike of channel 7 is 700
        # samples in.
        for name in ("signal", "spikes"):
            picture = RowsPicture(run, name)
            row_pitch = run.designer.target(f"viewer/rows/{name}").height / 8
            first_row = [across for across, column in enumerate(picture.columns)
                         if sum(1 for down in column if down < row_pitch - 2) >= 0.4 * row_pitch]
            assert abs(first_row[0] - 700 / RATE * len(picture.columns)) <= 3, name

        run.designer.click("viewer/channels/signal")
        run.designer.frames(3)
        run.designer.click("viewer/turn_order/signal")
        assert run.connection("signal")["rows"] == [4, 3, 2, 1, 0, 5, 6, 7]
        run.designer.click_at(OUTSIDE_THE_ROWS)
        for wrong, problem in (("3, 8", "Channel 8 isn't there"), ("1, 1", "listed twice"),
                               ("a", "no channel"), ("2-", "no channel")):
            assert problem in write_channels(run, "channel_order", wrong), wrong
        assert write_channels(run, "channel_order", "") == ""
        assert run.connection("signal")["rows"] == in_order


def test_hidden_channels_have_no_rows():
    with stand_in_run(samples(channels=6), events(channels=6)) as run:
        run.start()
        run.switch()
        run.show(5500)
        show_on(run, "spikes", "signal")
        assert "Channel 6 isn't there" in write_channels(run, "hidden_channels", "6")
        assert write_channels(run, "hidden_channels", "1, 3-4") == ""
        assert run.connection("signal")["rows"] == [0, 2, 5]
        assert run.connection("spikes")["rows"] == [0, 2, 5]
        # Five whole stretches, and of the sixth what its first 500 samples have.
        assert run.connection("spikes")["ticks_on_traces"] == 3 * 5 + 2
        assert "3 hidden" in run.designer.target("viewer/heading/signal").note
        # A right click on its number hides a channel too.
        place = place_of_label(run, "signal", 1)
        run.designer.click_at(place, button=1)
        assert run.connection("signal")["rows"] == [0, 5]

        assert write_channels(run, "hidden_channels", "0-5") == ""
        assert run.connection("signal")["rows"] == []
        assert not run.designer.has_target("viewer/rows/signal")
        assert not run.designer.has_target("viewer/rows/spikes")
        run.designer.click("viewer/channels/signal")
        run.designer.frames(3)
        run.designer.click("viewer/show_all_channels/signal")
        assert run.connection("signal")["rows"] == list(range(6))


def test_mouse_reads_the_channel_of_the_row_it_is_over():
    with stand_in_run(samples(channels=4, is_noise=True, gains=[1, 2, 3, 4])) as run:
        run.start()
        run.switch()
        run.set_slider("view_seconds", across=0.2)
        write_channels(run, "channel_order", "3, 1")
        run.show(5000)
        run.designer.click("viewer/freeze")
        rows = run.designer.target("viewer/rows/signal")
        connection = samples(channels=4, is_noise=True, gains=[1, 2, 3, 4])
        for row, channel in enumerate([3, 1, 0, 2]):
            run.designer.move_to((rows.left + 400.0, rows.top + rows.height * (row + 0.5) / 4))
            run.designer.frames(2)
            reading = run.viewer()["reading"]
            assert reading["channel"] == channel
            # The line through the mouse runs from this sample to one of its neighbours.
            near = [signal_microvolts(connection, reading["sample"] + step, channel)
                    for step in (-1, 0, 1)]
            assert min(near) - 0.01 <= reading["microvolts"][0] <= max(near) + 0.01


# ------------------------------------------------------------------ the filter for the picture


def filtered_by_the_book(values, edge, rate, is_high_pass):
    """A Butterworth filter of fourth order as two sections in their textbook form."""
    turn = 2 * math.pi * edge / rate
    for quality in (0.541196100146197, 1.30656296487638):
        alpha = math.sin(turn) / (2 * quality)
        middle = 1 + math.cos(turn) if is_high_pass else 1 - math.cos(turn)
        feed_forward = (middle / 2, -middle if is_high_pass else middle, middle / 2)
        divisor = 1 + alpha
        first_in = second_in = first_out = second_out = 0.0
        filtered = []
        for value in values:
            out = (feed_forward[0] * value + feed_forward[1] * first_in
                   + feed_forward[2] * second_in + 2 * math.cos(turn) * first_out
                   - (1 - alpha) * second_out) / divisor
            second_in, first_in = first_in, value
            second_out, first_out = first_out, out
            filtered.append(out)
        values = filtered
    return values


def test_filter_for_the_picture_filters_as_by_the_book():
    rate = 30000
    connection = samples(channels=2, rate=rate, ring_records=rate,
                         tones=[[60, 100], [180, 40], [3000, 20], [9000, 30]])
    with stand_in_run(connection, events()) as run:
        run.start()
        run.switch()
        # So long that the filter has settled before the last fifty events.
        for sample_count in range(10000, 70000, 10000):
            run.show(sample_count)
        show_on(run, "spikes", "signal")
        open_panel_of(run, "signal", row=1)
        # Channel 1 has its events 100 samples into each stretch; 3 ms of them are shown.
        recorded = [signal_microvolts(connection, sample, 1) for sample in range(SAMPLES_PER_SPIKE)]
        recorded *= 30
        around = range(29100 - 30, 29100 + 60 + 1)

        def mean():
            return run.viewer()["channel_panel"]["detections"]["spikes"]["mean"]

        run.wait_until(lambda: is_close(mean(), [recorded[sample] for sample in around], 0.01),
                       "the recorded spike")
        for lowest, highest, text in (("300", "6000", "300 to 6000 Hz"),
                                      ("60.5", "125", "60.5 to 125 Hz"),
                                      ("500", "", "above 500 Hz"),
                                      ("", "300", "below 300 Hz")):
            assert write_band(run, lowest, highest) == ""
            expected = recorded
            if lowest:
                expected = filtered_by_the_book(expected, float(lowest), rate, is_high_pass=True)
            if highest:
                expected = filtered_by_the_book(expected, float(highest), rate, is_high_pass=False)
            run.wait_until(lambda: is_close(mean(), [expected[sample] for sample in around], 0.1),
                           text)
            signal = run.connection("signal")
            assert signal["is_filtered"]
            assert signal["filter"] == f"filtered for the picture: {text}"
            assert text in run.designer.target("viewer/heading/signal").note
        # Samples that come later are filtered on from where it was.
        run.show(65500)
        run.wait_until(lambda: is_close(mean(), [expected[sample] for sample in around], 0.1),
                       "later samples")
        switch_filter(run, "band")
        run.wait_until(lambda: is_close(mean(), [recorded[sample] for sample in around], 0.01),
                       "the recorded spike again")
        assert not run.connection("signal")["is_filtered"]
        assert run.connection("signal")["filter"] == ""
        # The numbers are still there.
        switch_filter(run, "band")
        assert run.connection("signal")["filter"] == "filtered for the picture: below 300 Hz"
        write_band(run, "", "")
        assert run.connection("signal")["filter"] == ""


def test_frequencies_that_make_no_band_are_refused():
    with stand_in_run(samples(channels=1)) as run:  # at 10 kHz
        run.start()
        run.switch()
        run.show(5000)
        assert write_band(run, "60", "125") == ""
        for lowest, highest, complaint in (("6o", "125", "\"6o\" is no frequency"),
                                           ("-60", "125", "\"-60\" is no frequency"),
                                           ("0", "125", "\"0\" is no frequency"),
                                           ("nan", "125", "\"nan\" is no frequency"),
                                           ("60", "0,5", "\"0,5\" is no frequency"),
                                           ("125", "125", "The first must be below the second."),
                                           ("200", "125", "The first must be below the second."),
                                           ("60", "4500", "it must be below 4500 Hz")):
            assert complaint in write_band(run, lowest, highest), (lowest, highest)
            # One edge may have been taken before the other was wrong, never a wrong one.
            assert run.connection("signal")["is_filtered"]
        assert write_band(run, " 60 ", "4499.5") == ""
        assert run.connection("signal")["filter"] == "filtered for the picture: 60 to 4499.5 Hz"


def test_signal_far_from_zero_does_not_ring_where_its_filter_starts():
    with stand_in_run(samples(channels=1, microvolts=0.0, offset=9000.0,
                              tones=[[2000, 10]], lost=[(4000, 4500)])) as run:
        run.start()
        run.switch()
        run.show(5000)
        write_band(run, "300", "")
        run.wait_until(lambda: run.connection("signal")["is_filtered"], "the filter")
        run.designer.click("viewer/fit_microvolts/signal")
        # A step of 9000 µV would leave thousands.
        assert run.connection("signal")["microvolts_per_half_row"] == 20


def test_common_average_is_that_of_the_channels_shown():
    gains = [1, 2, 6, 3]
    connection = samples(channels=4, is_noise=True, gains=gains)
    with stand_in_run(connection, events(channels=0, name="ripples")) as run:
        run.start()
        run.switch()
        run.show(9500)
        show_on(run, "ripples", "signal")
        open_panel_of(run, "signal", row=1)
        run.set_slider("time_around/ripples", across=0.2)
        milliseconds = run.viewer()["channel_panel"]["detections"]["ripples"]["milliseconds"]
        samples_around = milliseconds / 1000 * RATE
        around = range(-round(samples_around / 3), round(samples_around * 2 / 3) + 1)
        assert 20 < len(around) < 200
        recorded = [[signal_microvolts(connection, sample % SAMPLES_PER_SPIKE, channel)
                     for sample in around] for channel in range(4)]

        def is_mean_without(channels):
            mean = run.viewer()["channel_panel"]["detections"]["ripples"]["mean"]
            averages = [sum(values) / len(channels)
                        for values in zip(*(recorded[channel] for channel in channels))]
            return is_close(mean, [value - average
                                   for value, average in zip(recorded[1], averages)], 0.01)

        switch_filter(run, "average")
        run.wait_until(lambda: is_mean_without([0, 1, 2, 3]), "the average of every channel")
        assert run.connection("signal")["filter"] == ("filtered for the picture: common average "
                                                      "taken off")
        # A hidden channel, one that is broken, must not spoil the others.
        write_channels(run, "hidden_channels", "2")
        run.wait_until(lambda: is_mean_without([0, 1, 3]), "the average without channel 2")


# ------------------------------------------------------------------ one channel


def test_noise_of_each_channel_is_measured():
    gains = [1, 0.2, 3, 1]
    connection = samples(channels=4, is_noise=True, gains=gains, offset=500.0)
    with stand_in_run(connection) as run:
        run.start()
        run.switch()
        run.show(9000)
        run.show(18000)

        def is_measured():
            noise = run.connection("signal")["noise"]
            for channel, measured in enumerate(noise):
                values = [signal_microvolts(connection, sample, channel)
                          for sample in range(SAMPLES_PER_SPIKE)]
                mean = sum(values) / len(values)
                rms = math.sqrt(sum((value - mean) ** 2 for value in values) / len(values))
                if abs(measured - rms) > 0.03 * rms:
                    return False
            return True

        run.wait_until(is_measured, "the noise of each channel")
        # The strips beside the rows tell the quiet channel and the noisy one from the two others.
        rows = run.designer.target("viewer/rows/signal")
        width, _, pixels = run.designer.pixels()

        def strip_of(row):
            down = round(rows.top + rows.height * (row + 0.5) / 4)
            start = (down * width + round(rows.left) + LABEL_WIDTH - 5) * 3
            return pixels[start:start + 3]

        assert strip_of(0) == strip_of(3)
        assert len({strip_of(row) for row in range(4)}) == 3


def test_spectrum_has_the_power_of_the_signal_at_its_frequencies():
    microvolts = 100.0
    connection = samples(channels=2, microvolts=0.0, tones=[[50, microvolts], [1250, 40]],
                         gains=[1, 0])
    with stand_in_run(connection) as run:
        run.start()
        run.switch()
        for sample_count in range(5000, 35000, 5000):
            run.show(sample_count)
        open_panel_of(run, "signal", row=0)
        run.wait_until(lambda: run.viewer()["channel_panel"]["power"], "a spectrum")
        panel = run.viewer()["channel_panel"]
        hertz, power = panel["hertz"], panel["power"]
        assert 1 <= hertz[0] < 1.1 and RATE / 2 * 0.95 < hertz[-1] <= RATE / 2
        assert abs(hertz[power.index(max(power))] - 50) < 2
        for tone, its_microvolts in ((50, microvolts), (1250, 40)):
            # The power around the tone, summed up, is the square of its RMS.
            total = sum(power[index] * (hertz[index + 1] - hertz[index - 1]) / 2
                        for index in range(1, len(hertz) - 1) if abs(hertz[index] / tone - 1) < 0.2)
            assert 0.7 < total / (its_microvolts ** 2 / 2) < 1.4, (tone, total)
        between = [value for value, at in zip(power, hertz) if 150 < at < 600]
        assert max(between) < 1e-4 * max(power)


def test_spectrum_of_noise_holds_its_whole_power():
    connection = samples(channels=1, is_noise=True)
    values = [signal_microvolts(connection, sample, 0) for sample in range(SAMPLES_PER_SPIKE)]
    with stand_in_run(connection) as run:
        run.start()
        run.switch()
        for sample_count in range(5000, 35000, 5000):
            run.show(sample_count)
        open_panel_of(run, "signal", row=0)
        run.wait_until(lambda: run.viewer()["channel_panel"]["power"], "a spectrum")
        panel = run.viewer()["channel_panel"]
        hertz, power = panel["hertz"], panel["power"]
        total = sum((hertz[index + 1] - hertz[index]) * (power[index + 1] + power[index]) / 2
                    for index in range(len(hertz) - 1) if hertz[index] > 500)
        # The same sum over the sines that the signal, which repeats itself, consists of.
        expected = 0.0
        for cycles in range(50, SAMPLES_PER_SPIKE // 2):
            turn = 2 * math.pi * cycles / SAMPLES_PER_SPIKE
            real = sum(value * math.cos(turn * sample) for sample, value in enumerate(values))
            imaginary = sum(value * math.sin(turn * sample) for sample, value in enumerate(values))
            expected += 2 * (real ** 2 + imaginary ** 2) / SAMPLES_PER_SPIKE ** 2
        assert 0.8 < total / expected < 1.25


def test_panel_shows_the_detections_of_its_channel_and_their_mean():
    connection = samples(channels=3, is_noise=True, gains=[1, 2, 0.5])
    with stand_in_run(connection, events(channels=3), events(name="ripples", channels=0)) as run:
        run.start()
        run.switch()
        run.show(9000)
        open_panel_of(run, "signal", row=2)
        assert run.viewer()["channel_panel"]["detections"] == {}
        show_on(run, "spikes", "signal")
        show_on(run, "ripples", "signal")

        def detections(name):
            return run.viewer()["channel_panel"]["detections"][name]

        def recorded_around(event, first, last):
            return [signal_microvolts(connection, sample % SAMPLES_PER_SPIKE, 2)
                    for sample in range(event + first, event + last + 1)]

        run.wait_until(lambda: detections("spikes")["count"] == 9, "nine detections")
        # 3 ms, a third of them before the event, which channel 2 has 200 samples into a stretch.
        assert is_close(detections("spikes")["mean"], recorded_around(200, -10, 20), 0.01)
        # 200 ms are more samples than the plot has pixels: each two points of the mean are that of
        # as many samples as the next two.
        ripples = detections("ripples")
        window = recorded_around(0, -667, 1333)
        assert ripples["milliseconds"] == 200
        # The first one has less than 667 samples before it, the last two less than 1333 after.
        assert ripples["count"] == 9 - 1 - 1
        pair_count = len(ripples["mean"]) // 2
        assert 100 < pair_count < 250
        for pair in range(pair_count):
            part = window[pair * len(window) // pair_count:(pair + 1) * len(window) // pair_count]
            for value in ripples["mean"][2 * pair:2 * pair + 2]:
                assert abs(value - sum(part) / len(part)) < 0.01
        # No more than the last fifty.
        for sample_count in range(18000, 72000, 9000):
            run.show(sample_count)
        run.wait_until(lambda: detections("spikes")["count"] == 50, "fifty detections")


def test_panel_belongs_to_the_channel_whose_number_was_clicked():
    with stand_in_run(samples(channels=4), samples(name="other", channels=4)) as run:
        run.start()
        run.switch()
        run.show(5000)
        assert run.viewer()["channel_panel"] is None
        rows_before = run.designer.target("viewer/rows/signal")
        open_panel_of(run, "signal", row=1)
        panel = run.viewer()["channel_panel"]
        assert (panel["signal"], panel["channel"]) == ("capture.signal", 1)
        assert run.designer.target("viewer/rows/signal").width < rows_before.width - 300
        open_panel_of(run, "other", row=3)
        panel = run.viewer()["channel_panel"]
        assert (panel["signal"], panel["channel"]) == ("capture.other", 3)
        # Hidden, the channel stays in its panel, where it can be shown again.
        run.designer.click("viewer/hide_channel")
        assert run.connection("other")["rows"] == [0, 1, 2]
        assert run.viewer()["channel_panel"]["channel"] == 3
        run.designer.click("viewer/hide_channel")
        assert run.connection("other")["rows"] == [0, 1, 2, 3]
        # A second click on its number closes it, and so does its key.
        open_panel_of(run, "other", row=3)
        assert run.viewer()["channel_panel"] is None
        open_panel_of(run, "other", row=0)
        run.designer.click("viewer/close_channel_panel")
        assert run.viewer()["channel_panel"] is None
        assert run.designer.target("viewer/rows/signal").width == rows_before.width


def test_still_picture_shows_the_detections_up_to_where_it_is():
    with stand_in_run(samples(channels=1, tones=[[10, 30]]), events(channels=1)) as run:
        run.start()
        run.switch()
        for sample_count in range(5000, 35000, 5000):
            run.show(sample_count)
        show_on(run, "spikes", "signal")
        open_panel_of(run, "signal", row=0)

        def count():
            return run.viewer()["channel_panel"]["detections"]["spikes"]["count"]

        # The one at sample 0 has no samples before it.
        run.wait_until(lambda: count() == 29, "every detection")
        run.designer.click("viewer/freeze")
        rows = run.designer.target("viewer/rows/signal")
        run.designer.start_drag("viewer/rows/signal", across=0.3)
        run.designer.drag_to((rows.right - 20.0, rows.top + 20.0))
        run.designer.drop()
        run.designer.move_to(OUTSIDE_THE_ROWS)
        seconds_back = run.viewer()["seconds_back"]
        assert 0.3 < seconds_back < 1
        # Those whose 2 ms after them are in view or before.
        last = 29999 - round(seconds_back * RATE) - 20
        run.wait_until(lambda: count() == last // SAMPLES_PER_SPIKE, "those up to the view")


# ------------------------------------------------------------------ the next start


def test_what_the_user_set_for_a_pipeline_is_there_at_its_next_start():
    connections = (samples(channels=4), samples(name="other", channels=4), events(channels=4))
    folder = new_folder()
    with tempfile.TemporaryDirectory() as home:
        with stand_in_run(*connections, home=home, folder=folder) as run:
            run.start()
            run.switch()
            run.show(3500)
            show_on(run, "spikes", "other")
            write_channels(run, "channel_order", "3-0", name="other")
            write_channels(run, "hidden_channels", "1", name="signal")
            write_band(run, "60", "125", name="other")
            assert run.connection("other")["filter"] == "filtered for the picture: 60 to 125 Hz"
            open_panel_of(run, "other", row=0)
            run.set_slider("time_around/spikes", across=0.5)
            milliseconds = run.viewer()["channel_panel"]["detections"]["spikes"]["milliseconds"]
            assert milliseconds > 10
            run.designer.click("viewer/events_on_traces")
            run.designer.frames(3)
        remembered = Path(home) / "falcon" / ".config" / "ui_state.txt"
        assert f"viewer_channel_order {folder}/capture.other: 3-0" in remembered.read_text()
        assert f"viewer_picture_band {folder}/capture.other: 60-125" in remembered.read_text()
        with stand_in_run(*connections, home=home, folder=folder) as run:
            run.start()
            run.switch()
            run.show(3500)
            assert run.connection("spikes")["shown_on"] == "capture.other"
            assert run.connection("other")["rows"] == [3, 2, 1, 0]
            assert run.connection("spikes")["rows"] == [3, 2, 1, 0]
            assert run.connection("signal")["rows"] == [0, 2, 3]
            assert not run.viewer()["is_showing_events_on_traces"]
            # A picture that was filtered yesterday could be taken for what was recorded.
            assert run.connection("other")["filter"] == ""
            # Its numbers are there for a click, though.
            switch_filter(run, "band", name="other")
            assert run.connection("other")["filter"] == "filtered for the picture: 60 to 125 Hz"
            open_panel_of(run, "other", row=0)
            panel = run.viewer()["channel_panel"]
            assert abs(panel["detections"]["spikes"]["milliseconds"] / milliseconds - 1) < 1e-5
            show_on(run, "spikes", "none")
            write_channels(run, "hidden_channels", "", name="signal")
            run.designer.frames(3)
        assert "viewer_signal_of_events" not in remembered.read_text()
        assert "viewer_hidden_channels" not in remembered.read_text()
        # Another pipeline has its own electrodes, whose bad channels are others.
        with stand_in_run(*connections, home=home) as run:
            run.start()
            run.switch()
            run.show(3500)
            assert run.connection("spikes")["shown_on"] is None
            assert run.connection("other")["rows"] == [0, 1, 2, 3]
