"""A processor's name: made from its type at first, and the user's once one is typed in the head of
the options panel. A name that another processor has is refused."""
import tempfile

from designer_driver import Designer


def start_typing_processor_name(designer, text):
    """Types in the name's field and leaves the field being edited."""
    designer.click("options_panel/processor_name")
    designer.key("Ctrl+A")
    designer.type_text(text)


def type_processor_name(designer, text):
    start_typing_processor_name(designer, text)
    designer.key("Enter")


def test_name_typed_in_the_panel_becomes_the_name_of_the_processor():
    with Designer() as designer:
        detector = designer.add_processor("SpikeDetector", core=0)
        designer.click(f"block/{detector}/handle")
        type_processor_name(designer, "ripple_detector")
        assert set(designer.processors()) == {"ripple_detector"}
        assert designer.has_target("block/ripple_detector/handle")


def test_own_name_of_an_output_follows_the_new_name():
    with Designer() as designer:
        detector = designer.add_processor("SpikeDetector", core=0)
        designer.click(f"block/{detector}/handle")
        type_processor_name(designer, "ripple_detector")
        assert designer.processors()["ripple_detector"]["output_names"]["output"] == (
            "ripple_detector_output")


def test_name_takes_only_the_characters_of_a_name():
    with Designer() as designer:
        detector = designer.add_processor("SpikeDetector", core=0)
        designer.click(f"block/{detector}/handle")
        type_processor_name(designer, "my detector, 2nd!")
        assert set(designer.processors()) == {"mydetector2nd"}


def refusals_shown(designer):
    """The reasons for refusing the typed name that the panel shows under the field."""
    prefix = "options_panel/processor_name_refused/"
    return {target[len(prefix):] for target in designer.targets() if target.startswith(prefix)}


def test_text_that_starts_with_a_digit_is_refused_and_said_while_typed():
    with Designer() as designer:
        detector = designer.add_processor("SpikeDetector", core=0)
        designer.click(f"block/{detector}/handle")
        start_typing_processor_name(designer, "9lives")
        assert set(designer.processors()) == {detector}
        assert refusals_shown(designer) == {"starts_with_digit"}
        designer.key("Enter")
        assert set(designer.processors()) == {detector}
        assert refusals_shown(designer) == set()


def test_word_that_is_not_allowed_is_refused_and_said_while_typed():
    with Designer() as designer:
        detector = designer.add_processor("SpikeDetector", core=0)
        designer.click(f"block/{detector}/handle")
        for word in ["int", "class", "and", "my__name", "_Name"]:
            start_typing_processor_name(designer, word)
            assert set(designer.processors()) == {detector}
            assert refusals_shown(designer) == {"reserved_word"}
            designer.key("Enter")
            assert refusals_shown(designer) == set()


def test_empty_field_is_refused_and_said_while_typed():
    with Designer() as designer:
        detector = designer.add_processor("SpikeDetector", core=0)
        designer.click(f"block/{detector}/handle")
        designer.click("options_panel/processor_name")
        designer.key("Ctrl+A")
        designer.key("Backspace")
        assert set(designer.processors()) == {detector}
        assert refusals_shown(designer) == {"empty"}
        designer.type_text("ripple_detector")
        assert set(designer.processors()) == {"ripple_detector"}
        assert refusals_shown(designer) == set()


def test_name_of_another_processor_is_refused_and_said_while_typed():
    with Designer() as designer:
        first = designer.add_processor("SpikeDetector", core=0)
        second = designer.add_processor("SpikeDetector", core=0)
        designer.click(f"block/{second}/handle")
        assert refusals_shown(designer) == set()
        start_typing_processor_name(designer, first)
        assert set(designer.processors()) == {first, second}
        assert refusals_shown(designer) == {"taken"}
        designer.key("Enter")
        assert set(designer.processors()) == {first, second}
        assert refusals_shown(designer) == set()


def test_name_of_another_processor_is_refused_after_a_name_it_could_have():
    with Designer() as designer:
        first = designer.add_processor("SpikeDetector", core=0)
        second = designer.add_processor("SpikeDetector", core=0)
        designer.click(f"block/{second}/handle")
        start_typing_processor_name(designer, f"{first}x")
        assert set(designer.processors()) == {first, f"{first}x"}
        designer.key("Backspace")
        assert set(designer.processors()) == {first, f"{first}x"}
        assert refusals_shown(designer) == {"taken"}


def test_new_name_is_there_again_at_the_next_start():
    with tempfile.TemporaryDirectory() as home:
        with Designer(home=home) as designer:
            generator = designer.add_processor("SignalGenerator", core=0)
            detector = designer.add_processor("SpikeDetector", core=1)
            designer.connect((generator, "output"), (detector, "input"))
            designer.click(f"block/{detector}/handle")
            type_processor_name(designer, "ripple_detector")
            connections = designer.connections()
        with Designer(home=home) as designer:
            assert set(designer.processors()) == {generator, "ripple_detector"}
            assert designer.connections() == connections
