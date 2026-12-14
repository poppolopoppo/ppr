---
name: blender-animation
description: >
  Animate and rig in the live Blender session driven by the MCP for Blender server: keyframing across Blender versions, easing and timing, loops, NLA clips, armatures and Rigify, skinning with automatic weights, and verifying deformation.
---

# Blender animation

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

### Animation

*Keyframing from Python across Blender versions, easing, cycles, NLA, cameras, and checking motion with frame strips.*

### Keyframes

Keyframe properties directly; it works in every version and needs no context:

```python
scene = bpy.context.scene
scene.frame_start, scene.frame_end = 1, 120
scene.render.fps = 24

obj.location = (0, 0, 0); obj.keyframe_insert("location", frame=1)
obj.location = (0, 0, 2); obj.keyframe_insert("location", frame=24)
obj.rotation_euler.z = 3.1416; obj.keyframe_insert("rotation_euler", index=2, frame=48)
```

Pose bones: `pb = arm.pose.bones["hand.L"]; pb.rotation_mode = "XYZ"`, then
`pb.keyframe_insert("rotation_euler", frame=f)`. Bone keys use pose-space values, not world space.

### Reaching fcurves

Blender 4.4 added slotted actions and 5.0 removed `Action.fcurves`. Use:

```python
def fcurves(obj):
    ad = obj.animation_data
    if not ad or not ad.action:
        return []
    if hasattr(ad, "action_slot"):
        from bpy_extras import anim_utils
        cb = anim_utils.action_get_channelbag_for_slot(ad.action, ad.action_slot)
        return list(cb.fcurves) if cb else []
    return list(ad.action.fcurves)
```

Then set easing per key: `kp.interpolation = "BEZIER"` with `kp.easing`, or `"LINEAR"` for
mechanical motion, `"CONSTANT"` for stepped/blocking.

### Making it feel alive

- Timing and spacing matter more than poses. Ease in and out of holds; keep linear for constant
  motion (wheels, conveyors).
- Anticipation before big moves, overshoot and settle after them, follow-through on
  secondary parts (antennae, tails, cloth) offset by 2–4 frames.
- Arcs: limbs and thrown objects travel on curves, not straight lines.
- Loops: make the first and last key identical and add a Cycles modifier
  (`fc.modifiers.new("CYCLES")`), or set the frame range to exclude the duplicate last frame.
- Procedural motion: drivers (`obj.driver_add("rotation_euler", 2).driver.expression = "frame * 0.1"`)
  or noise modifiers on fcurves. Safe mode may block drivers; keyframes always work.

### Organizing

- Push finished actions to NLA strips (`track = ad.nla_tracks.new(); track.strips.new(name, start, action)`)
  to layer or sequence clips (walk, then wave).
- Name actions `Character_Walk`, `Door_Open`; game engines import them by name.
- Cameras: animate the camera or a parent empty; use a Track To constraint on a target empty for
  smooth follow shots. Keep focal-length changes slow.

### Checking motion

A single screenshot can't show motion. Use `look(mode="frames")` to see a strip of evenly spaced
frames (or pass `frames=[...]` for specific ones, `view="camera"` to see them through the camera).
Check for popping, interpenetration, feet sliding on the ground, and the loop seam.

### Rigging

*Armatures from Python, Rigify for characters, skinning with automatic weights and how to fix it, and verifying deformation.*

### Before rigging

- The mesh must have applied scale and rotation, sit at the origin on the ground, and face -Y
  (Blender's front). Rigify and auto-weights assume this.
- Merge duplicate vertices (`bmesh.ops.remove_doubles`) and remove loose parts. Generated meshes
  are often many disconnected islands, which makes automatic weights fail.
- Characters rig best in A-pose or T-pose with a bit of bend at elbows and knees.

### Humanoids: Rigify

```python
import addon_utils
addon_utils.enable("rigify", default_set=True)   # ships with Blender
bpy.ops.object.armature_human_metarig_add()     # needs a 3D viewport override
metarig = bpy.context.active_object
```

1. Scale and move the metarig to fit the mesh (edit bones: `metarig.data.edit_bones["spine"].head`),
   aligning joints with the mesh's joints. Check against the mesh with `look(mode="angles", shading="xray", views=["front","right"])`.
2. Generate: with the metarig active, `bpy.ops.pose.rigify_generate()`. The result is `rig`
   (or `RIG-<name>`).
3. Skin to the generated rig, not the metarig.

### Simple or non-humanoid rigs

Build bones directly in edit mode:

```python
arm_data = bpy.data.armatures.new("Rig"); rig = bpy.data.objects.new("Rig", arm_data)
bpy.context.scene.collection.objects.link(rig)
bpy.context.view_layer.objects.active = rig
bpy.ops.object.mode_set(mode="EDIT")
root = arm_data.edit_bones.new("root"); root.head = (0, 0, 0); root.tail = (0, 0.3, 0)
b = arm_data.edit_bones.new("arm"); b.head = (0, 0, 1); b.tail = (0, 0, 2); b.parent = root
bpy.ops.object.mode_set(mode="OBJECT")
```

Mechanical things (doors, wheels, robots) usually don't need skinning: parent rigid parts to bones
(`part.parent = rig; part.parent_type = "BONE"; part.parent_bone = "arm"`), which never deforms badly.

### Skinning

Automatic weights: select the mesh, make the armature active, then

```python
bpy.ops.object.parent_set(type="ARMATURE_AUTO")   # needs selection + active set
```

If Blender reports "Bone Heat Weighting: failed to find solution for one or more bones":

- Merge by distance and remove interior faces, then retry.
- Or skin a voxel-remeshed copy, then transfer weights to the original with a Data Transfer
  modifier (vertex groups, nearest face interpolated) and apply it.
- Scale the whole thing up 10x, skin, scale back down — heat weighting struggles at tiny scales.

### Verify

`get_scene_info(fields=["weights"], query="Body")` reports vertices no deform bone moves and deform
bones with no vertex group — both should be zero for a skinned character. Then pose it and look:

```python
pb = rig.pose.bones["upper_arm_fk.L"]; pb.rotation_mode = "XYZ"; pb.rotation_euler.x = 1.2
```

`look(mode="angles", target=["Body"])` and check elbows, shoulders, knees and hips for collapsing
or stretching. Reset the pose afterwards (`for pb in rig.pose.bones: pb.matrix_basis.identity()`).
