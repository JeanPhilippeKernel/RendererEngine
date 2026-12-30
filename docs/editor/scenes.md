# Scenes and authoring

Tetragrama provides the editor surface for working with scene content, including
an outliner, inspector, viewport, camera navigation, and the asset workflow.
The underlying engine uses ECS entities and components, and synchronizes scene
state to the renderer.

## Engine settings

Open **Settings** in the toolbar or **Tools → Engine Settings**. Settings opens
as a detachable panel in its own window when a window slot is available; it can
also be docked back into the editor through the Window menu. Grid and Sky changes
are scene settings and follow the normal scene save and undo workflow.
Renderer settings are project-wide. Choose **Renderer**, adjust the
anti-aliasing method and FXAA thresholds to preview them in the viewport.
Choose **Apply** to save them, or **Revert** to restore the saved values.
Closing the settings panel discards unapplied changes once any save finishes.
The renderer preview remains active when switching settings pages or dock tabs;
apply or revert the draft, or close Engine Settings to discard it. The project stores
applied choices in `Settings/Renderer.json` for the editor and cooked game.

## Viewport lighting

The viewport's **Lit** menu switches between Lit and Unlit. Lit uses scene
lighting; Unlit displays material base colors without lighting or cast shadows.
This is a viewport preference and does not modify the scene or its materials.

The first directional light casts cascaded shadows in Lit view. The current
implementation uses four 2048-pixel maps and includes opaque and masked
casters. Shadow distance and caster extension are configurable in Renderer
settings, with defaults of 200 and 100 world units. Point and spot lights and
blended casters are not included; cascade count and resolution are fixed.

## Current boundary

Persistent, cross-machine scene documents are an active production program.
The repository deliberately keeps the current scene-serialization contract and
its remaining work visible rather than presenting a speculative file format as
complete user guidance.

Use the editor for the implemented workflow and treat generated `project.json`
as configuration owned by Zodiac Engine Hub. For a technical description of
scene ownership and ECS synchronization, see
[Engine architecture](../reference/architecture.md#ecs-and-simulation).

## Related material

- [Editor roadmap](../project/roadmap.md)
- [Scene serialization design](../design/future-plan/scene-serialization.md)
- [Editor play-mode design](../design/future-plan/editor-play-mode.md)
- [Editor selection design](../design/future-plan/editor-entity-selection.md)
