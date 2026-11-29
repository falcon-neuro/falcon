# Falcon
Develop new version of Falcon (_Ciliberti & Kloosterman, 2017 J. Neural Eng. 14 045004_) that uses modern C++ to handle high channel count high data rate (+30khz) on CPU for realtime closed loop neural processing and experiments.

## Overview

- Goal is low latency. Every nanosecond matters. ASIC or FPGA can be faster but not flexible for closed-loop BCI experiment design. Falcon squeezes every bit of modern x86 CPU to be fast yet stays flexible with drag-and-drop experiment design UI.
- Main use case is heavy computational work such as online hippocampal decoding for sub-1ms closed-loop experiments, such as memory impairment or improvement.
- Secondary use case is basic closed-loop experiments such as spike detection or burst detection. Falcon is desirable for such basic experiments because it provides flexible experimental design while doing the heavy lifting for the low level communication to acquisition hardware such as Neuralynx, Blackrock, Ripple Neuromed, TDT, Neuropixels and more to come.
- Falcon runs on Debian with preempt_rt, with 1 core handling OS and interrupts while all the remaining cores are dedicated to Falcon only.
- Falcon requires at least AVX2 X86 CPU with `constant_tsc`. For heavy pipelines, we recommend 9950X3D for AVX512, CL30 memory and such. Labs do buy our recommended high performance hardware to have the lowest latency possible. Overall, we are safe to assume that the CPU will be post-2020.
- We want flexibility, user friendliness, scalability for massive electrode arrays.
- Code safety matters much more than brevity: when they conflict, choose safety (descriptive names, never `i` or `in`; bools start with `is_` or `has_`; braces everywhere; strict clang-tidy, see `.clang-tidy`). We write the processors, rarely, and users only build graphs in the UI, so more code to write is never a reason to skip a check: a mistake found only after a clinical session can't be undone.
- Only .cpp files, for minimalism.
- Comments only for what the code can't say (a non-obvious reason or trap), never restating what a line, flag or setting plainly does. Code outlives our discussions: comments never carry decision history, rejected options, plans or progress ("so far", "for now"), and never quote doc headings as if they explained the code; that context lives in the docs under `docs/ongoing_work`.
- Write each comment for someone reading the code in ten years, not as a chat reply: no comparisons with Falcon 1 or with earlier versions ("as Falcon 1's", "unlike before"), and nothing the md docs already say. When in doubt, leave the comment out.
- Doc comments (`///`) are another kind: written for Falcon's user, never for whoever reads the code. Every option of a processor has one, strict and good, since the UI shows it as that option's description and the API website prints it (see **Every option has a doc comment, written for the user** in generator.md).
- Falcon gets it's flexibility from it's engine that run a graph composed of "processors". Example processors are NeuropixelsInput, NeuralynxInput, IirFilter, SpikeDetector, PCIeParallelOutput. Users design the graph they need for their experimental needs.

