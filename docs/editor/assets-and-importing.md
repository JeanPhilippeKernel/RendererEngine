# Assets and importing

The editor's asset workflow is built on the virtual file system (VFS), the asset
registry, and importer-specific processing. The editor content browser and
importer panel are the user-facing entry points; the engine reference documents
the runtime contract behind them.

## Supported source types

The current import pipeline includes these source families:

| Source | Import path |
|---|---|
| glTF and GLB | `GltfImporter` using fastgltf |
| FBX and legacy model formats | `AssimpImporter` and the ufbx-based path |
| HDR and EXR environment images | `EnvironmentMapImporter` |
| Textures referenced by imported models | Imported with their source model and registered as assets |

## Import workflow

1. Open the project through Zodiac Engine Hub.
2. Use the editor's asset workflow to choose source content from the project.
3. Select the import options appropriate to the source asset.
4. Let the editor register and cook the result through the VFS-backed pipeline.
5. Confirm the imported asset in the content browser before using it in the scene.

glTF and GLB UVs are converted to match the engine's texture orientation by
default. **Flip UVs** applies an additional inversion. Existing imported meshes
are unchanged; reimport affected assets with **Flip UVs** off to use the corrected
default. An asset previously imported with the option enabled should also be
reimported with it off to retain that appearance.

glTF scene roots must not also be children of another node, and node
hierarchies must not contain cycles or shared children. The importer reports
these structural errors; repair the source file before importing it.

## Material shading

Right-click a material in the content browser and choose **Set material Lit** or
**Set material Unlit**. This changes the material asset for every object that
uses it, including in the game. Lit materials respond to scene lighting; Unlit
materials display their base color independently of lighting. The content
browser reports whether the change was applied or the project must be reopened.
The editor checks for changes before replacing the file, but the VFS cannot
make that check and replacement atomic. Avoid editing the same material in an
external tool while a shading change is being saved; a simultaneous edit can
be overwritten.

glTF materials using `KHR_materials_unlit` import as Unlit. The viewport's
Lit/Unlit menu is a separate visualization setting and does not change assets.
Unlit material color is still composited in the scene's HDR image, tone mapped
with the scene, and passed through the selected anti-aliasing method. Its final
display color is therefore not a byte-for-byte match for the authored base color.
The Unlit viewport mode bypasses ACES, so the same material can appear brighter
there than in Lit viewport mode.

Materials imported before `KHR_materials_unlit` support retain their existing
shading model. Reimport the source or use **Set material Unlit** to update them;
review any authored material edits before reimporting.

The first active directional light with a valid direction casts the single
cascaded shadow set. Explicit per-light shadow selection is not yet available.
The cascades blend at their boundaries and fade out at shadow distance.

With TAA, the grid and labels use an unjittered depth pre-pass. Object picking
uses its own unjittered ID and depth buffers; gizmos do not depth-test.

## VFS paths and reimporting

ZEngine 1.0.0 changed asset-importer and codec writes to VFS paths. This makes
asset routing independent from temporary source paths, but it is a breaking
change for projects moving from older versions. Read
[Update and migration](../getting-started/update-and-migration.md) before
upgrading a project with existing imported content.

For model imports, sources inside the project are recorded as `project://`
paths relative to its root. Sources outside the project retain their absolute
native paths and must remain accessible separately. Existing absolute metadata
is still supported. Recording the source does not provide automatic reimport;
that workflow is tracked in [issue #602](https://github.com/JeanPhilippeKernel/RendererEngine/issues/602).

For pipeline behavior, memory ownership, deduplication, and GPU binding, see
[Asset pipeline reference](../reference/asset-pipeline.md).
