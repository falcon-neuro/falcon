"""An IirFilter's coefficients: one field in the options panel that holds them as the text of a
coefficients file, and that keeps a filter other than the one on the screen from being compiled
or run."""
import os
import time

from designer_driver import Designer
from test_compile import prototype_folder, wait_for_the_build
from test_file_picker import go_to, wait_for_target

FIELD = "options_panel/coefficients"
REFUSAL = "options_panel/coefficients_refused"
IMPORT_KEY = "options_panel/import_coefficients"
BEING_IMPORTED = "options_panel/coefficients_being_imported"
NOT_IMPORTED = "options_panel/coefficients_not_imported"

BESSEL_FILE = """##
# description = 4th order Bessel band-pass, 300 to 6000 Hz
# sampling_rate = 30000
# nstages = 2
##
0.175014382674721
1.0 2.0 1.0 1.0 -0.4116456379943422 0.1208387236075018
1.0 -2.0 1.0 1.0 -1.888701220483925 0.8929613419279413"""

BESSEL_OPTIONS = {
    "design_rate": "30000.0",
    "gain": "0.175014382674721",
    "sections": "{{.b0 = 1.0, .b1 = 2.0, .b2 = 1.0, .a1 = -0.4116456379943422, "
                ".a2 = 0.1208387236075018}, "
                "{.b0 = 1.0, .b1 = -2.0, .b2 = 1.0, .a1 = -1.888701220483925, "
                ".a2 = 0.8929613419279413}}",
}


def options_of(designer, processor):
    return designer.processors()[processor]["options"]


def text_of_field(designer):
    return designer.target(FIELD).note


def type_lines(designer, text):
    """Types a text of several lines into the coefficients field, in place of what it holds."""
    designer.click(FIELD)
    designer.key("Ctrl+A")
    designer.key("Delete")
    for line_index, line in enumerate(text.split("\n")):
        if line_index > 0:
            designer.key("Enter")
        if line:
            designer.type_text(line)


def add_filter_chain(designer):
    """A pipeline that compiles once its filter has coefficients, with the filter's options open."""
    generator = designer.add_processor("SignalGenerator", core=0)
    designer.close_options_panel()
    signal_filter = designer.add_processor("IirFilter", core=1)
    designer.close_options_panel()
    detector = designer.add_processor("SpikeDetector", core=1)
    designer.close_options_panel()
    logger = designer.add_processor("EventLogger", core=1)
    designer.close_options_panel()
    designer.connect((generator, "output"), (signal_filter, "input"))
    designer.connect((signal_filter, "output"), (detector, "input"))
    designer.connect((detector, "output"), (logger, "inputs"))
    designer.click(f"block/{signal_filter}/handle")
    return signal_filter


def test_filter_has_one_field_for_all_its_coefficients():
    with Designer() as designer:
        designer.add_processor("IirFilter", core=0)
        assert designer.has_target(FIELD)
        assert text_of_field(designer) == ""
        assert not designer.has_target(REFUSAL)
        for option in ("design_rate", "gain", "sections"):
            assert not designer.has_target(f"options_panel/input/{option}")


def test_coefficients_typed_as_a_file_become_the_options():
    with Designer() as designer:
        signal_filter = designer.add_processor("IirFilter", core=0)
        type_lines(designer, BESSEL_FILE)
        assert text_of_field(designer) == BESSEL_FILE
        assert not designer.has_target(REFUSAL)
        assert options_of(designer, signal_filter) == BESSEL_OPTIONS


def test_field_is_as_tall_as_its_text():
    with Designer() as designer:
        designer.add_processor("IirFilter", core=0)
        height_when_empty = designer.target(FIELD).height
        type_lines(designer, BESSEL_FILE)
        height_of_8_lines = designer.target(FIELD).height
        assert height_of_8_lines > height_when_empty
        designer.key("Enter")
        line_height = designer.target(FIELD).height - height_of_8_lines
        assert line_height > 0
        for _ in range(20):
            designer.key("Enter")
        assert abs(designer.target(FIELD).height - height_of_8_lines - 21 * line_height) < 1
        designer.key("Ctrl+A")
        designer.key("Delete")
        assert designer.target(FIELD).height == height_when_empty


