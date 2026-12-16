"""The picker that Falcon draws for an option that is a path: a key beside the option's field opens
it, and the file opened in it becomes the option's value, in quotes."""
import os
import time

from designer_driver import Designer

SECONDS_FOR_A_FOLDER = 5


def wait_for_target(designer, name):
    """The picker reads a folder beside the UI's thread, so what it holds shows a few frames on."""
    end = time.monotonic() + SECONDS_FOR_A_FOLDER
    while time.monotonic() < end:
        if designer.has_target(name):
            return designer.target(name)
        designer.frames(2)
    raise AssertionError(f"{name} never showed; named are: {sorted(designer.targets())}")


def file_path_of(designer, streamer):
    return designer.processors()[streamer]["options"]["file_path"]


def make_session(home):
    """A folder of recordings, as a user's might be."""
    session = home / "data" / "session1"
    session.mkdir(parents=True)
    for name in ("CSC1.ncs", "CSC2.ncs", "notes.txt", ".hidden.ncs"):
        (session / name).write_bytes(b"\0")
    (session / "tetrodes").mkdir()
    return session


def open_picker_of_streamer(designer):
    streamer = designer.add_processor("FileStreamer", core=0)
    designer.click(f"block/{streamer}/handle")
    designer.click("options_panel/pick/file_path")
    wait_for_target(designer, "file_picker/folder")
    return streamer


def go_up_to(designer, folder):
    """The key that goes up is greyed while a folder is read, so a click on it can do nothing."""
    end = time.monotonic() + SECONDS_FOR_A_FOLDER
    while designer.target("file_picker/folder").note != str(folder):
        assert time.monotonic() < end, f"the picker never went up to {folder}"
        designer.click("file_picker/up")


def go_to(designer, *folder_names):
    """From the home into the folders named. The picker opens in the pipeline's folder for an
    option that holds no path, ~/falcon/prototype_folder in a test."""
    for folder in (designer.home / "falcon", designer.home):
        go_up_to(designer, folder)
    for folder_name in folder_names:
        wait_for_target(designer, f"file_picker/entry/{folder_name}")
        designer.click(f"file_picker/entry/{folder_name}")


def double_click(designer, name):
    designer.click(name)
    designer.click_at(designer.target(name).point())


def write_ncs_file(path, *header_lines):
    """The 16 KiB header of a Neuralynx .ncs file, with no records after it."""
    header = "\r\n".join(("######## Neuralynx Data File Header", *header_lines, ""))
    path.write_bytes(header.encode().ljust(16384, b"\0"))


def options_after_picking(designer, *header_lines):
    """A FileStreamer's options before and after a file with this header is picked for it."""
    recordings = designer.home / "data"
    recordings.mkdir()
    write_ncs_file(recordings / "CSC1.ncs", *header_lines)
    streamer = open_picker_of_streamer(designer)
    before = designer.processors()[streamer]["options"]
    go_to(designer, "data")
    wait_for_target(designer, "file_picker/entry/CSC1.ncs")
    designer.click("file_picker/entry/CSC1.ncs")
    designer.click("file_picker/open")
    # The header is read beside the UI's thread.
    designer.frames(20)
    time.sleep(0.1)
    designer.frames(2)
    return before, designer.processors()[streamer]["options"]


def test_a_picked_files_header_sets_the_options_it_gives_a_value():
    with Designer() as designer:
        before, after = options_after_picking(
            designer, "-SamplingFrequency 32000", "-ADMaxValue 32767",
            "-ADBitVolts 0.000000305175781250000006", "-InputInverted False")
        assert before["sampling_rate"] == "32768"
        assert after["sampling_rate"] == "32000"
        assert float(after["ad_bit_volts"]) == 0.000000305175781250000006
        assert after["at_file_end"] == before["at_file_end"]


def test_an_option_the_picked_files_header_gives_no_value_stays():
    with Designer() as designer:
        before, after = options_after_picking(
            designer, "-SamplingFrequency 30000", "-ADBitVolts not a number")
        assert after["sampling_rate"] == "30000"
        assert after["ad_bit_volts"] == before["ad_bit_volts"]


def test_a_picked_file_without_a_header_sets_its_path_alone():
    with Designer() as designer:
        session = make_session(designer.home)
        streamer = open_picker_of_streamer(designer)
        before = designer.processors()[streamer]["options"]
        go_to(designer, "data", "session1")
        wait_for_target(designer, "file_picker/entry/CSC1.ncs")
        designer.click("file_picker/entry/CSC1.ncs")
        designer.click("file_picker/open")
        designer.frames(20)
        assert designer.processors()[streamer]["options"] == {
            **before, "file_path": f'"{session / "CSC1.ncs"}"'}


