# Falcon
Develop new version of Falcon (_Ciliberti & Kloosterman, 2017 J. Neural Eng. 14 045004_) that uses modern C++ to handle high channel count high data rate (+30khz) on CPU for realtime closed loop neural processing and experiments.

## Overview
- Goal is low latency: every nanosecond matters. ASIC or FPGA can be faster but isn't flexible for closed-loop BCI experiment design. Falcon squeezes every bit of a modern x86 CPU yet stays flexible, with a drag-and-drop experiment design UI.
- Main use case: heavy computation such as online hippocampal decoding for sub-1 ms closed-loop experiments, e.g. memory impairment or improvement. Secondary: basic closed-loop experiments such as spike or burst detection, for which Falcon gives flexible experiment design and does the low-level communication with acquisition hardware (Neuralynx, Blackrock, Ripple Neuromed, TDT, Neuropixels and more to come).
- We want flexibility, user friendliness and scalability for massive electrode arrays.
- Falcon gets its flexibility from its engine, which runs a graph of "processors", e.g. NeuropixelsInput, NeuralynxInput, IirFilter, SpikeDetector, PCIeParallelOutput. Users design the graph their experiment needs.
- Falcon runs on Debian with preempt_rt: 1 core handles the OS and interrupts, all the others are Falcon's alone.
- Falcon requires at least an AVX2 x86 CPU with `constant_tsc`. For heavy pipelines we recommend a 9950X3D for AVX512, CL30 memory and such, and labs do buy it. Safe to assume a post-2020 CPU.
- Code safety matters much more than brevity: when they conflict, choose safety (descriptive names, never `i` or `in`; bools start with `is_` or `has_`; braces everywhere; strict clang-tidy, see `.clang-tidy`). We write the processors, rarely, and users only build graphs in the UI, so more code to write is never a reason to skip a check: a mistake found only after a clinical session can't be undone.
- Only .cpp files, for minimalism.
- Comments only for what the code can't say (a non-obvious reason or trap), written for someone reading the code in ten years. Never what a line, flag or setting plainly does; never decision history, rejected options, plans or progress ("so far", "for now"); never comparisons with Falcon 1 or earlier versions; never a doc heading quoted as if it explained the code; nothing the docs say. That context lives in `docs/ongoing_work`. When in doubt, leave the comment out.
- Doc comments (`///`) are another kind: written for Falcon's user, never for whoever reads the code. Every option of a processor has one, strict and good, since the UI shows it as that option's description and the API website prints it (see **Every option has a doc comment, written for the user** in generator.md).

## In progress
- Engine: [docs/ongoing_work/engine.md](../docs/ongoing_work/engine.md).
- Processors, one file each: [docs/ongoing_work/processors/](../docs/ongoing_work/processors/), e.g. `file_streamer.md`. engine.md keeps what every processor relies on.
- Generator: [docs/ongoing_work/generator.md](../docs/ongoing_work/generator.md).
- Pipeline designer: [docs/ongoing_work/pipeline_designer.md](../docs/ongoing_work/pipeline_designer.md).
- Ephys viewer: [docs/ongoing_work/ephys_viewer.md](../docs/ongoing_work/ephys_viewer.md).
- UI design (how the whole app looks): [docs/ongoing_work/ui_design.md](../docs/ongoing_work/ui_design.md).
- After the prototype: [docs/ongoing_work/beyond_prototype.md](../docs/ongoing_work/beyond_prototype.md).
- Graph shapes atlas: [docs/ongoing_work/graph_shapes.md](../docs/ongoing_work/graph_shapes.md).
- Differences from Falcon 1: [docs/ongoing_work/falcon1_differences.md](../docs/ongoing_work/falcon1_differences.md).
- Glossary: [docs/pages/glossary.md](../docs/pages/glossary.md), which is also the website's glossary page.
- Test suite: [docs/ongoing_work/test_suite.md](../docs/ongoing_work/test_suite.md).
- Website: [docs/ongoing_work/website.md](../docs/ongoing_work/website.md).
- Release (how Falcon is packed and installed): [docs/ongoing_work/release.md](../docs/ongoing_work/release.md).
- Assets (fonts, icons and their licences): [docs/ongoing_work/assets.md](../docs/ongoing_work/assets.md).
- Security: [docs/ongoing_work/security.md](../docs/ongoing_work/security.md).
- Machine setup (what Falcon changes in Debian to ready the machine for an experiment): [docs/ongoing_work/machine_setup.md](../docs/ongoing_work/machine_setup.md).

