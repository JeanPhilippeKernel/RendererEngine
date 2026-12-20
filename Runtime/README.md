# Editor-free runtime

`ZEngineRuntime` is a renderer-only executable linked to `zEngineLib`; it does
not link the Tetragrama editor. Configure with `-DZENGINE_BUILD_EDITOR=OFF` to
omit the editor and its Obelisk entry point from the build. Build the
`ZEngineRuntime` target. The build copies engine settings and compiled shaders
into `ZodiacEngine` next to the executable and refreshes them on subsequent builds.

Launch it with a cooked package and startup scene UUID:

```
ZEngineRuntime --cookedPackage /path/to/package --cookedScene <scene-uuid>
```

The scene must contain exactly one main camera, unless `--cookedCamera` selects
one explicitly. The stock runtime takes an already-cooked package and does not register systems,
so it remains renderer-only. A trusted native entry point can call
`ConfigureGameplay` before `Initialize` on either application to supply its
fixed-step systems. Standalone runs them only after publishing the cooked
world, and active runtime services receive the focused window's action snapshot.
The [opt-in Lua movement sample](../tests/scene/README.md) exercises this path
without adding Lua to the stock executable. General-purpose scripting, module
loading, and a shipping project export workflow are separate work. The macOS
Build Game prototype below packages the opt-in sample only.
The runtime shares the existing scene-loading memory profile, including the
arenas currently named for the editor.

To register the desktop Vulkan smoke test, configure with
`-DZENGINE_ENABLE_RUNTIME_DESKTOP_TESTS=ON`, build `ZEngineRuntime` and
`SceneCookProcess`, and run `ctest -R RuntimeDesktop --output-on-failure`.
The test requires a desktop GPU and Vulkan validation layer.

The `RuntimeCLI.StartupArguments` CTest checks command-line validation without
a desktop GPU. Build `ZEngineRuntime` before running it.

## Build Game prototype (macOS)

Configure with `BUILD_TESTING` and `ZENGINE_ENABLE_RUNTIME_DESKTOP_TESTS` enabled.
Build `SceneCookProcess` and `GameplayParityRuntime`. Save the project and close
the editor before exporting. Run this from the repository root, substituting
the paths for your build configuration:

```sh
python3 Scripts/build_game.py \
  --project /path/to/project.json \
  --cooker /path/to/build/ZEngine/tests/Debug/SceneCookProcess \
  --runtime /path/to/build/Runtime/Debug/GameplayParityRuntime \
  --vulkan-loader /path/to/build/_deps/vulkan-loader-build/loader/Debug/libvulkand.1.dylib \
  --output /path/to/new-game-directory
```

The command cooks the closure of the one `sceneList` entry with `isDefault: true`.
The project must use `workingSpace: "."`, a single common asset tree, and a
startup scene with a valid main camera. Other configured scenes are not exported.
Use the prepared [`level01` Lua sample](../tests/scene/README.md) to exercise the
goal and retry loop. The exporter leaves the source project alone and refuses to
overwrite an existing output. After success, run `Play.command` in the exported
directory. The folder can be moved as a unit; it holds the runtime binary, its
matching Vulkan loader, the cooked content, and engine assets. It does not
require the project or build tree at launch. The target machine still needs a
compatible installed Vulkan driver (such as MoltenVK) and a writable export
folder for logs. This is an ad-hoc-signed development export, not a notarized
macOS app or a cross-platform distribution package.
