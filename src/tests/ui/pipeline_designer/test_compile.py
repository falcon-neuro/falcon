"""The Compile button: the graph written as pipeline.cpp and built beside the UI, how that went
shown in the bar at the bottom, and the pipeline loaded again when Falcon starts."""
import tempfile
import time

from designer_driver import Designer

# A build takes seconds; this is for one that hangs. Less than a run of Falcon may last.
SECONDS_FOR_A_BUILD = 150


def prototype_folder(designer):
    return designer.home / "falcon" / "prototype_folder"


def build_state(designer):
    return designer.state()["build"]


def wait_for_the_build(designer):
    end = time.monotonic() + SECONDS_FOR_A_BUILD
    while time.monotonic() < end:
        designer.frames(1)
        if build_state(designer)["state"] != "running":
            return build_state(designer)
        time.sleep(0.1)
    raise AssertionError("the build didn't end")


def generator_into_logger(designer, logger_core=2):
    """A SignalGenerator on core 0 drives an EventGenerator on core 1, whose events an EventLogger
    logs."""
    signal_generator = designer.add_processor("SignalGenerator", core=0)
    generator = designer.add_processor("EventGenerator", core=1)
    logger = designer.add_processor("EventLogger", core=logger_core)
    designer.connect((signal_generator, "output"), (generator, "input"))
    designer.connect((generator, "output"), (logger, "inputs"))
    return signal_generator, generator, logger


def test_nothing_is_compiled_at_first():
    with Designer() as designer:
        assert build_state(designer) == {"state": "none", "text": "", "problems": [],
                                         "is_panel_open": False, "is_raw_shown": False}
        assert designer.has_target("top_bar/compile")


def test_warning_in_the_bar_opens_and_closes_the_problems_panel():
    with Designer() as designer:
        assert not designer.has_target("problems_panel")
        designer.click("bottom_bar/warning")
        assert build_state(designer)["is_panel_open"] and designer.has_target("problems_panel")
        designer.click("bottom_bar/warning")
        assert not build_state(designer)["is_panel_open"]
        assert not designer.has_target("problems_panel")


def test_compile_builds_the_pipeline_into_its_folder_while_the_window_stays_usable():
    with Designer() as designer:
        generator_into_logger(designer)
        designer.click("top_bar/compile")
        assert build_state(designer)["state"] == "running"
        trigger = designer.add_processor("Trigger", core=1)
        assert trigger in designer.processors()

        assert wait_for_the_build(designer)["state"] == "succeeded"
        folder = prototype_folder(designer)
        # What was compiled is the graph as it stood at the click; the file holds it as it is now.
        compiled = (folder / ".last_compiled_pipeline.cpp").read_text()
        assert "EventGenerator<" in compiled and "Trigger<" not in compiled
        designer.frames(3)
        time.sleep(0.2)
        assert "Trigger<" in (folder / "pipeline.cpp").read_text()
        assert (folder / "pipeline").stat().st_size > 0


def test_compile_is_greyed_out_while_the_pipeline_is_compiled_and_unchanged():
    with Designer() as designer:
        generator_into_logger(designer)
        designer.click("top_bar/compile")
        assert wait_for_the_build(designer)["state"] == "succeeded"
        designer.click("top_bar/compile")
        designer.frames(3)
        assert build_state(designer)["state"] == "succeeded"

        # A change to the graph makes Compile usable again.
        designer.add_processor("Trigger", core=1)
        designer.click("top_bar/compile")
        assert build_state(designer)["state"] != "succeeded"
        wait_for_the_build(designer)


def test_pipeline_is_there_again_at_the_next_start():
    with tempfile.TemporaryDirectory() as home:
        with Designer(home=home) as designer:
            signal_generator, generator, logger = generator_into_logger(designer)
            designer.click("top_bar/compile")
            assert wait_for_the_build(designer)["state"] == "succeeded"
            connections = designer.connections()
        with Designer(home=home) as designer:
            assert set(designer.processors()) == {signal_generator, generator, logger}
            assert designer.connections() == connections