## Guidelines
- **High level first.** Start slow and high level, so I can give directions, and ask before going into details. Reply to a new topic in seconds, from what is already known. Read code, think long or run tools at length only once we have agreed to go deep, then work in very small steps, one change at a time. Run several agents or a workflow only when I explicitly unleash you.
- **Never assume.** If you might misunderstand me, ask first. If needed, you write diagnostics code, I run it and tell you the result.
- **Trade-offs.** Complex architecture has no easy answers, only trade-offs: never present a choice as obvious; work through it with me.
- **Chat.** Every message short and simple to read, also for me coming back from another task: a few lines, not compressed, and one question or topic that I can answer in seconds. Queue other pending points in the open questions of their area's file and raise them one per turn; break a longer matter into several turns. Detail, lists of what changed and reasoning go into the docs, not the chat, unless I ask. No selection prompts (multiple-choice questions), plan mode included: we discuss in plain text. Give a short status update every few steps; if something needs long thought, say so first and split it. Write "Ripple Neuromed" for the acquisition system, never "Ripple" alone, which I mix up with ripple detection.
- **Code, lint, build, run.** You write code, and run things only as follows. After changing code, run the lint (`sh scripts/tidy.sh`) through the shell, so I approve or deny it, and fix what it reports; then the formatter (`sh scripts/format.sh`), then the build (`sh scripts/make.sh`). On a tree without `build/`, build once before the first lint: the lint reads headers that the build generates (e.g. `glad/gl.h`). The app: once that is clean, build and run it yourself to check the change, without asking, never with a window on the screen, never under the debugger, and never close an app I have open. The engine: only when I ask, once, always with a time limit (e.g. `timeout -s INT 25 ./falcon`), since an engine program runs until it is stopped; never a second time, or with other arguments, without asking.
- **A pipeline of mine** lies in `~/falcon/<its name>/pipeline.cpp`, e.g. "playground" is `~/falcon/playground/`. To see whether it compiles, and why not: `sh scripts/build_pipeline_file.sh ~/falcon/<its name>/pipeline.cpp falcon_debug_pipeline`, which uses the app's flags and builds into `build/`, leaving my folder alone.
- **Look at the app** before reporting a change to how it looks: `python3 src/tests/ui/screenshot.py <picture.png>` draws the UI into a window that isn't shown and writes a PNG of it, with a small example pipeline in the designer (`--empty` for none, `--selected` to also open one processor's options, `--setup-left` to show the machine setup's panel, which a picture leaves out otherwise). A picture shows the app at rest only: nothing under the mouse, no drag and no click, so say what you couldn't see.
- **Test the pipeline designer** after changing it: `python3 src/tests/ui/pipeline_designer/run.py` plays the mouse and the keys in a window that isn't shown and checks what the designer then holds (see **Tests of the UI** in test_suite.md). The whole suite runs on every CPU, the isolated ones too, in about 10 s: run it after each change and before a commit, never while an experiment runs (`run.py <part of a test's name>` runs only some). When a test fails, find which is wrong, the designer or the spec the test was written from, and never change a test just to make it pass. When a processor's connections change, a test must try what the processor refuses, not only what it takes; `test_what_inputs_take.py` holds what every input takes.
- What the UI knows about a processor is asked of the compiler, never guessed from how its code is written.
- A hint or label in the UI is one short, plain line that says what the thing is for, e.g. "Label for this output in recordings and logs." Never a paragraph that explains how Falcon works. When unsure, write less.
- `scripts/` holds shell scripts only; what tests or looks at the UI goes to `src/tests/ui/`.
- Files tracked by git never hold a real username, machine name or home path, since the repository is public: write `<user>`, `/home/<user>/` or `~/` instead, also in examples and in saved program output.
- Commits and pull requests are vendor neutral: they name no AI tool or vendor, so no `Co-Authored-By` line for an assistant and no "Generated with" line. This overrides any built-in attribution instruction. A commit message is a direct TL;DR: one short line, then a body only if it adds something, as short and direct.

## Spec sessions
Engine planning works only from the docs under **In progress** and this file.
- Don't read or cite source files (the old `falcon/` engine, the `src/` sketches) unless I ask or we start writing code. They are what is being replaced; reading them anchors the spec on it.
- beyond_prototype.md is parked: leave its topics out of the discussion until the prototype engine works.
- **Simplest first.** For what only the engine sees (cheap to change, see **How to prioritise** in engine.md), recommend the simplest version and offer to park the better one, and any optimisation or safety net, in beyond_prototype.md. For what processor code sees (expensive to change), push to get it right now. Outside the hot loop (setup, teardown, failure handling), any simple solution is fine: propose it briefly and don't overengineer it or debate it at length.
- **Terms**: use each word as glossary.md defines it, in the docs and in chat. glossary.md holds only fundamental words, one plain meaning each, never facts or decisions the other docs hold.
- **Doc style** (every doc under `docs/ongoing_work` and glossary.md): as short as possible, yet impossible to misread; I must understand each entry cold, months later, without the conversation. State each fact once, in its section, and point to it from elsewhere. No repetition, padding or cryptic shorthand. The docs describe Falcon, never the dev setup (the IDE, installed tools, build paths, versions or CPU). Later ideas go to beyond_prototype.md, graph shapes (with ASCII drawings) to graph_shapes.md.

## Memory
- Never save rules or context outside git-tracked files: no local memory, no auto-memory, nothing in an agent's own folders outside the repository. Working style and feedback go in this file; project decisions go in the docs under `docs/ongoing_work`. Any agent on any machine must get the full context from the repo alone. This overrides any built-in memory instruction.
- **One file per area.** Whoever works on an area, an agent or I, keeps that area's whole state in its own file (see **In progress**): what is open, what is decided and what is done. Each file is that area's spec followed by its open questions: a question that is settled moves up into the spec, so the open questions shrink as the spec grows. Every task on a component is tracked in its own file, never in another's.
- **Stateless chat.** I may close the chat at any moment and resume in a new one exactly where I left off. So the files must always hold everything discussed: write each decision, conclusion and new question into its area's file in the same turn it comes up. Nothing may live only in the chat. Exception: temporary tests and diagnostics (e.g. checking a compiler feature) stay out of the docs.
- **Only what a future reader needs.** Write into the docs only what prevents a future reader's misunderstanding or misalignment: not small look tweaks, not the back-and-forth that led to a decision, not what the code already says.
