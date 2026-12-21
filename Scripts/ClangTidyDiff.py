#!/usr/bin/env python3
"""Run LLVM's clang-tidy-diff on changed engine C++ lines."""

import argparse
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

SOURCE_ROOTS = ("ZEngine", "Tetragrama", "Obelisk", "Runtime")
SOURCE_EXTENSIONS = {".cpp", ".cc", ".cxx"}
HEADER_EXTENSIONS = {".h", ".hpp"}


def source_paths(database, root):
    entries = json.loads(database.read_text(encoding="utf-8"))
    if not isinstance(entries, list):
        raise ValueError("compilation database must be an array")
    paths = set()
    for entry in entries:
        directory = Path(entry["directory"])
        if not directory.is_absolute():
            directory = root / directory
        source = Path(entry["file"])
        paths.add((source if source.is_absolute() else directory / source).resolve())
    return paths


def git_paths(root, command):
    output = subprocess.check_output(["git", *command, "-z", "--", *SOURCE_ROOTS], cwd=root)
    return [os.fsdecode(path) for path in output.split(b"\0") if path]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", required=True, help="Git base ref; changes since its merge base are checked")
    parser.add_argument("--build-dir", required=True, type=Path, help="CMake build directory containing compile_commands.json")
    parser.add_argument("--clang-tidy", default="clang-tidy-22", help="Clang-tidy executable (LLVM 22)")
    parser.add_argument("--tidy-diff", type=Path, help="Path to LLVM's clang-tidy-diff.py")
    parser.add_argument("--extra-arg", action="append", default=[], help="Additional compiler argument; repeat as needed")
    parser.add_argument("--jobs", type=int, default=2, help="Maximum concurrent analysis processes")
    parser.add_argument("--timeout", type=int, default=180, help="Timeout per analyzed file, in seconds")
    args = parser.parse_args()

    if args.jobs < 1 or args.timeout < 1:
        parser.error("--jobs and --timeout must be positive")
    build = args.build_dir.resolve()
    if not (build / "compile_commands.json").is_file():
        parser.error(f"missing compilation database: {build / 'compile_commands.json'}")
    tidy = shutil.which(args.clang_tidy)
    if not tidy:
        parser.error(f"clang-tidy executable not found: {args.clang_tidy}")
    tidy_diff = args.tidy_diff or Path(tidy).resolve().parent.parent / "share/clang/clang-tidy-diff.py"
    if not tidy_diff.is_file():
        parser.error(f"clang-tidy-diff.py not found: {tidy_diff}; use --tidy-diff to specify it")

    try:
        root = Path(subprocess.check_output(["git", "rev-parse", "--show-toplevel"], text=True).strip())
        base = subprocess.check_output(["git", "merge-base", args.base, "HEAD"], cwd=root, text=True).strip()
        untracked = [path for path in git_paths(root, ["ls-files", "--others", "--exclude-standard"]) if Path(path).suffix.lower() in SOURCE_EXTENSIONS | HEADER_EXTENSIONS]
        if untracked:
            print("Untracked C++ files are not analyzed; stage them or use git add -N:", file=sys.stderr)
            for path in untracked:
                print(f"  {path}", file=sys.stderr)
            return 2
        compiled = source_paths(build / "compile_commands.json", root)
        changed = git_paths(root, ["diff", "--no-ext-diff", "--no-renames", "--diff-filter=ACM", "--name-only", base])
        selected = []
        for path in changed:
            extension = Path(path).suffix.lower()
            if extension in HEADER_EXTENSIONS or (extension in SOURCE_EXTENSIONS and (root / path).resolve() in compiled):
                selected.append(path)
            elif extension in SOURCE_EXTENSIONS:
                print(f"Skipping {path}: no compilation command for this platform.", file=sys.stderr)
        if not selected:
            print("No changed C++ files with applicable compile commands or headers.")
            return 0
        if any(any(char.isspace() or char == '"' for char in path) for path in selected):
            print("LLVM's diff parser cannot reliably analyze paths containing whitespace or quotes.", file=sys.stderr)
            return 2
        diff = subprocess.check_output(
            ["git", "-c", "core.quotePath=false", "diff", "--no-ext-diff", "--no-textconv", "--no-color", "--no-renames", "--unified=0", base, "--", *selected],
            cwd=root,
        )
        command = [
            sys.executable, str(tidy_diff), "-p1", "-path", str(build),
            "-clang-tidy-binary", tidy, "-j", str(args.jobs), "-timeout", str(args.timeout),
            "-iregex", r"(ZEngine|Tetragrama|Obelisk|Runtime)/.*\.(cpp|cc|cxx|h|hpp)",
            "-warnings-as-errors", "*",
        ]
        command.extend(f"-extra-arg={argument}" for argument in args.extra_arg)
        return subprocess.run(command, cwd=root, input=diff, check=False).returncode
    except (KeyError, OSError, TypeError, ValueError, subprocess.CalledProcessError) as error:
        print(f"clang-tidy diff failed: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
