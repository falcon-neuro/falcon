"""A stream: it follows from the options of the processor that starts it, its first and last
channel and its sampling rate, and is taken by the processors after it."""
from designer_driver import Designer


def stream_of(designer, processor):
    return designer.processors()[processor]["stream"]


def stream_taken_by(designer, processor):
    return designer.processors()[processor]["takes_stream"]


def replace_option_value(designer, option, text):
    # Left of the middle: a number box has its two step buttons at its right end.
    designer.click(f"options_panel/input/{option}", across=0.25)
    designer.key("Ctrl+A")
    designer.type_text(text)
    designer.key("Enter")


def test_processor_that_starts_a_stream_has_one_and_shows_it():
    with Designer() as designer:
        generator = designer.add_processor("SignalGenerator", core=0)
        assert stream_of(designer, generator) == {"channel_count": 32, "rate": 30000}
        block = designer.target(f"block/{generator}")
        line = designer.target(f"block/{generator}/stream")
        assert block.top < line.top and line.bottom < block.bottom

        designer.click(f"block/{generator}/stream")
        assert designer.state()["selected"] == generator
        for option in ("first_channel", "last_channel", "sampling_rate"):
            assert designer.has_target(f"options_panel/input/{option}")


def test_options_panel_has_no_stream_section_of_its_own():
    with Designer() as designer:
        generator = designer.add_processor("SignalGenerator", core=0)
        designer.click(f"block/{generator}/handle")
        assert not designer.has_target("options_panel/stream/channel_count")
        assert not designer.has_target("options_panel/stream/rate")


def test_processor_that_starts_no_stream_has_none():
    with Designer() as designer:
        detector = designer.add_processor("SpikeDetector", core=0)
        assert stream_of(designer, detector) is None
        assert not designer.has_target(f"block/{detector}/stream")


def test_stream_follows_from_the_channel_range_and_the_sampling_rate():
    with Designer() as designer:
        generator = designer.add_processor("SignalGenerator", core=0)
        designer.click(f"block/{generator}/handle")
        replace_option_value(designer, "first_channel", "16")
        replace_option_value(designer, "last_channel", "399")
        replace_option_value(designer, "sampling_rate", "24414.0625")
        assert stream_of(designer, generator) == {"channel_count": 384, "rate": 24414.0625}


def test_stream_is_unknown_while_its_options_make_none():
    with Designer() as designer:
        generator = designer.add_processor("SignalGenerator", core=0)
        designer.click(f"block/{generator}/handle")
        replace_option_value(designer, "last_channel", "-1")
        assert stream_of(designer, generator) is None
        assert designer.has_target(f"block/{generator}/stream")
        replace_option_value(designer, "last_channel", "0")
        assert stream_of(designer, generator) == {"channel_count": 1, "rate": 30000}
        replace_option_value(designer, "sampling_rate", "0")
        assert stream_of(designer, generator) is None


def test_hardware_input_with_a_fixed_rate_takes_it_from_its_options():
    with Designer() as designer:
        # The Ripple Neuromed extension isn't on every machine that builds the UI.
        if not designer.has_target("panel/RippleNeuromedInput"):
            return
        ripple_input = designer.add_processor("RippleNeuromedInput", core=0)
        assert stream_of(designer, ripple_input) == {"channel_count": 32, "rate": 30000}
        designer.click(f"block/{ripple_input}/handle")
        assert not designer.has_target("options_panel/input/sampling_rate")


def test_stream_is_taken_by_the_processors_after_the_one_that_starts_it():
    with Designer() as designer:
        generator = designer.add_processor("SignalGenerator", core=0)
        filtered = designer.add_processor("IirFilter", core=0)
        detector = designer.add_processor("SpikeDetector", core=0)
        assert stream_taken_by(designer, filtered) is None
        assert stream_taken_by(designer, detector) is None

        designer.connect((filtered, "output"), (detector, "input"))
        assert stream_taken_by(designer, detector) is None

        designer.connect((generator, "output"), (filtered, "input"))
        assert stream_taken_by(designer, filtered) == {"channel_count": 32, "rate": 30000}
        assert stream_taken_by(designer, detector) == {"channel_count": 32, "rate": 30000}

        designer.click(f"block/{generator}/handle")
        replace_option_value(designer, "last_channel", "63")
        assert stream_taken_by(designer, detector) == {"channel_count": 64, "rate": 30000}


def test_processor_takes_no_stream_from_what_starts_none():
    with Designer() as designer:
        generator = designer.add_processor("SignalGenerator", core=0)
        assert stream_taken_by(designer, generator) is None
