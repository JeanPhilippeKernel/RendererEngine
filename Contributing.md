
# Contributing to ZEngine

When contributing to this repository, please first discuss the change you wish to make via issue.

## Rules

**ZEngine** is built upon 2 rules:

1. You cannot add code that will slow down the rendering process
2. You cannot add code that will make things complex to use

### Performance

ZEngine is a 3D rendering engine. So every piece of code has to be scrutinized to look for potential bottlenecks or slow downs. Ultimately the goal is to render more with less resources.

## Commit Message Convention

ZEngine uses [Conventional Commits](https://www.conventionalcommits.org/en/v1.0.0/). Every commit message is linted on pull requests and drives automatic versioning — the type you choose determines how the version number is bumped.

### Format

```
<type>(<scope>): <subject>

[optional body]

[optional footer(s)]
```

- **type** — required, lowercase (see table below)
- **scope** — optional, lowercase, names the subsystem affected (e.g. `rendering`, `vulkan`, `camera`, `memory`, `ci`)
- **subject** — required, imperative mood, no trailing period, max 100 characters total for the header
- **body** — free prose; wrap at 72 characters; separate from subject with a blank line
- **footer** — key: value pairs; `BREAKING CHANGE: <description>` triggers a major version bump

### Types and version impact

| Type | When to use | Version bump |
|---|---|---|
| `feat` | A new feature visible to users or engine consumers | minor (`0.3.0` → `0.4.0`) |
| `fix` | A bug fix | patch (`0.3.0` → `0.3.1`) |
| `perf` | A performance improvement with no API change | patch |
| `refactor` | Code restructuring with no behaviour or API change | patch |
| `docs` | Documentation only | none |
| `style` | Formatting, whitespace — no logic change | none |
| `test` | Adding or correcting tests | none |
| `build` | Build system or external dependency changes | none |
| `ci` | CI/CD pipeline changes | none |
| `chore` | Maintenance tasks (e.g. release bumps) | none |
| `revert` | Reverts a previous commit | patch |

A `!` suffix on any type (e.g. `feat!:`) or a `BREAKING CHANGE:` footer triggers a **major** bump.

### Examples

```
feat(rendering): add indirect draw support for mesh batches
```

```
fix(vulkan): correct semaphore leak on swapchain recreation
```

```
perf(memory): replace per-frame heap alloc with arena in render loop
```

```
feat!: remove legacy OpenGL backend

BREAKING CHANGE: the OpenGL renderer has been removed. Vulkan is now
the only supported backend. Update your application startup code to
remove any OpenGL-specific initialisation.
```

```
refactor(camera): extract projection logic into CameraUtils

No behaviour change. Simplifies FlyCamera and OrbitCamera by sharing
the common frustum calculation.
```

### What happens if a commit message is wrong

A CI check (`commitlint`) runs on every pull request and will block the build if any commit in the PR branch does not follow the format. Fix the message with `git rebase -i` before requesting review.

## Clang-tidy

Use the existing build script to run LLVM 22's clang-tidy on changed C++ lines:

```powershell
./Scripts/BuildEngine.ps1 -Configurations Debug -RunClangFormat:$false -RunClangTidy
```

Install Python 3 and LLVM 22 (on Linux, `clang-tidy-22` and `clang-tools-22`;
on macOS, `brew install llvm@22 ninja`). The default comparison base is
`origin/develop`; use `-ClangTidyBase <ref>` to choose another base. Fetch the
base ref first if needed. The command exits unsuccessfully when analysis fails
or reports findings.

On Linux this uses the normal x64 Debug build and its compilation database.
On macOS, specify the host architecture, for example `-Architecture arm64`.
Xcode cannot export a compilation database, so the script also configures and
builds a separate Ninja Debug tree at `Result.Darwin.<architecture>.ClangTidy.Debug`.
This extra build takes time and disk space. To reuse an already built database,
add `-RunBuilds:$false`; the usual configuration step still runs, but neither
the engine nor the analysis tree is built. Generated headers must already exist
and the database must be current. `-RunClangFormat:$false` prevents the build
script's default formatting pass from modifying files.

The command compares tracked working-tree changes against the merge base. Stage
new files first, or use `git add -N` to include them without staging their
contents. It checks braces, member initialization, magic numbers, duplicated
branches, direct `memcpy`, and avoidable padding (even below LLVM's default
24-byte threshold). The `memcpy` diagnostic suggests the engine's checked
helper; verify the destination size because the APIs take different arguments.
For a justified low-level exception, use a targeted `NOLINT` with the reason.
The member-initialization check does not cover every aggregate or enum.
Preferences such as `Scope` and `FixedArray` are not enforced by these checks.

Diagnostics on unchanged lines are filtered out; this is not a full codebase
audit. C++ files without a compilation command for the current platform are
reported as skipped. LLVM's diff parser does not support paths containing
whitespace or quotes; the command fails explicitly for those paths. Header-only
changes use LLVM's inferred compile command, which may not represent every
translation unit or platform. The PowerShell integration currently supports
Linux and macOS; Windows developers can use the lower-level wrapper with a
separately prepared Ninja compilation database:

```sh
python3 Scripts/ClangTidyDiff.py --base origin/develop --build-dir <ninja-build-dir> --clang-tidy <llvm-22-clang-tidy>
```

The wrapper also accepts `--tidy-diff` for a non-default LLVM script location
and repeated `--extra-arg` options for compiler arguments. The PowerShell entry
point supplies the active Xcode SDK arguments on macOS.

The Linux Debug PR job runs this check as advisory, with a 15-minute limit, and
uploads its log as `clang-tidy-linux-debug`. Findings and analysis failures do
not currently block the build. Review magic-number and padding suggestions:
some constants express protocols or layouts, and field reordering can break ABI,
serialization or GPU layouts. No fixes are applied automatically.

## Local Setup

Git hooks are installed automatically the first time you run CMake. No manual steps required.

The `pre-push` hook runs clang-format on `ZEngine` and `Tetragrama` before every push, mirroring the CI check. It requires [PowerShell Core (`pwsh`)](https://github.com/PowerShell/PowerShell/releases) and LLVM `clang-format` (version 20–22). If `pwsh` is not found the hook prints a warning and lets the push through; CI will catch formatting issues instead.

## Release Process

ZEngine has two release tracks, both fully automated from commit messages.

### Stable releases (`main`)

Merges into `main` are picked up by Release Please, which opens a **Release PR** accumulating all changes since the last stable tag. When that PR is merged:

- `VERSION.txt` is bumped (`0.3.0` → `0.3.1` / `0.4.0` / `1.0.0`) based on commit types
- A tag `v0.3.1` is created
- A GitHub Release is published with build artifacts for all platforms

### Pre-releases (`develop`)

Pushes to `develop` follow the same process but produce rc versions:

- Release Please opens a **Pre-release PR** on `develop`
- When merged: `VERSION.txt` is set to e.g. `0.4.0-rc.1`, tag `v0.4.0-rc.1` is created
- A GitHub Pre-release is published (marked as pre-release in the GitHub UI)
- Each subsequent batch of commits increments the rc counter: `rc.1` → `rc.2` → …

### Promoting a pre-release to stable

Once `develop` is stable enough to ship:

1. Open a PR from `develop` → `main`
2. Merge it — Release Please on `main` sees all the accumulated `feat:`/`fix:` commits and opens a stable Release PR
3. Merge the Release PR → `v0.4.0` stable is tagged and published

The `ZENGINE_VERSION_PRERELEASE` macro in the generated `Core/version.h` will be non-empty on rc builds and empty on stable, so engine code can detect this at compile time.

## Pull Request Process

1. Make sure your modification is covered by the rules above and discussed in an issue first.

2. Update the README.md with details of changes to the interface, including new environment
   variables, exposed ports, useful file locations and container parameters.

3. You may merge the Pull Request once you have the sign-off of two other developers, or if you
   do not have permission to do that, you may request the second reviewer to merge it for you.

