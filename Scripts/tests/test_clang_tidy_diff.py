import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


SCRIPT = Path(__file__).resolve().parents[1] / "ClangTidyDiff.py"
CONFIG = SCRIPT.parents[1] / ".clang-tidy"
TIDY = os.environ.get("ZENGINE_CLANG_TIDY") or shutil.which("clang-tidy-22") or shutil.which("clang-tidy")


class ClangTidyDiffTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="zengine-clang-tidy-test-")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.source = self.root / "ZEngine" / "sample.cpp"
        self.source.parent.mkdir()
        self.header = self.source.with_name("component.h")
        self.platform_source = self.source.with_name("platform.cpp")
        self.platform_source.write_text("int platform() { return 0; }\n", encoding="utf-8")
        self.header.write_text("#pragma once\nstruct Component { long long a; long long b; };\n", encoding="utf-8")
        self.source.write_text('#include "component.h"\nint untouched() { return 73; }\nint edited(int value) { return value; }\n', encoding="utf-8")
        shutil.copyfile(CONFIG, self.root / ".clang-tidy")
        subprocess.run(["git", "init", "-q"], cwd=self.root, check=True)
        subprocess.run(["git", "add", "."], cwd=self.root, check=True)
        subprocess.run(["git", "-c", "user.name=Test", "-c", "user.email=test@example.invalid", "commit", "-qm", "initial"], cwd=self.root, check=True)
        self.build = self.root / "build"
        self.build.mkdir()
        database = [{"directory": str(self.root), "file": str(self.source), "arguments": ["clang++", "-std=c++20", "-c", str(self.source)]}]
        (self.build / "compile_commands.json").write_text(json.dumps(database), encoding="utf-8")

    def run_check(self, *arguments):
        return subprocess.run([sys.executable, str(SCRIPT), "--base", "HEAD", "--build-dir", str(self.build), *arguments], cwd=self.root, text=True, capture_output=True)

    def test_missing_database_is_an_error(self):
        (self.build / "compile_commands.json").unlink()
        result = self.run_check()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("missing compilation database", result.stderr)

    def test_invalid_base_is_an_error(self):
        if not TIDY:
            self.skipTest("clang-tidy is unavailable")
        result = self.run_check("--clang-tidy", TIDY, "--base", "missing-ref")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("clang-tidy diff failed", result.stderr)

    @unittest.skipUnless(TIDY, "clang-tidy is unavailable")
    def test_malformed_database_is_an_error(self):
        (self.build / "compile_commands.json").write_text("{invalid", encoding="utf-8")
        result = self.run_check("--clang-tidy", TIDY)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("clang-tidy diff failed", result.stderr)

    @unittest.skipUnless(TIDY, "clang-tidy is unavailable")
    def test_untracked_cpp_requires_staging(self):
        (self.source.parent / "new.cpp").write_text("int f() { return 0; }\n", encoding="utf-8")
        result = self.run_check("--clang-tidy", TIDY)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Untracked C++ files are not analyzed", result.stderr)

    @unittest.skipUnless(TIDY, "clang-tidy is unavailable")
    def test_sources_missing_from_database_are_explicitly_skipped(self):
        self.platform_source.write_text("int platform() { return 59; }\n", encoding="utf-8")
        result = self.run_check("--clang-tidy", TIDY)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("Skipping ZEngine/platform.cpp", result.stderr)

    @unittest.skipUnless(TIDY, "clang-tidy is unavailable")
    def test_paths_with_spaces_do_not_silently_pass(self):
        path = self.source.parent / "component space.h"
        path.write_text("struct T { int value; };\n", encoding="utf-8")
        subprocess.run(["git", "add", "-N", str(path)], cwd=self.root, check=True)
        result = self.run_check("--clang-tidy", TIDY)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("whitespace or quotes", result.stderr)

    @unittest.skipUnless(TIDY, "clang-tidy is unavailable")
    def test_reports_changed_lines_and_fails_on_findings(self):
        self.source.write_text('#include "component.h"\nint untouched() { return 73; }\nint edited(int value) { if (value) return value + 59; return 0; }\n', encoding="utf-8")
        result = self.run_check("--clang-tidy", TIDY)
        output = result.stdout + result.stderr
        self.assertNotEqual(result.returncode, 0, output)
        self.assertIn("readability-braces-around-statements", output)
        self.assertIn("readability-magic-numbers", output)
        self.assertNotIn("73 is a magic number", output)

    @unittest.skipUnless(TIDY, "clang-tidy is unavailable")
    def test_header_only_padding_is_reported(self):
        self.header.write_text("#pragma once\nstruct Component { char a; long long b; char c; };\n", encoding="utf-8")
        result = self.run_check("--clang-tidy", TIDY)
        output = result.stdout + result.stderr
        self.assertNotEqual(result.returncode, 0, output)
        self.assertIn("clang-analyzer-optin.performance.Padding", output)

    @unittest.skipUnless(TIDY, "clang-tidy is unavailable")
    def test_unavoidable_padding_is_not_reported(self):
        self.header.write_text("#pragma once\nstruct Component { char a; long long b; };\n", encoding="utf-8")
        result = self.run_check("--clang-tidy", TIDY)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    @unittest.skipUnless(TIDY, "clang-tidy is unavailable")
    def test_uninitialized_member_is_reported(self):
        self.source.write_text('#include "component.h"\nstruct Settings { int count; Settings() {} };\n', encoding="utf-8")
        result = self.run_check("--clang-tidy", TIDY)
        output = result.stdout + result.stderr
        self.assertNotEqual(result.returncode, 0, output)
        self.assertIn("cppcoreguidelines-pro-type-member-init", output)

    @unittest.skipUnless(TIDY, "clang-tidy is unavailable")
    def test_direct_memcpy_and_duplicate_branches_are_reported(self):
        self.source.write_text(
            'extern "C" void* memcpy(void*, const void*, decltype(sizeof(0)));\n'
            'void f(bool b, char* dst, const char* src) { if (b) { memcpy(dst, src, 2); } else { memcpy(dst, src, 2); } }\n',
            encoding="utf-8",
        )
        result = self.run_check("--clang-tidy", TIDY)
        output = result.stdout + result.stderr
        self.assertNotEqual(result.returncode, 0, output)
        self.assertIn("bugprone-unsafe-functions", output)
        self.assertIn("secure_memcpy", output)
        self.assertIn("bugprone-branch-clone", output)

    @unittest.skipUnless(TIDY, "clang-tidy is unavailable")
    def test_std_memcpy_is_reported_but_engine_helper_is_not(self):
        self.source.write_text(
            'extern "C" void* memcpy(void*, const void*, decltype(sizeof(0)));\n'
            'namespace std { using ::memcpy; }\n'
            'namespace ZEngine::Helpers { void secure_memcpy(void*, const void*); }\n'
            'void f(char* dst, const char* src) { std::memcpy(dst, src, 1); ZEngine::Helpers::secure_memcpy(dst, src); }\n',
            encoding="utf-8",
        )
        result = self.run_check("--clang-tidy", TIDY)
        output = result.stdout + result.stderr
        self.assertNotEqual(result.returncode, 0, output)
        self.assertEqual(output.count("[bugprone-unsafe-functions"), 1, output)

    @unittest.skipUnless(TIDY, "clang-tidy is unavailable")
    def test_documented_low_level_suppression_is_respected(self):
        self.source.write_text(
            'extern "C" void* memcpy(void*, const void*, decltype(sizeof(0)));\n'
            'void f(char* dst, const char* src) { memcpy(dst, src, 1); } // NOLINT(bugprone-unsafe-functions): bounds checked by caller.\n',
            encoding="utf-8",
        )
        result = self.run_check("--clang-tidy", TIDY)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    @unittest.skipUnless(TIDY, "clang-tidy is unavailable")
    def test_additional_compiler_arguments_are_forwarded(self):
        self.source.write_text("#ifndef ZENGINE_TIDY_FIXTURE\n#error missing fixture definition\n#endif\nint f() { return 0; }\n", encoding="utf-8")
        missing = self.run_check("--clang-tidy", TIDY)
        self.assertNotEqual(missing.returncode, 0)
        configured = self.run_check("--clang-tidy", TIDY, "--extra-arg=-DZENGINE_TIDY_FIXTURE=1")
        self.assertEqual(configured.returncode, 0, configured.stdout + configured.stderr)


if __name__ == "__main__":
    unittest.main()