def test_text_stays_as_it_was_typed_while_the_pipeline_is_open():
    with Designer() as designer:
        signal_filter = designer.add_processor("IirFilter", core=0)
        type_lines(designer, BESSEL_FILE)
        detector = designer.add_processor("SpikeDetector", core=0)
        designer.click(f"block/{detector}/handle")
        assert not designer.has_target(FIELD)
        designer.click(f"block/{signal_filter}/handle")
        assert text_of_field(designer) == BESSEL_FILE


def test_mistake_is_named_and_the_options_stay_what_they_were():
    with Designer() as designer:
        signal_filter = designer.add_processor("IirFilter", core=0)
        type_lines(designer, BESSEL_FILE)
        designer.key("Backspace")
        assert not designer.has_target(REFUSAL)  # a number less long is still a number
        options_before = options_of(designer, signal_filter)
        designer.key("Enter")
        designer.type_text("1.0 2.0")
        assert designer.target(REFUSAL).note == (
            "Line 9: a section must have 6 numbers, b0 b1 b2 a0 a1 a2, but this line has 2")
        assert options_of(designer, signal_filter) == options_before


def test_emptied_field_leaves_a_filter_without_coefficients():
    with Designer() as designer:
        signal_filter = designer.add_processor("IirFilter", core=0)
        type_lines(designer, BESSEL_FILE)
        designer.key("Ctrl+A")
        designer.key("Delete")
        assert text_of_field(designer) == ""
        assert not designer.has_target(REFUSAL)
        assert options_of(designer, signal_filter)["sections"] == "{}"


def test_nothing_is_compiled_while_the_text_has_a_mistake():
    with Designer() as designer:
        signal_filter = add_filter_chain(designer)
        type_lines(designer, BESSEL_FILE)
        designer.type_text(" 5")
        assert designer.has_target(REFUSAL)
        designer.click("top_bar/compile")
        designer.frames(5)
        assert designer.state()["build"]["state"] == "none"

        # The mistake counts just as much while the field isn't shown.
        designer.click(f"block/{signal_filter}/handle")
        designer.close_options_panel()
        designer.click("top_bar/compile")
        designer.frames(5)
        assert designer.state()["build"]["state"] == "none"

        designer.click(f"block/{signal_filter}/remove")
        designer.click("top_bar/compile")
        assert designer.state()["build"]["state"] != "none"


def test_compiled_pipeline_is_not_run_while_the_text_has_a_mistake():
    with Designer() as designer:
        add_filter_chain(designer)
        type_lines(designer, BESSEL_FILE)
        designer.click("top_bar/compile")
        assert wait_for_the_build(designer)["state"] == "succeeded"
        assert designer.state()["bar"] == "Compiled"

        designer.click(FIELD)
        designer.key("Ctrl+End")
        designer.type_text(" 5")
        assert designer.has_target(REFUSAL)
        assert designer.state()["bar"] == "Not compiled yet"
        designer.click("top_bar/run")
        designer.frames(5)
        assert designer.state()["run"]["state"] == "none"

        # With the mistake gone, the executable is the pipeline's again.
        designer.click(FIELD)
        designer.key("Ctrl+End")
        designer.key("Backspace")
        designer.key("Backspace")
        assert not designer.has_target(REFUSAL)
        assert designer.state()["bar"] == "Compiled"


