# Project configuration

Zodiac Engine Hub generates the project configuration that ZEngine consumes at
startup. The engine receives it through the `--projectConfigFile` command-line
argument and carries the path into normal initialization.

## Ownership boundary

| Concern | Owner |
|---|---|
| Creating projects and generating `project.json` | Zodiac Engine Hub |
| Project-manager UI, registry, templates, and cache layout | Zodiac Engine Hub |
| Reading the supplied configuration during engine startup | ZEngine / Obelisk |
| Launching the editor with the configuration path | Zodiac Engine Hub or a developer launch configuration |

Do not hand-edit a Hub-generated `project.json` merely to change an engine
default. Changes to generated schema, defaults, or persistence belong to the
Hub. This keeps project creation and installed-engine selection consistent.

The editor owns the separate project file `Settings/Renderer.json`. Commit it
with the project so renderer choices travel to other machines. A missing file
uses defaults; if startup finds an invalid or unsupported file, renderer editing
is disabled, and project cooking fails until it is corrected. Build Game
captures the settings in its cooked manifest, so the standalone game does not
read the source project.
Use a compatible engine version on the other machine; older versions may not
understand newer renderer settings or cooked manifest versions.

```json
{
  "version": 1,
  "anti_aliasing": {
    "method": "fxaa",
    "fxaa": {"edge_threshold": 0.125, "minimum_edge_threshold": 0.03125}
  }
}
```

The available methods are `none`, `fxaa`, and `taa`. The FXAA thresholds must be
finite values from 0 to 1 and are retained while another method is selected.

For a Lua project, enable Lua gameplay in the Hub when creating the project or
in **Project Info → Gameplay** before reopening it. The Hub persists the optional
top-level `"enableLuaGameplay": true` flag without changing the launch arguments.
Projects without the flag do not install the Lua backend. Select an entity with
a Transform, open **Details → Add Component**, and either choose a script by
its component name or create one with **Create & Attach Lua Script**. You can
also drag a script from `Assets/Gameplay` to the drop target in Details. Save
the scene to persist the attachment and its per-Actor values.

During editor Play, a single valid main scene camera supplies the game view. If
none is available, Play keeps the editor camera and shows a fallback notice.
This is an editor convenience: Zodiac does not yet provide Unreal-style player
controllers, possessed pawns, or Player Start spawning. The standalone runtime
still requires a valid main camera (or an explicitly selected camera).

For a script written outside the editor, start the `.lua` file with a component
declaration. The `name` is a stable ID; renaming the file does not change it.
Plain Lua files without the header are not attachable components.

```lua
--[[zengine-component
{
  "name": "pickup",
  "actor_refs": ["collector"],
  "number_params": { "points": { "default": 10, "min": 0, "max": 100 } }
}
]]
return {
    on_create = function(self)
        log.info("Pickup ready")
    end,
    on_fixed_update = function(self, dt)
        local collector = self.references.collector
        if collector then
            -- Use the collector Actor and self.fields.points here.
        end
    end,
}
```

The editor preserves the script's UUID sidecar and synchronizes
`Assets/Gameplay/gameplay.zegameplay` on editor focus, opening the component
picker, saving the scene, and entering Play. Keep the catalog and both UUID
sidecars with the project: standalone cooking reads the saved catalog snapshot.
The current runtime supports one script component per Actor. The pre-stability
declaration key is `actor_refs`; older `entity_refs` declarations must be updated.

## Integration requirements

When another launcher or a local IDE starts the engine:

- Pass the executable path and configuration path as distinct process arguments.
- Quote path arguments according to the host platform.
- Report missing executables, missing configuration, invalid configuration, and
  launch failures with actionable diagnostics.
- Preserve project data when a launch is cancelled or fails.

For the deeper design boundary, see
[Zodiac Engine Hub / Panzerfaust integration](../design/future-plan/panzerfaust.md).