def test_graph_that_cannot_be_written_fails_and_its_problem_comes_up_by_itself():
    with Designer() as designer:
        first = designer.add_processor("RippleDetector", core=0)
        second = designer.add_processor("RippleDetector", core=0)
        designer.connect((first, "is_in_lockout"), (second, "is_detection_enabled"))
        designer.click("top_bar/compile")
        state = build_state(designer)
        assert state["state"] == "failed"
        assert len(state["problems"]) == 1
        problem = state["problems"][0]
        assert problem["title"] == "State values can't be compiled yet"
        assert "the writer doesn't write a connection of a state value" in problem["body"]
        assert problem["processor"] == second
        assert state["is_panel_open"] and designer.has_target("problems_panel/problem/0")

        # The panel is closed by its cross or by the warning, which also opens it again.
        designer.click("problems_panel/close")
        assert not build_state(designer)["is_panel_open"]
        designer.click("bottom_bar/warning")
        assert build_state(designer)["is_panel_open"]
        designer.click("bottom_bar/warning")
        assert not build_state(designer)["is_panel_open"]

        # A compilation that fails again brings the panel up again.
        designer.click("top_bar/compile")
        assert build_state(designer)["is_panel_open"]


def test_processor_that_needs_its_own_core_keeps_a_shared_core_from_compiling():
    with Designer() as designer:
        signal_generator, _, _ = generator_into_logger(designer, logger_core=0)
        designer.click("top_bar/compile")
        state = build_state(designer)
        assert state["state"] == "failed"
        assert state["problems"] == [{
            "title": f"{signal_generator} needs its own core",
            "body": f"Move {signal_generator} to a core of its own, or the other processors of core 0 to "
                    "other cores.",
            "place": "",
            "processor": "",
            "core": 0,
        }]
        assert state["is_panel_open"]


def test_every_processor_that_needs_its_own_core_is_refused_beside_another():
    # A designer each: the cores widen with their warnings, so a third would reach past the window.
    for processor_type in ["SignalGenerator", "NeuralynxInput", "RippleNeuromedInput",
                           "PCIeParallelOutput"]:
        with Designer() as designer:
            # The Ripple Neuromed extension isn't on every machine that builds the UI.
            if (processor_type == "RippleNeuromedInput"
                    and not designer.has_target("panel/RippleNeuromedInput")):
                continue
            designer.add_processor(processor_type, core=0)
            assert not designer.has_target("core/0/sharing_warning")
            designer.add_processor("Capture", core=0)
            assert designer.has_target("core/0/sharing_warning"), processor_type


def test_processors_that_dont_need_their_own_core_share_one():
    with Designer() as designer:
        designer.add_processor("EventGenerator", core=0)
        designer.add_processor("IirFilter", core=0)
        designer.add_processor("SpikeDetector", core=0)
        designer.add_processor("Trigger", core=0)
        designer.close_options_panel()
        designer.add_processor("Capture", core=0)
        assert not designer.has_target("core/0/sharing_warning")


def test_shared_core_is_shown_before_any_compilation_and_compiles_once_left():
    with Designer() as designer:
        _, _, logger = generator_into_logger(designer, logger_core=0)
        assert designer.has_target("core/0/sharing_warning")
        assert build_state(designer)["state"] == "none"
        designer.close_options_panel()
        designer.drag_to_drop_place(f"block/{logger}/handle", core=2)
        designer.drop()
        assert not designer.has_target("core/0/sharing_warning")
        assert not designer.has_target("core/2/sharing_warning")
        designer.click("top_bar/compile")
        assert wait_for_the_build(designer)["state"] == "succeeded"


def test_shared_core_is_still_kept():
    with Designer() as designer:
        generator_into_logger(designer, logger_core=0)
        designer.frames(3)
        time.sleep(0.2)
        kept = (prototype_folder(designer) / "pipeline.cpp").read_text()
        assert "EventGenerator<" in kept and "EventLogger<" in kept


def test_problem_of_the_designer_has_a_title_a_body_and_its_processor():
    with Designer() as designer:
        generator = designer.add_processor("SignalGenerator", core=0)
        designer.click("top_bar/compile")
        assert build_state(designer)["problems"] == [{
            "title": "An output isn't connected",
            "body": "its output output isn't connected to anything, and a SignalGenerator needs "
                    "it connected",
            "place": "",
            "processor": generator,
            "core": None,
        }]