def test_coefficients_are_there_again_after_a_restart_without_what_was_typed_around_them():
    with Designer() as designer:
        signal_filter = designer.add_processor("IirFilter", core=0)
        type_lines(designer, BESSEL_FILE)
        time.sleep(0.2)
        assert designer.state()["keeping_note"] == ""
        kept = (prototype_folder(designer) / "pipeline.cpp").read_text()
        assert "IirFilterOptions<2>{.design_rate = 30000.0, .gain = 0.175014382674721" in kept
        designer.close_falcon()
        with Designer(home=designer.home) as reopened:
            reopened.click(f"block/{signal_filter}/handle")
            assert text_of_field(reopened) == (
                "##\n# sampling_rate = 30000\n# nstages = 2\n##\n0.175014382674721\n"
                "1 2 1 1 -0.4116456379943422 0.1208387236075018\n"
                "1 -2 1 1 -1.888701220483925 0.8929613419279413\n")
            assert options_of(reopened, signal_filter) == BESSEL_OPTIONS


def test_text_with_a_mistake_is_said_not_to_be_saved():
    with Designer() as designer:
        signal_filter = designer.add_processor("IirFilter", core=0)
        type_lines(designer, BESSEL_FILE)
        designer.type_text(" 5")
        assert designer.state()["keeping_note"] == (
            f"Not saved: the coefficients of {signal_filter}.")
        designer.key("Backspace")
        designer.key("Backspace")
        assert designer.state()["keeping_note"] == ""


def pick_for_import(designer, file_name):
    """Opens a file of the home folder with the Import key of the filter whose options are open."""
    designer.click(IMPORT_KEY)
    wait_for_target(designer, "file_picker/folder")
    go_to(designer)
    wait_for_target(designer, f"file_picker/entry/{file_name}")
    designer.click(f"file_picker/entry/{file_name}")
    designer.click("file_picker/open")


def wait_until_imported(designer):
    """The file is read beside the UI's thread."""
    end = time.monotonic() + 5
    while designer.has_target(BEING_IMPORTED):
        assert time.monotonic() < end, "the file was never read"
        designer.frames(2)


def import_file(designer, file_name):
    pick_for_import(designer, file_name)
    wait_until_imported(designer)


def test_imported_file_fills_the_field_and_the_options():
    with Designer() as designer:
        (designer.home / "bessel.filter").write_text(BESSEL_FILE)
        signal_filter = designer.add_processor("IirFilter", core=0)
        import_file(designer, "bessel.filter")
        assert text_of_field(designer) == BESSEL_FILE
        assert not designer.has_target(REFUSAL)
        assert not designer.has_target(NOT_IMPORTED)
        assert options_of(designer, signal_filter) == BESSEL_OPTIONS


def test_imported_file_takes_the_place_of_what_the_field_held():
    with Designer() as designer:
        (designer.home / "bessel.filter").write_text(BESSEL_FILE)
        signal_filter = designer.add_processor("IirFilter", core=0)
        type_lines(designer, "# sampling_rate = 32000\n# nstages = 1\n1\n1 2 1 1 0 0\nwrong")
        assert designer.has_target(REFUSAL)
        import_file(designer, "bessel.filter")
        assert text_of_field(designer) == BESSEL_FILE
        assert not designer.has_target(REFUSAL)
        assert options_of(designer, signal_filter) == BESSEL_OPTIONS
        # The field is edited as before.
        designer.click(FIELD)
        designer.key("Ctrl+End")
        designer.type_text(" 5")
        assert text_of_field(designer) == BESSEL_FILE + " 5"


def test_file_written_on_windows_is_imported_with_plain_line_ends():
    with Designer() as designer:
        (designer.home / "bessel.txt").write_bytes(
            b"\xef\xbb\xbf" + BESSEL_FILE.replace("\n", "\r\n").encode())
        signal_filter = designer.add_processor("IirFilter", core=0)
        import_file(designer, "bessel.txt")
        assert text_of_field(designer) == BESSEL_FILE
        assert options_of(designer, signal_filter) == BESSEL_OPTIONS


