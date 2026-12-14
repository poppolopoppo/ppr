---
name: blender-modeling
description: >
  Create 3D models and scenes in the live Blender session driven by the MCP for Blender server: real-world scale and grounding, blockout, modular level kits, asset sourcing, mesh cleanup, retopology, UVs, and baking detail back onto a game-ready mesh.
---

# Blender modeling

## Before you start

These tools drive a live Blender through the MCP for Blender server, not a
headless build. Confirm the connection with `get_addon_status` (it reports the
Blender version, addon protocol match, and which asset libraries are on), then
read the scene with `get_scene_info` before changing anything.

Blender must be running with the addon enabled; the addon starts its socket
server when Blender opens. `execute_blender_code` runs Python in that session
with the full `bpy` API, and `look` is how you see the result. Cross-references
below to `get_guide("bpy")` point at the `blender-scripting` skill, because the
`get_guide` tool is not registered in mcp-for-blender 2.5.2.

## Official guides

Body text below is the official MCP for Blender guide set, copied verbatim from mcp-for-blender 2.5.2.

### Scene design

*Building a believable scene - scale, grounding, composition, choosing between generated and library assets, lighting and camera.*

### Workflow

1. `get_scene_info` — know what's there and the scene's scale before adding anything.
2. Block out with primitives at real-world size: the layout, the big shapes, the camera.
   `look(mode="camera")` or `look(mode="angles")` to check proportions before spending on assets.
3. Replace blockout pieces with real assets, biggest and most visible first.
4. Light, then set materials, then dress with small props.
5. Judge the image, not your intentions: is anything
   floating, clipping, the wrong size, or hidden from camera?

### Getting assets

- **Generate** (`generate_3d`) hero objects and anything specific or unusual: "a rusted
  steampunk diving helmet". One object per generation — never a whole scene, the ground, or parts
  to assemble. Generate once and duplicate (`obj.copy()`) for repeats.
- **Poly Haven** (`search_assets(source="polyhaven")`): HDRIs, PBR textures for large surfaces
  (floors, walls, terrain), and generic realistic props. CC0.
- **Sketchfab**: specific real-world things (a named car model, a landmark), and realistic props.
  Check the licence and face count in results.
- **Poly Pizza**: stylised low-poly props, fast and light. Credit CC-BY creators.
- **Script it** only for simple or procedural geometry: walls, floors, shelves, stairs, fences,
  arrays, scattering.

Match the style. Don't mix low-poly Poly Pizza props with photoreal Sketchfab scans in one frame.

### After every import

Imported and generated models arrive at arbitrary scale, rotation and origin. The import result
gives `world_bounding_box`; use it:

- Scale to real size from the bounding box, not by eye.
- Put it on the ground: `obj.location.z -= min_z` (with the bounding box min z).
- Rotate it to face the right way; generators usually face -Y or +Y. Check with
  `look(mode="angles", target=[name])`.
- Check it doesn't intersect its neighbours.

### Composition

- Decide the camera early and compose for it; set `scene.camera`, focal length 35–50 mm for
  natural views, 85 mm+ for product shots, 24 mm or wider for interiors.
- Foreground, midground, background. Leave negative space. Rule of thirds for the subject.
- Vary scale and rotation of repeated props slightly; perfect grids read as fake.
- Ground contact sells realism: props sit on surfaces, small things cluster against larger ones.

### Lighting

- Start with an HDRI from Poly Haven for ambient light and reflections; set its strength
  (0.5–1.5), then add a key light (sun or area) for shape and shadows.
- Three-point for products: key, fill at lower power, rim behind.
- Interiors: area lights in windows (portals in Cycles) plus practicals (lamps with emission).
- Check with `look(mode="camera", shading="rendered")`. Blown-out white or pure black areas mean
  exposure or light power is off; fix light power before touching exposure.

### Render settings

Read the current engine rather than setting one blindly (see `get_guide("bpy")`). For quick
previews keep samples low; raise them only for the final render.

### Level design

*Game levels in Blender - player metrics, blockout, modular kits, instancing, collisions, and export to game engines.*

### Metrics first

