#!/usr/bin/env python3
"""Writes the command that compiles and links a pipeline, as the build's target falcon_pipeline is
compiled and linked, into a C++ file that the UI is compiled with: the UI then compiles each
pipeline itself, in a folder of its own, so that compiles can run at once.

The command is read from CMake's file API, which describes a target with every flag resolved, those
of the extensions' libraries too. The build's configuration asks for that description (see
CMakeLists.txt). The file is written again only when its text changes, so that the UI is compiled
again only then.

usage: write_pipeline_commands.py --reply <the file API's reply folder> --target <target>
                                  --output <file>
"""
import argparse
import json
import shlex
import sys
from pathlib import Path


def fail(message):
    sys.exit("write_pipeline_commands.py: " + message)


def read_json(path):
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        fail("can't read %s: %s" % (path, error))


def arguments():
    parser = argparse.ArgumentParser(usage=__doc__)
    parser.add_argument("--reply", type=Path, required=True)
    parser.add_argument("--target", required=True)
    parser.add_argument("--output", type=Path, required=True)
    return parser.parse_args()


def reply_of(reply_folder, kind):
    """The reply of one kind of object, e.g. codemodel-v2, from the newest index: CMake names each
    index by the time it was written, so the name that sorts last is the current one."""
    indexes = sorted(reply_folder.glob("index-*.json"))
    if not indexes:
        fail("CMake's file API left no reply in %s: configure the build again" % reply_folder)
    index = read_json(indexes[-1])
    reply = index.get("reply", {}).get(kind)
    if reply is None or "jsonFile" not in reply:
        fail("CMake's file API has no %s in %s: configure the build again" % (kind, indexes[-1]))
    return read_json(reply_folder / reply["jsonFile"])


def target_of(reply_folder, target_name):
    configurations = reply_of(reply_folder, "codemodel-v2").get("configurations", [])
    if len(configurations) != 1:
        fail("the build has %d configurations, where one is expected" % len(configurations))
    targets = [target for target in configurations[0].get("targets", []) if target.get("name") == target_name]
    if len(targets) != 1:
        fail("the build has %d targets named %s, where one is expected" % (len(targets), target_name))
    return read_json(reply_folder / targets[0]["jsonFile"])


def compiler_of(reply_folder):
    compilers = [toolchain.get("compiler", {}).get("path") for toolchain in reply_of(reply_folder, "toolchains-v1").get("toolchains", [])
                 if toolchain.get("language") == "CXX"]
    if len(compilers) != 1 or not compilers[0]:
        fail("the build names %d C++ compilers, where one is expected" % len(compilers))
    return compilers[0]


def split_fragment(fragment):
    """A fragment is written for a shell and may hold several flags, e.g. a build type's "-O3
    -DNDEBUG"; the UI starts the compiler with no shell in between, so it gets them apart."""
    try:
        return shlex.split(fragment)
    except ValueError as error:
        fail("can't split the flags %r: %s" % (fragment, error))


def commands_of(target):
    """The arguments that go before the pipeline's source and those that go after it."""
    compile_groups = target.get("compileGroups", [])
    if len(compile_groups) != 1 or compile_groups[0].get("language") != "CXX":
        fail("the target %s doesn't compile exactly one group of C++ sources" % target.get("name"))
    group = compile_groups[0]
    before_source = ["-D" + define["define"] for define in group.get("defines", [])]
    for include in group.get("includes", []):
        before_source += ["-isystem", include["path"]] if include.get("isSystem") else ["-I" + include["path"]]
    for fragment in group.get("compileCommandFragments", []):
        before_source += split_fragment(fragment["fragment"])

    link = target.get("link")
    if link is None or link.get("language") != "CXX":
        fail("the target %s isn't linked as C++" % target.get("name"))
    after_source = []
    for fragment in link.get("commandFragments", []):
        role = fragment.get("role")
        if role == "flags":
            before_source += split_fragment(fragment["fragment"])
        elif role in ("libraryPath", "libraries"):
            after_source += split_fragment(fragment["fragment"])
        else:
            fail("the target %s links with a fragment of an unknown role, %r" % (target.get("name"), role))
    return before_source, after_source


def literal(text):
    if "\n" in text:
        fail("a flag holds a line break: %r" % text)
    return '"' + text.replace("\\", "\\\\").replace('"', '\\"') + '"'


def array(name, texts):
    return ["inline constexpr std::array<const char*, %d> %s{{" % (len(texts), name)] + \
           ["    %s," % literal(text) for text in texts] + ["}};"]


def main():
    options = arguments()
    target = target_of(options.reply, options.target)
    before_source, after_source = commands_of(target)
    lines = ["// Written by src/ui/pipeline_designer/write_pipeline_commands.py from CMake's description of",
             "// the build's target %s when Falcon is built." % options.target,
             "// Not to be edited: change CMakeLists.txt, and build again.",
             "#pragma once",
             "#include <array>",
             "",
             "inline constexpr const char* PIPELINE_COMPILER = %s;" % literal(compiler_of(options.reply)),
             ""]
    lines += array("PIPELINE_ARGUMENTS_BEFORE_SOURCE", before_source)
    lines += [""]
    lines += array("PIPELINE_ARGUMENTS_AFTER_SOURCE", after_source)
    text = "\n".join(lines) + "\n"
    try:
        is_unchanged = options.output.read_text(encoding="utf-8") == text
    except OSError:
        is_unchanged = False
    if not is_unchanged:
        options.output.parent.mkdir(parents=True, exist_ok=True)
        options.output.write_text(text, encoding="utf-8")


if __name__ == "__main__":
    main()