def test_panel_at_the_right_is_made_wider_and_narrower_by_its_left_edge():
    with Designer() as designer:
        designer.click("bottom_bar/warning")
        width = designer.target("problems_panel").width
        edge = designer.target("right_panel_edge").point()

        designer.start_drag("right_panel_edge")
        designer.drag_to((edge[0] - 150, edge[1]))
        designer.drop()
        wider = designer.target("problems_panel").width
        assert abs(wider - (width + 150)) < 3

        # A processor's options show in the same panel, as wide as it was left.
        trigger = designer.add_processor("Trigger", core=0)
        designer.click(f"block/{trigger}/handle")
        assert abs(designer.target("options_panel").width - wider) < 3

        # It never gets narrower than it can be read.
        edge = designer.target("right_panel_edge").point()
        designer.start_drag("right_panel_edge")
        designer.drag_to((edge[0] + 900, edge[1]))
        designer.drop()
        assert abs(designer.target("options_panel").width - 240) < 3


def test_problems_and_a_processor_s_options_take_each_other_s_place():
    with Designer() as designer:
        capture = designer.add_processor("Capture", core=0)
        designer.click(f"block/{capture}/handle")
        assert designer.has_target("options_panel")

        designer.click("bottom_bar/warning")
        assert designer.has_target("problems_panel") and not designer.has_target("options_panel")
        assert designer.state()["selected"] is None

        designer.click(f"block/{capture}/handle")
        assert designer.has_target("options_panel") and not designer.has_target("problems_panel")
        assert not build_state(designer)["is_panel_open"]


def test_panel_goes_when_a_compilation_succeeds():
    with Designer() as designer:
        capture = designer.add_processor("Capture", core=0)
        designer.click("top_bar/compile")
        assert wait_for_the_build(designer)["state"] == "failed"
        designer.frames(2)
        assert build_state(designer)["is_panel_open"]

        generator = designer.add_processor("SignalGenerator", core=1)
        designer.connect((generator, "output"), (capture, "inputs"))
        designer.click("top_bar/compile")
        assert wait_for_the_build(designer)["state"] == "succeeded"
        designer.frames(2)
        assert not build_state(designer)["is_panel_open"]


def test_error_of_the_compiler_is_a_problem_in_the_processor_s_own_words():
    with Designer() as designer:
        capture = designer.add_processor("Capture", core=0)
        designer.click("top_bar/compile")
        state = wait_for_the_build(designer)
        assert state["state"] == "failed"
        assert not (prototype_folder(designer) / "pipeline").exists()
        problem = next(problem for problem in state["problems"]
                       if problem["title"] == "Capture needs at least one connection")
        assert problem["place"].startswith("capture.cpp, line ")
        # The error lies in the Capture's own file, and is this capture's all the same: the
        # compiler names the line of pipeline.cpp that it is required from.
        assert problem["processor"] == capture

        # The list is shown first; what the compiler wrote is one click away, and back.
        designer.frames(2)
        assert not build_state(designer)["is_raw_shown"]
        designer.click("problems_panel/raw")
        assert build_state(designer)["is_raw_shown"]
        assert not designer.has_target("problems_panel/problem/0")
        designer.click("problems_panel/raw")
        assert designer.has_target("problems_panel/problem/0")


def test_error_on_a_line_of_pipeline_cpp_is_a_problem_of_that_line_s_processor():
    with Designer() as designer:
        generator = designer.add_processor("SignalGenerator", core=0)
        fir_filter = designer.add_processor("FirFilter", core=1)
        capture = designer.add_processor("Capture", core=2)
        designer.connect((generator, "output"), (fir_filter, "input"))
        designer.connect((fir_filter, "output"), (capture, "inputs"))
        # A name that nothing in pipeline.cpp has.
        designer.click(f"block/{fir_filter}/handle")
        designer.click("options_panel/input/taps", across=0.25)
        designer.key("Ctrl+A")
        designer.type_text("{unknown_tap}")
        designer.key("Enter")
        designer.click("top_bar/compile")
        state = wait_for_the_build(designer)
        assert state["state"] == "failed"
        problem = next(problem for problem in state["problems"]
                       if "was not declared in this scope" in problem["title"])
        assert problem["place"].startswith("pipeline.cpp, line ")
        assert problem["processor"] == fir_filter
        assert all(problem["processor"] in (fir_filter, "") for problem in state["problems"])
        assert all(problem["processor"] != generator for problem in state["problems"])
