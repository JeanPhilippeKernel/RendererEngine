# Scenes and authoring

Tetragrama provides the editor surface for working with scene content, including
an outliner, inspector, viewport, camera navigation, and the asset workflow.
The underlying engine uses ECS entities and components, and synchronizes scene
state to the renderer.

## Viewport lighting

The viewport's **Lit** menu switches between Lit and Unlit. Lit uses scene
lighting; Unlit displays material base colors without lighting or cast shadows.
This is a viewport preference and does not modify the scene or its materials.

The first directional light casts cascaded shadows in Lit view. The current
implementation covers 200 world units from the camera, uses four 1024-pixel
maps, and includes opaque and masked casters. Point and spot lights, blended
casters, and objects more than 100 units upstream of the visible cascade are
not included. Shadow quality and range are not yet configurable.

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