def test_a_file_path_option_has_a_key_to_the_picker_and_a_text_option_has_none():
    with Designer() as designer:
        streamer = designer.add_processor("FileStreamer", core=0)
        capture = designer.add_processor("Capture", core=1)
        designer.click(f"block/{streamer}/handle")
        assert designer.has_target("options_panel/pick/file_path")
        designer.click(f"block/{capture}/handle")
        assert designer.has_target("options_panel/input/file_name")
        assert not any(name.startswith("options_panel/pick/") for name in designer.targets())


def test_the_file_opened_becomes_the_options_value_as_an_absolute_path_in_quotes():
    with Designer() as designer:
        session = make_session(designer.home)
        streamer = open_picker_of_streamer(designer)
        go_to(designer, "data", "session1")
        wait_for_target(designer, "file_picker/entry/CSC2.ncs")
        assert designer.target("file_picker/folder").note == str(session)
        designer.click("file_picker/entry/CSC2.ncs")
        designer.click("file_picker/open")
        designer.frames(2)
        assert not designer.has_target("file_picker")
        assert file_path_of(designer, streamer) == f'"{session / "CSC2.ncs"}"'


def test_folders_come_first_and_hidden_entries_are_left_out():
    with Designer() as designer:
        make_session(designer.home)
        open_picker_of_streamer(designer)
        go_to(designer, "data", "session1")
        wait_for_target(designer, "file_picker/entry/CSC1.ncs")
        entries = {name.removeprefix("file_picker/entry/"): target
                   for name, target in designer.targets().items()
                   if name.startswith("file_picker/entry/")}
        assert set(entries) == {"tetrodes", "CSC1.ncs", "CSC2.ncs", "notes.txt"}
        listed = sorted(entries, key=lambda name: entries[name].top)
        assert listed == ["tetrodes", "CSC1.ncs", "CSC2.ncs", "notes.txt"]


def test_a_file_of_another_kind_is_listed_greyed_and_says_why():
    with Designer() as designer:
        make_session(designer.home)
        open_picker_of_streamer(designer)
        go_to(designer, "data", "session1")
        assert wait_for_target(designer, "file_picker/entry/notes.txt").note == "Not a .ncs file."
        assert designer.target("file_picker/entry/CSC1.ncs").note == ""
        assert designer.target("file_picker/entry/tetrodes").note == ""


def test_a_file_of_another_kind_cant_be_picked_by_click_double_click_or_enter():
    with Designer() as designer:
        make_session(designer.home)
        streamer = open_picker_of_streamer(designer)
        before = file_path_of(designer, streamer)
        go_to(designer, "data", "session1")
        wait_for_target(designer, "file_picker/entry/notes.txt")

        def assert_nothing_is_opened():
            designer.frames(2)
            assert designer.has_target("file_picker")
            assert file_path_of(designer, streamer) == before

        designer.click("file_picker/entry/notes.txt")
        designer.click("file_picker/open")
        assert_nothing_is_opened()
        designer.key("Enter")
        assert_nothing_is_opened()
        double_click(designer, "file_picker/entry/notes.txt")
        assert_nothing_is_opened()


def test_a_click_on_a_file_of_another_kind_leaves_the_picked_file_picked():
    with Designer() as designer:
        session = make_session(designer.home)
        streamer = open_picker_of_streamer(designer)
        go_to(designer, "data", "session1")
        wait_for_target(designer, "file_picker/entry/CSC1.ncs")
        designer.click("file_picker/entry/CSC1.ncs")
        designer.click("file_picker/entry/notes.txt")
        designer.key("Enter")
        assert not designer.has_target("file_picker")
        assert file_path_of(designer, streamer) == f'"{session / "CSC1.ncs"}"'


def test_a_double_click_opens_a_file_whose_kind_is_in_capitals():
    with Designer() as designer:
        session = make_session(designer.home)
        (session / "CSC3.NCS").write_bytes(b"\0")
        streamer = open_picker_of_streamer(designer)
        go_to(designer, "data", "session1")
        assert wait_for_target(designer, "file_picker/entry/CSC3.NCS").note == ""
        double_click(designer, "file_picker/entry/CSC3.NCS")
        assert not designer.has_target("file_picker")
        assert file_path_of(designer, streamer) == f'"{session / "CSC3.NCS"}"'


def test_a_double_click_on_a_folder_opens_no_file_in_it():
    with Designer() as designer:
        (designer.home / "data").mkdir()
        (designer.home / "data" / "CSC1.ncs").write_bytes(b"\0")
        streamer = open_picker_of_streamer(designer)
        before = file_path_of(designer, streamer)
        go_to(designer)
        folder = wait_for_target(designer, "file_picker/entry/data")
        designer.click("file_picker/entry/data")
        file = wait_for_target(designer, "file_picker/entry/CSC1.ncs")
        assert file.top == folder.top
        designer.click_at(folder.point())
        assert designer.has_target("file_picker")
        assert file_path_of(designer, streamer) == before