Agree on the player's size and movement, then build everything to them. Defaults for a
human-scale third/first-person game (adjust to the user's engine and genre):

| Thing | Size |
|---|---|
| Player capsule | 1.8 m tall, 0.6 m wide |
| Doorway | 1.2–1.5 m wide, 2.4–3 m tall (wider than real life) |
| Corridor | 3–4 m wide |
| Step | 0.2 m rise, 0.3 m run |
| Max climbable ledge | ~1 m (jump) |
| Cover (crouch / full) | 1.0 m / 2.0 m |
| Grid unit | 1 m, modules on 2 m or 4 m |

Place a scale reference (a 1.8 m capsule named `PlayerScale`) and keep it in the scene.

### Blockout

- Grey-box the whole level with simple geometry before any art: rooms, paths, heights,
  sightlines. One collection per area (`Area_Entrance`, `Area_Arena`...).
- Snap to the grid. Round positions and sizes to the module size in your scripts.
- Design the critical path, then branches, loops and secrets. Landmarks (tall, distinct shapes)
  help navigation; check they're visible from where the player needs them with
  `look(mode="angles", views=["top"])` and eye-height views.
- Top view (`look(mode="angles", views=["top"])`) is the fastest way to review flow and spacing.

### Modular kits

- Build pieces on the grid: wall 4×3 m, floor 4×4 m, corner, doorway, stairs. Origin at a corner
  or bottom-centre so pieces snap.
- Place with linked duplicates (`obj.copy()` without copying data) or collection instances, so a
  fix to one piece updates every copy and the file stays small.
- Scatter props with slight random rotation and scale; keep gameplay-critical props exact.

### Engine-ready output

- Apply transforms (scale 1, rotation 0) on every exported mesh.
- Name for the engine's conventions. Unreal: `SM_` meshes and `UCX_<mesh>` convex collision.
  Godot: `-col` / `-colonly` suffixes. Unity: separate low-poly collision meshes.
- Keep collision simple: boxes and convex hulls, not the render mesh.
- Triangle budgets depend on platform; report counts with `get_scene_info(fields=["topology"])`.
- Export with `bpy.ops.export_scene.gltf` (Godot, web, most engines) or `export_scene.fbx`
  (Unity, Unreal). Read each operator's arguments first; they change between versions.
- Lightmap UVs go in a second UV map when the engine bakes lighting.

### Retopology and mesh cleanup

*Turning generated or scanned meshes into clean, lighter geometry - cleanup, remeshing, decimation, UVs and baking detail back.*

Generated and scanned models are dense, triangulated, and often non-manifold. What to do depends
on where the mesh is going:

| Goal | Approach |
|---|---|
| Still render, background prop | Leave it; maybe Decimate |
| Game prop | Decimate or remesh, then bake normals from the original |
| Deforming character | Quad remesh (QuadriFlow), clean loops at joints, then rig |
| 3D print | Voxel remesh for a watertight solid |

Always work on a copy and keep the original as the bake source: `low = src.copy(); low.data = src.data.copy()`.

### Diagnose

`get_scene_info(fields=["topology"], query=name)` reports quads, tris, ngons, non-manifold edges,
boundary edges, loose vertices and poles; `look(mode="angles", shading="wireframe", target=[name])`
shows the edges.

### Clean up

```python
import bmesh
bm = bmesh.new(); bm.from_mesh(obj.data)
bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=0.0001)
bmesh.ops.dissolve_degenerate(bm, edges=bm.edges, dist=0.0001)
loose = [v for v in bm.verts if not v.link_edges]
bmesh.ops.delete(bm, geom=loose, context="VERTS")
bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
bm.to_mesh(obj.data); bm.free()
```

### Reduce

- **Decimate** keeps the shape and UVs, gives triangles. Fast, fine for static props:
  `m = obj.modifiers.new("Decimate", "DECIMATE"); m.ratio = 0.1`. Planar mode (`decimate_type="DISSOLVE"`)
  is good for hard-surface.
- **Voxel remesh** makes a watertight, even mesh but loses UVs and sharp edges:
  `obj.data.remesh_voxel_size = 0.01; bpy.ops.object.voxel_remesh()` (active object needed).
  Size relative to the object: ~1/200 of its largest dimension is a sane start.
- **QuadriFlow** gives quads for deformation:
  `bpy.ops.object.quadriflow_remesh(target_faces=4000)`. It is slow on dense input and can fail on
  non-manifold meshes — voxel remesh first, then QuadriFlow the result.
- **Shrinkwrap** a low mesh onto the high one (`modifiers.new("Shrinkwrap", "SHRINKWRAP")`,
  `target = high`) to recover the silhouette after remeshing.

Face budgets: hero game character 15–50k tris, prop 500–5k, background 50–500.

### UVs

```python
# in edit mode with everything selected, via a 3D viewport override
bpy.ops.uv.smart_project(angle_limit=1.15, island_margin=0.02)
```

For characters mark seams along hidden edges first (`edge.seam = True` in bmesh), then
`bpy.ops.uv.unwrap()`.

### Bake detail back

Bake normals (and colour) from the original high mesh to the low one's UVs, in Cycles:

1. Create an image (`bpy.data.images.new("Low_Normal", 2048, 2048, is_data=True)`) and an Image
   Texture node using it in the low mesh's material, set as the active node.
2. Select high, make low active; `scene.render.bake.use_selected_to_active = True`,
   `cage_extrusion` ~1–2% of the object size.
3. `bpy.ops.object.bake(type="NORMAL")`; for colour use `type="DIFFUSE"` with only the colour pass.
4. Save the image, wire it into a Normal Map node, and compare with `look(mode="angles")`.

Switching the engine to Cycles for the bake: read the current engine first and restore it after
(see `get_guide("bpy")`).
