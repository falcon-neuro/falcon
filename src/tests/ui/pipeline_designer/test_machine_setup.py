"""The Machine setup panel at the right, which shows while a task of the machine's setup is left and
can't be closed then (see docs/ongoing_work/machine_setup.md).

Without FALCON_MACHINE_SET_UP, which the driver sets unless told otherwise, the test's home is a
new folder, which no `sudo` rule names, so Full machine access is left."""
import time

from designer_driver import Designer

# The check runs `sudo` beside the UI's thread, which takes a moment.
SECONDS_FOR_A_CHECK = 10


def machine_setup(designer):
    return designer.state()["machine_setup"]


def wait_for_the_check(designer):
    end = time.monotonic() + SECONDS_FOR_A_CHECK
    while time.monotonic() < end:
        designer.frames(1)
        if machine_setup(designer)["full_machine_access"] != "checking":
            designer.frames()
            return machine_setup(designer)["full_machine_access"]
        time.sleep(0.1)
    raise AssertionError("the check of full machine access didn't end")


def test_no_panel_and_no_key_once_the_machine_is_set_up():
    with Designer() as designer:
        assert wait_for_the_check(designer) == "done"
        assert not machine_setup(designer)["is_panel_open"]
        assert not designer.has_target("machine_setup_panel")
        assert not designer.has_target("bottom_bar/machine_setup")


def test_while_a_task_is_left_the_panel_is_open_from_the_start():
    with Designer(is_machine_set_up=False) as designer:
        assert wait_for_the_check(designer) == "not_done"
        assert machine_setup(designer)["is_panel_open"]
        assert designer.has_target("machine_setup_panel/full_machine_access/allow")
        assert not designer.has_target("machine_setup_panel/full_machine_access/done")


def test_while_a_task_is_left_the_panel_cant_be_closed():
    with Designer(is_machine_set_up=False) as designer:
        wait_for_the_check(designer)
        assert not designer.has_target("machine_setup_panel/close")
        assert not designer.has_target("bottom_bar/machine_setup")
        designer.key("Escape")
        assert machine_setup(designer)["is_panel_open"]


def test_while_a_task_is_left_the_panel_keeps_its_place():
    with Designer(is_machine_set_up=False) as designer:
        wait_for_the_check(designer)
        generator = designer.add_processor("EventGenerator", core=0)
        designer.click(f"block/{generator}/handle")
        assert designer.state()["selected"] == generator
        assert machine_setup(designer)["is_panel_open"]
        assert not designer.has_target("options_panel")
        designer.click("bottom_bar/warning")
        assert machine_setup(designer)["is_panel_open"]
        assert not designer.has_target("problems_panel")