def test_a_name_that_only_holds_the_kind_is_of_another_kind():
    with Designer() as designer:
        session = make_session(designer.home)
        for name in ("CSC4.ncs.bak", "CSC5ncs"):
            (session / name).write_bytes(b"\0")
        open_picker_of_streamer(designer)
        go_to(designer, "data", "session1")
        assert wait_for_target(designer, "file_picker/entry/CSC4.ncs.bak").note == "Not a .ncs file."
        assert designer.target("file_picker/entry/CSC5ncs").note == "Not a .ncs file."


def test_an_option_that_holds_no_path_opens_the_picker_in_the_pipelines_folder():
    with Designer() as designer:
        open_picker_of_streamer(designer)
        pipeline_folder = designer.home / "falcon" / "prototype_folder"
        assert designer.target("file_picker/folder").note == str(pipeline_folder)
        wait_for_target(designer, "file_picker/entry/pipeline.cpp")


def test_open_does_nothing_until_a_file_is_picked():
    with Designer() as designer:
        streamer = open_picker_of_streamer(designer)
        before = file_path_of(designer, streamer)
        designer.click("file_picker/open")
        designer.frames(2)
        assert designer.has_target("file_picker")
        assert file_path_of(designer, streamer) == before


def test_cancel_and_escape_close_the_picker_and_leave_the_value_and_the_selection():
    with Designer() as designer:
        make_session(designer.home)
        streamer = open_picker_of_streamer(designer)
        before = file_path_of(designer, streamer)
        go_to(designer, "data", "session1")
        designer.click("file_picker/entry/CSC1.ncs")
        designer.click("file_picker/cancel")
        designer.frames(2)
        assert not designer.has_target("file_picker")
        assert file_path_of(designer, streamer) == before

        designer.click("options_panel/pick/file_path")
        wait_for_target(designer, "file_picker/folder")
        designer.key("Escape")
        designer.frames(2)
        assert not designer.has_target("file_picker")
        assert file_path_of(designer, streamer) == before
        # Escape in the picker is the picker's: the processor's options stay open.
        assert designer.state()["selected"] == streamer


def test_the_picker_opens_in_the_folder_of_the_path_the_option_holds():
    with Designer() as designer:
        session = make_session(designer.home)
        streamer = designer.add_processor("FileStreamer", core=0)
        designer.click(f"block/{streamer}/handle")
        designer.click("options_panel/input/file_path", across=0.25)
        designer.key("Ctrl+A")
        designer.type_text(str(session / "CSC1.ncs"))
        designer.key("Enter")
        designer.click("options_panel/pick/file_path")
        wait_for_target(designer, "file_picker/entry/CSC1.ncs")
        assert designer.target("file_picker/folder").note == str(session)


def test_a_relative_path_starts_from_the_pipelines_folder():
    with Designer() as designer:
        pipeline_folder = designer.home / "falcon" / "prototype_folder"
        (pipeline_folder / "recordings").mkdir(parents=True)
        (pipeline_folder / "recordings" / "CSC1.ncs").write_bytes(b"\0")
        streamer = designer.add_processor("FileStreamer", core=0)
        designer.click(f"block/{streamer}/handle")
        designer.click("options_panel/input/file_path", across=0.25)
        designer.key("Ctrl+A")
        designer.type_text("recordings/CSC1.ncs")
        designer.key("Enter")
        designer.click("options_panel/pick/file_path")
        wait_for_target(designer, "file_picker/entry/CSC1.ncs")
        assert designer.target("file_picker/folder").note == str(pipeline_folder / "recordings")


def test_a_folder_that_cant_be_read_says_why():
    if os.geteuid() == 0:
        return  # root reads any folder
    with Designer() as designer:
        locked = designer.home / "locked"
        locked.mkdir()
        locked.chmod(0)
        try:
            open_picker_of_streamer(designer)
            go_to(designer, "locked")
            error = wait_for_target(designer, "file_picker/error")
            assert "ermission" in error.note
        finally:
            locked.chmod(0o700)


def test_a_quote_in_a_files_name_is_written_with_a_backslash():
    with Designer() as designer:
        folder = designer.home / "odd"
        folder.mkdir()
        (folder / 'say "hi".ncs').write_bytes(b"\0")
        streamer = open_picker_of_streamer(designer)
        go_to(designer, "odd")
        wait_for_target(designer, 'file_picker/entry/say "hi".ncs')
        designer.click('file_picker/entry/say "hi".ncs')
        designer.click("file_picker/open")
        designer.frames(2)
        assert file_path_of(designer, streamer) == '"' + str(folder) + '/say \\"hi\\".ncs"'
