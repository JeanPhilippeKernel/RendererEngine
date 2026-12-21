"""Exercise the PowerShell clang-tidy entry point without a full engine build."""

import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PWSH = shutil.which("pwsh")


@unittest.skipUnless(PWSH and os.name != "nt", "requires PowerShell and POSIX mock tools")
class ClangTidyEntrypointTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="tidy entry ")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.bin = self.root / "bin"
        self.bin.mkdir()
        self.log = self.root / "calls"
        self.tool("clang-tidy-22", 'echo "LLVM version 22.1.0"')
        self.tool("python3", 'printf "python\\n" >> "$TEST_LOG"\nprintf "<%s>\\n" "$@" >> "$TEST_LOG"\nexit "${TEST_PYTHON_EXIT:-0}"')
        self.tool("xcrun", 'printf "/SDK With Space\\n"')
        self.tool("ninja", 'exit 0')
        self.tool("cmake", '''printf "cmake\\n" >> "$TEST_LOG"
printf "<%s>\\n" "$@" >> "$TEST_LOG"
if [ "$1" = "--build" ]; then exit "${TEST_BUILD_EXIT:-0}"; fi
while [ "$#" -gt 0 ]; do
    if [ "$1" = "-B" ]; then mkdir -p "$2"; printf '[]' > "$2/compile_commands.json"; break; fi
    shift
done
exit 0''')
        self.env = os.environ.copy()
        self.env.update(PATH=f"{self.bin}{os.pathsep}{self.env['PATH']}", TEST_LOG=str(self.log))

    def tool(self, name, body):
        path = self.bin / name
        path.write_text("#!/bin/sh\n" + body + "\n")
        path.chmod(0o755)

    def invoke(self, platform="Darwin", architecture="arm64", builds=True, debug=True):
        script = '''param($shared, $helper, $root, $cmake, $platform, $architecture, $builds, $debug)
$ErrorActionPreference = 'Stop'
. $shared
. $helper
Invoke-ClangTidyAnalysis -Platform $platform -Root $root -Architecture $architecture -CMake $cmake -Base 'origin/develop' -RunBuilds ($builds -eq 'true') -DebugBuilt ($debug -eq 'true')
'''
        harness = self.root / "harness.ps1"
        harness.write_text(script)
        return subprocess.run(
            [PWSH, "-NoProfile", "-File", str(harness), str(ROOT / "Scripts/Shared.ps1"),
             str(ROOT / "Scripts/ClangTidy.ps1"),
             str(self.root), str(self.bin / "cmake"), platform, architecture,
             str(builds).lower(), str(debug).lower()],
            env=self.env, text=True, capture_output=True,
        )

    def calls(self):
        return self.log.read_text() if self.log.exists() else ""

    def test_mac_builds_ninja_database_and_passes_sdk_and_base(self):
        result = self.invoke()
        self.assertEqual(result.returncode, 0, result.stderr)
        calls = self.calls()
        self.assertIn("<Ninja>", calls)
        self.assertIn("<-DCMAKE_OSX_ARCHITECTURES=arm64>", calls)
        self.assertIn("<-DZENGINE_INSTALL_GIT_HOOKS=OFF>", calls)
        self.assertIn("<--build>", calls)
        self.assertIn("<--base>\n<origin/develop>", calls)
        self.assertIn("<--extra-arg=/SDK With Space/usr/include/c++/v1>", calls)

    def test_mac_x64_uses_x86_64(self):
        result = self.invoke(architecture="x64")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("<-DCMAKE_OSX_ARCHITECTURES=x86_64>", self.calls())

    def test_no_build_uses_existing_database(self):
        build = self.root / "Result.Darwin.arm64.ClangTidy.Debug"
        build.mkdir()
        (build / "compile_commands.json").write_text("[]")
        result = self.invoke(builds=False)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn("cmake\n", self.calls())
        self.assertIn("python\n", self.calls())

    def test_missing_database_fails_without_building(self):
        result = self.invoke(builds=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Missing compilation database", result.stderr)
        self.assertEqual(self.calls(), "")

    def test_linux_reuses_debug_database(self):
        build = self.root / "Result.Linux.x64.Debug"
        build.mkdir()
        (build / "compile_commands.json").write_text("[]")
        result = self.invoke(platform="Linux", architecture="x64")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn("cmake\n", self.calls())
        self.assertIn(f"<{build}>", self.calls())

    def test_linux_requires_debug_and_windows_is_explicitly_unsupported(self):
        result = self.invoke(platform="Linux", architecture="x64", debug=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("requires the Linux Debug build", result.stderr)
        result = self.invoke(platform="Windows", architecture="x64")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("supports Linux and macOS", result.stderr)

    def test_failed_build_and_findings_propagate(self):
        self.env["TEST_BUILD_EXIT"] = "7"
        result = self.invoke()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("build failed", result.stderr)
        self.assertNotIn("python\n", self.calls())
        self.env["TEST_BUILD_EXIT"] = "0"
        self.env["TEST_PYTHON_EXIT"] = "3"
        result = self.invoke()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("exit code 3", result.stderr)


if __name__ == "__main__":
    unittest.main()