def test_imported_file_with_a_mistake_is_corrected_in_the_field():
    without_rate = BESSEL_FILE.replace("# sampling_rate = 30000\n", "")
    with Designer() as designer:
        (designer.home / "falcon1.filter").write_text(without_rate)
        signal_filter = designer.add_processor("IirFilter", core=0)
        import_file(designer, "falcon1.filter")
        assert text_of_field(designer) == without_rate
        assert designer.target(REFUSAL).note.startswith("The sampling rate is missing.")
        designer.click(FIELD)
        designer.key("Ctrl+Home")
        designer.type_text("# sampling_rate = 30000")
        designer.key("Enter")
        assert not designer.has_target(REFUSAL)
        assert options_of(designer, signal_filter) == BESSEL_OPTIONS


def test_file_that_cannot_be_used_leaves_the_field_as_it_was():
    with Designer() as designer:
        (designer.home / "recording.ncs").write_bytes(b"######## header\0\0\0")
        (designer.home / "large.txt").write_text("1 2 1 1 0 0\n" * 10000)
        (designer.home / "locked.filter").write_text(BESSEL_FILE)
        (designer.home / "locked.filter").chmod(0)
        signal_filter = designer.add_processor("IirFilter", core=0)
        type_lines(designer, BESSEL_FILE)
        for file_name, reason in (
                ("recording.ncs", "isn't a text file"),
                ("large.txt", "is too large for a coefficients file"),
                ("locked.filter", "can't be opened: Permission denied")):
            import_file(designer, file_name)
            assert designer.target(NOT_IMPORTED).note == f"Not imported: {file_name} {reason}."
            assert text_of_field(designer) == BESSEL_FILE
            assert not designer.has_target(REFUSAL)
            assert options_of(designer, signal_filter) == BESSEL_OPTIONS
        designer.click(FIELD)
        designer.key("Ctrl+End")
        designer.key("Enter")
        assert not designer.has_target(NOT_IMPORTED)


def test_cancelled_import_leaves_the_field_as_it_was():
    with Designer() as designer:
        designer.add_processor("IirFilter", core=0)
        type_lines(designer, BESSEL_FILE)
        designer.click(IMPORT_KEY)
        wait_for_target(designer, "file_picker/folder")
        designer.click("file_picker/cancel")
        assert text_of_field(designer) == BESSEL_FILE
        assert not designer.has_target(BEING_IMPORTED)
        assert not designer.has_target(NOT_IMPORTED)


def test_slowly_read_file_goes_to_the_filter_it_was_picked_for():
    with Designer() as designer:
        os.mkfifo(designer.home / "slow.filter")
        first_filter = designer.add_processor("IirFilter", core=0)
        pick_for_import(designer, "slow.filter")
        assert designer.has_target(BEING_IMPORTED)
        designer.click(FIELD)  # a field that has the keyboard takes the text all the same
        second_filter = designer.add_processor("IirFilter", core=1)
        assert not designer.has_target(BEING_IMPORTED)
        designer.click(f"block/{first_filter}/handle")
        designer.click(FIELD)
        (designer.home / "slow.filter").write_text(BESSEL_FILE)
        wait_until_imported(designer)
        assert text_of_field(designer) == BESSEL_FILE
        assert options_of(designer, first_filter) == BESSEL_OPTIONS
        assert options_of(designer, second_filter)["sections"] == "{}"


def test_text_typed_while_the_file_is_read_is_kept():
    with Designer() as designer:
        os.mkfifo(designer.home / "slow.filter")
        designer.add_processor("IirFilter", core=0)
        pick_for_import(designer, "slow.filter")
        designer.click(FIELD)
        designer.type_text("# typed")
        (designer.home / "slow.filter").write_text(BESSEL_FILE)
        wait_until_imported(designer)
        assert text_of_field(designer) == "# typed"
        assert designer.target(NOT_IMPORTED).note == (
            "Not imported: the coefficients were changed while slow.filter was being read.")