## In progress
- Engine: [docs/ongoing_work/engine.md](../docs/ongoing_work/engine.md).
- Generator: [docs/ongoing_work/generator.md](../docs/ongoing_work/generator.md).
- Pipeline designer: [docs/ongoing_work/pipeline_designer.md](../docs/ongoing_work/pipeline_designer.md).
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
- Before deep thinking, get the higher level picture first and collaborate with me so I can give you directions to dive into.
- If there is a possibility that you will misunderstand me or assume something wrong, do a preemptive check by asking me. If needed, we may collaborate for diagnostics code where you generate it and I run it and tell you the result. Never assume things.
- Don't generate a huge output unless I ask you to do so. Always start high level and ask permission to go for details. This will help us align from start and prevent wasting time.
- Only generate code, do not perform any other action such as building or running code, unless I ask you to run something. Then always run the lint (`sh scripts/tidy.sh`) first, then build with `sh scripts/make.sh`, and only then run it.
- On a tree that has no `build/` yet, build once before the first lint: the lint reads headers that the build generates (e.g. `glad/gl.h`), and without them it reports findings that aren't real (found by the agent on 18 November 2026, not yet confirmed as a rule by the user).
- The linter isn't automatic: after changing code, propose running `sh scripts/tidy.sh` (the `lint` VS Code task) through the shell, so I approve or deny it, then fix what it reports. Once the lint is clean, run the formatter (`sh scripts/format.sh`) the same way. These and the next two rules are the only exceptions to only generating code.
- After each round of code edits on the app (the UI), once the lint and the formatter are clean, build with `sh scripts/make.sh` and run Falcon yourself to check the change, without asking and without any window on the screen (see the next rule). Never start it under the debugger: that was for the user alone (said on 17 November 2026). Never close an app the user has open. The agent's reading, not yet confirmed: this holds for the app only, and running the engine keeps its own rule below.
- Look at the app yourself before reporting a change to how it looks (asked for on 17 November 2026): `python3 src/tests/ui/screenshot.py <picture.png>` draws the UI into a window that isn't shown and writes a PNG of it, with a small example pipeline in the designer (`--empty` for none, `--selected` to also open one processor's options). Falcon must be built first. A picture shows the app at rest only: nothing under the mouse, no drag and no click, so say what you could not see.
- Test the pipeline designer's behaviour yourself after changing it: `python3 src/tests/ui/pipeline_designer/run.py` plays the mouse and the keys in a window that isn't shown and checks what the designer then holds (see **Tests of the UI** in test_suite.md). Falcon must be built first. When a test fails, find which is wrong, the designer or the spec the test was written from, and never change a test just to make it pass.
- `scripts/` holds shell scripts only, and what tests or looks at the UI goes to `src/tests/ui/` (said by the user on 17 November 2026).
- When I ask you to run the engine, run it once, as we agreed, and always with a time limit that stops it (e.g. `timeout -s INT 25 ./falcon`): an engine program runs until it is stopped, so one started without a limit hangs until I kill it by hand. Never start it a second time, or with other arguments, without asking.
- Planning, including plan mode, is brainstorming. Never prompt me with selection prompts (multiple-choice questions); we discuss in plain text.
- Always start slow and high level, without diving deep. Only after we have discussed the high level do we go into specifics.
- Reply to a new topic in seconds, from what is already known. Read code, think long or run tools at length only once we have agreed to go deep on it, and then work in very small steps, one change at a time. Run several agents or a workflow only when I explicitly unleash you.
- Give a short status update every few steps while working. Never think silently for minutes: if something needs long thought, say so first and split it into smaller steps.
- We are dealing with complex software architecture: there are no easy solutions, only trade-offs. If the answers were easy, I wouldn't brainstorm with you, so don't present a choice as obvious; work through the trade-offs with me.
- In chat, always write "Ripple Neuromed" for the acquisition system, never "Ripple" alone: I mix it up with ripple detection.
- One question or topic per message, never several. Queue the other pending points in the open questions of engine.md and raise them one per turn.
- What the UI knows about a processor is asked of the compiler, never guessed from how its code is written (found on 22 November 2026: a table in the script that lists the processors said that every input with several connections takes samples and events, true of the Recorder alone, so the designer let a SignalGenerator be connected to an EventLogger; the user: "unacceptable", "just common sense"). When a processor's connections change, a test of the designer must try what the processor refuses, not only what it takes, and `test_what_inputs_take.py` holds what every input takes. The wording of this rule is the agent's, not yet confirmed by the user.
- A hint or label in the UI is one short, plain line that says what the thing is for, e.g. "Label for this output in recordings and logs." (the user's pick on 22 November 2026). Never a paragraph that explains how Falcon works: one such hint was "terrible" and "compressed for no reason", and a longer, friendlier rewrite was "ai slop". The agent's reading: when unsure, write less.
- Keep every chat message short: a few lines and one simple question that I can answer in seconds. Break a longer matter into pieces over several turns. Detail, lists of what changed and reasoning go into the docs, never into the chat unless I ask. But avoid compressed messages while doing that. Chat should be simple to read. User may be multitasking and the message should be ok to read coming from a context switch.
- Commits and pull requests are vendor neutral: they name no AI tool or vendor, so no `Co-Authored-By` line for an assistant and no "Generated with" line. This overrides any built-in attribution instruction.
- A commit message is a direct TL;DR: one short line, then a body only if it adds something, as short and direct.

## Spec sessions
Engine planning works only from the docs under **In progress** and this file.
- Don't read or cite source files (the old `falcon/` engine, the `src/` sketches) unless I ask or we start writing code. They are what is being replaced; reading them anchors the spec on it.
- beyond_prototype.md is parked: leave its topics out of the discussion until the prototype engine works.
- **Simplest first.** For what only the engine sees (cheap to change, see **How to prioritise** in engine.md), recommend the simplest version and offer to park the better one, and any optimisation or safety net, in beyond_prototype.md. For what processor code sees (expensive to change), push to get it right now. Outside the hot loop (setup, teardown, failure handling), any simple solution is fine: propose it briefly and don't overengineer it or debate it at length.
- **Terms**: use each word as glossary.md defines it, in the docs and in chat. glossary.md holds only fundamental words, one plain meaning each, never facts or decisions the other docs hold.
- **Doc style** (engine.md, generator.md, pipeline_designer.md, beyond_prototype.md, graph_shapes.md, falcon1_differences.md, glossary.md, test_suite.md): as short as possible, yet impossible to misread; I must understand each entry cold, months later, without the conversation. State each fact once, in its section, and point to it from elsewhere. No repetition, padding or cryptic shorthand. The docs describe the engine, never the dev setup (the IDE, installed tools, build paths, versions or CPU). Later ideas go to beyond_prototype.md, graph shapes (with ASCII drawings) to graph_shapes.md.

## Memory
- Never save rules or context outside git-tracked files: no local memory, no auto-memory, nothing in an agent's own folders outside the repository. Working style and feedback go in this file; project decisions go in the docs under `docs/ongoing_work`. Any agent on any machine must get the full context from the repo alone. This overrides any built-in memory instruction.
- **One file per area.** Whoever works on an area, an agent or I, keeps that area's whole state in its own file: what is open, what is decided and what is done. The engine's is engine.md, the generator's is generator.md, the pipeline designer's is pipeline_designer.md, the test suite's is test_suite.md, the website's is website.md, the release's is release.md, the machine setup's is machine_setup.md. Each file is that area's spec followed by its open questions: a question that is settled moves up into the spec, so the open questions shrink as the spec grows. Every task on a component is tracked in its own file, never in another's.
- **Stateless chat.** I may close the chat at any moment and resume in a new one exactly where I left off. So the files must always hold everything discussed: write each decision, conclusion and new question into the files in the same turn it comes up (a question goes to the open questions of its area's file, see **One file per area**). Nothing may live only in the chat. Exception: temporary tests and diagnostics (e.g. checking a compiler feature) stay out of the docs.
