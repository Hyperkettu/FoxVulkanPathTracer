"""Builds the sample rigged character in Blender and exports it for the engine:

    blender --background --python Tools/make_mannequin.py

Writes Models/Mannequin.glb (the rig and its skinned mesh, no animations), Models/Blender/Mannequin.blend, and the
clips Animations/Mannequin/{Idle,Walk,Wave,Dance}.foxanim (exported from the actions through a temporary .glb and
Tools/glb_to_foxanim.py). Run from the project folder (FoxVulkanPathTracer/).

The figure is primitives fused with a voxel remesh, weighted to an armature by Blender's automatic (bone heat)
weights; a cap hangs from the head bone unskinned (it follows the bone rigidly).
"""

import math
import os
import sys

import bpy
from mathutils import Matrix, Quaternion, Vector

ROOT = os.path.abspath(os.getcwd())
sys.path.insert(0, os.path.join(ROOT, 'Tools'))
import glb_to_foxanim  # noqa: E402

FPS = 30


def clear():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.fps = FPS
    scene.frame_start = 0


def material(name, color, roughness=0.5, metallic=0.0):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    bsdf = m.node_tree.nodes['Principled BSDF']
    bsdf.inputs['Base Color'].default_value = (*color, 1.0)
    bsdf.inputs['Roughness'].default_value = roughness
    bsdf.inputs['Metallic'].default_value = metallic
    return m


# --- The armature (Blender: Z up, the figure faces -Y) ---

BONES = [
    # name, head, tail, parent
    ('Hips', (0, 0, 0.98), (0, 0, 1.10), None),
    ('Spine', (0, 0, 1.10), (0, 0, 1.28), 'Hips'),
    ('Chest', (0, 0, 1.28), (0, 0, 1.46), 'Spine'),
    ('Neck', (0, 0, 1.46), (0, 0, 1.56), 'Chest'),
    ('Head', (0, 0, 1.56), (0, 0, 1.80), 'Neck'),
]
for side, s in (('L', 1), ('R', -1)):
    BONES += [
        (f'Shoulder.{side}', (0.04 * s, 0, 1.42), (0.17 * s, 0, 1.42), 'Chest'),
        (f'UpperArm.{side}', (0.17 * s, 0, 1.42), (0.44 * s, 0, 1.42), f'Shoulder.{side}'),
        (f'LowerArm.{side}', (0.44 * s, 0, 1.42), (0.69 * s, 0, 1.42), f'UpperArm.{side}'),
        (f'Hand.{side}', (0.69 * s, 0, 1.42), (0.80 * s, 0, 1.42), f'LowerArm.{side}'),
        (f'UpperLeg.{side}', (0.10 * s, 0, 0.98), (0.10 * s, 0, 0.53), 'Hips'),
        (f'LowerLeg.{side}', (0.10 * s, 0, 0.53), (0.10 * s, 0.0, 0.09), f'UpperLeg.{side}'),
        (f'Foot.{side}', (0.10 * s, 0.0, 0.09), (0.10 * s, -0.16, 0.03), f'LowerLeg.{side}'),
    ]


def make_armature():
    data = bpy.data.armatures.new('MannequinRig')
    rig = bpy.data.objects.new('Mannequin', data)
    bpy.context.scene.collection.objects.link(rig)
    bpy.context.view_layer.objects.active = rig
    bpy.ops.object.mode_set(mode='EDIT')
    for name, head, tail, parent in BONES:
        bone = data.edit_bones.new(name)
        bone.head, bone.tail = Vector(head), Vector(tail)
        bone.roll = 0.0
        if parent:
            bone.parent = data.edit_bones[parent]
            bone.use_connect = (Vector(head) - data.edit_bones[parent].tail).length < 1e-4
    bpy.ops.object.mode_set(mode='OBJECT')
    return rig


# --- The body: primitives, fused ---

def add(op, **kw):
    op(**kw)
    return bpy.context.active_object


def capsule(a, b, radius, name):
    a, b = Vector(a), Vector(b)
    d = b - a
    obj = add(bpy.ops.mesh.primitive_cylinder_add, vertices=24, radius=radius, depth=d.length, location=(a + b) / 2)
    obj.rotation_mode = 'QUATERNION'
    obj.rotation_quaternion = Vector((0, 0, 1)).rotation_difference(d.normalized())
    parts = [obj]
    for p in (a, b):
        parts.append(add(bpy.ops.mesh.primitive_uv_sphere_add, segments=24, ring_count=12, radius=radius, location=p))
    obj.name = name
    return parts


def make_body():
    parts = []
    parts += capsule((0, 0, 1.0), (0, 0, 1.12), 0.15, 'Pelvis')
    torso = add(bpy.ops.mesh.primitive_uv_sphere_add, segments=32, ring_count=16, radius=1.0, location=(0, 0, 1.30))
    torso.scale = (0.19, 0.12, 0.22)
    parts.append(torso)
    parts += capsule((0, 0, 1.44), (0, 0, 1.58), 0.05, 'Neck')
    head = add(bpy.ops.mesh.primitive_uv_sphere_add, segments=32, ring_count=16, radius=1.0, location=(0, -0.01, 1.68))
    head.scale = (0.10, 0.115, 0.125)
    parts.append(head)
    nose = add(bpy.ops.mesh.primitive_uv_sphere_add, segments=16, ring_count=8, radius=0.025, location=(0, -0.12, 1.67))
    parts.append(nose)
    for s in (1, -1):
        parts += capsule((0.12 * s, 0, 1.42), (0.44 * s, 0, 1.42), 0.055, 'UpperArm')
        parts += capsule((0.44 * s, 0, 1.42), (0.68 * s, 0, 1.42), 0.045, 'LowerArm')
        hand = add(bpy.ops.mesh.primitive_uv_sphere_add, segments=16, ring_count=8, radius=1.0, location=(0.75 * s, 0, 1.42))
        hand.scale = (0.07, 0.03, 0.05)
        parts.append(hand)
        parts += capsule((0.10 * s, 0, 0.95), (0.10 * s, 0, 0.53), 0.075, 'UpperLeg')
        parts += capsule((0.10 * s, 0, 0.53), (0.10 * s, 0, 0.10), 0.06, 'LowerLeg')
        foot = add(bpy.ops.mesh.primitive_cube_add, size=1.0, location=(0.10 * s, -0.05, 0.045))
        foot.scale = (0.10, 0.25, 0.09)
        parts.append(foot)

    bpy.ops.object.select_all(action='DESELECT')
    for p in parts:
        p.select_set(True)
    bpy.context.view_layer.objects.active = parts[0]
    bpy.ops.object.transform_apply(location=False, rotation=True, scale=True)
    bpy.ops.object.join()
    body = bpy.context.active_object
    body.name = 'Body'

    # One closed surface, then fewer triangles
    remesh = body.modifiers.new('Remesh', 'REMESH')
    remesh.mode = 'VOXEL'
    remesh.voxel_size = 0.012
    bpy.ops.object.modifier_apply(modifier=remesh.name)
    smooth = body.modifiers.new('Smooth', 'SMOOTH')
    smooth.iterations = 4
    smooth.factor = 0.6
    bpy.ops.object.modifier_apply(modifier=smooth.name)
    decimate = body.modifiers.new('Decimate', 'DECIMATE')
    decimate.ratio = 0.2
    bpy.ops.object.modifier_apply(modifier=decimate.name)
    bpy.ops.object.shade_smooth()

    # Looks: a suit, skin on the head and hands, boots
    suit = material('Suit', (0.10, 0.28, 0.62), 0.45)
    skin = material('Skin', (0.85, 0.62, 0.48), 0.6)
    boots = material('Boots', (0.08, 0.07, 0.06), 0.35)
    body.data.materials.append(suit)
    body.data.materials.append(skin)
    body.data.materials.append(boots)
    for poly in body.data.polygons:
        c = body.matrix_world @ poly.center  # The joined object's origin is the pelvis'
        if c.z > 1.5 or abs(c.x) > 0.66:
            poly.material_index = 1
        elif c.z < 0.16:
            poly.material_index = 2

    # UVs for the exporter (a simple projection)
    bpy.ops.object.mode_set(mode='EDIT')
    bpy.ops.mesh.select_all(action='SELECT')
    bpy.ops.uv.smart_project(angle_limit=math.radians(66))
    bpy.ops.object.mode_set(mode='OBJECT')
    return body


def make_cap(rig):
    cap = add(bpy.ops.mesh.primitive_cone_add, vertices=32, radius1=0.12, radius2=0.0, depth=0.16, location=(0, 0, 1.86))
    cap.name = 'Cap'
    bpy.ops.object.shade_smooth()
    cap.data.materials.append(material('Cap', (0.85, 0.12, 0.08), 0.4))
    # Hangs from the head bone (not skinned): it follows it rigidly
    world = cap.matrix_world.copy()
    cap.parent = rig
    cap.parent_type = 'BONE'
    cap.parent_bone = 'Head'
    bpy.context.view_layer.update()
    cap.matrix_world = world
    return cap


# --- Actions: rotations given about armature (world) axes at rest, turned into each bone's own ---

def bone_rotation(rig, bone, axis, degrees):
    rest = rig.data.bones[bone].matrix_local.to_3x3()
    world = Matrix.Rotation(math.radians(degrees), 3, Vector(axis))
    return (rest.inverted() @ world @ rest).to_quaternion()


def combine(rig, bone, rotations):
    q = Quaternion()
    for axis, degrees in rotations:
        q = bone_rotation(rig, bone, axis, degrees) @ q
    return q


X, Y, Z = (1, 0, 0), (0, 1, 0), (0, 0, 1)
# The arms down from the T-pose (by the sides, slightly out): about the figure's forward axis
ARMS_DOWN = {'UpperArm.L': [(Y, 72)], 'UpperArm.R': [(Y, -72)]}


def make_action(rig, name, frames, pose_at):
    """pose_at(t in 0..1) -> {bone: [(axis, degrees), ...]} and optional '_hips' offset (metres)"""
    action = bpy.data.actions.new(name)
    action.use_fake_user = True
    rig.animation_data_create()
    rig.animation_data.action = action
    for pb in rig.pose.bones:
        pb.rotation_mode = 'QUATERNION'
    for frame in range(frames + 1):
        t = frame / frames
        pose = pose_at(t)
        for pb in rig.pose.bones:
            rotations = list(ARMS_DOWN.get(pb.name, [])) + pose.get(pb.name, [])
            pb.rotation_quaternion = combine(rig, pb.name, rotations)
            pb.keyframe_insert('rotation_quaternion', frame=frame)
            if pb.name == 'Hips':
                rest = rig.data.bones['Hips'].matrix_local.to_3x3()
                pb.location = rest.inverted() @ Vector(pose.get('_hips', (0, 0, 0)))
                pb.keyframe_insert('location', frame=frame)
    rig.animation_data.action = None
    return action


def s(t, phase=0.0):
    return math.sin(2 * math.pi * (t + phase))


def idle(t):
    return {
        'Chest': [(X, 2.0 * s(t))],
        'Head': [(Z, 6.0 * s(t, 0.1)), (X, 1.5 * s(t, 0.3))],
        'UpperArm.L': [(X, 2.5 * s(t))], 'UpperArm.R': [(X, -2.5 * s(t))],
        'LowerArm.L': [(Z, 8.0)], 'LowerArm.R': [(Z, -8.0)],
        '_hips': (0, 0, 0.005 * s(t)),
    }


def walk(t):
    swing = 28.0 * s(t)
    knee_l = 35.0 * max(0.0, s(t, 0.35))
    knee_r = 35.0 * max(0.0, s(t, 0.85))
    return {
        # Blender: the figure faces -Y; a leg swinging forward turns about +X (its foot towards -Y)
        'UpperLeg.L': [(X, swing)], 'UpperLeg.R': [(X, -swing)],
        'LowerLeg.L': [(X, -knee_l)], 'LowerLeg.R': [(X, -knee_r)],
        'Foot.L': [(X, 0.4 * knee_l - 6.0)], 'Foot.R': [(X, 0.4 * knee_r - 6.0)],
        'UpperArm.L': [(X, -0.8 * swing)], 'UpperArm.R': [(X, 0.8 * swing)],
        'LowerArm.L': [(X, -12.0), (Z, 6.0)], 'LowerArm.R': [(X, -12.0), (Z, -6.0)],
        'Spine': [(Z, 5.0 * s(t))], 'Chest': [(Z, -8.0 * s(t)), (X, 4.0)],
        'Head': [(Z, 3.0 * s(t))],
        '_hips': (0, 0, 0.025 * abs(s(t, 0.25)) - 0.02),
    }


def wave(t):
    wave = 25.0 * s(t * 3.0)
    up = min(1.0, t * 5.0, (1.0 - t) * 5.0)  # Raises it, waves three times, lowers it
    return {
        'UpperArm.R': [(Y, up * 150.0)],
        'LowerArm.R': [(Y, up * 20.0), (Z, up * wave)],
        'Hand.R': [(Z, up * 0.5 * wave)],
        'Head': [(Z, -up * 10.0), (X, up * 4.0)],
        'Chest': [(Y, up * 4.0)],
        'LowerArm.L': [(Z, 8.0)],
    }


def dance(t):
    bounce = abs(s(t * 2.0))
    return {
        'UpperArm.L': [(Y, -60.0 - 30.0 * s(t * 2.0))], 'UpperArm.R': [(Y, 60.0 - 30.0 * s(t * 2.0))],
        'LowerArm.L': [(X, -70.0)], 'LowerArm.R': [(X, -70.0)],
        'Spine': [(Z, 15.0 * s(t)), (Y, 6.0 * s(t * 2.0))],
        'Head': [(Y, -10.0 * s(t * 2.0)), (Z, -10.0 * s(t))],
        'UpperLeg.L': [(X, 20.0 * bounce * (s(t) > 0))], 'LowerLeg.L': [(X, -35.0 * bounce * (s(t) > 0))],
        'UpperLeg.R': [(X, 20.0 * bounce * (s(t) <= 0))], 'LowerLeg.R': [(X, -35.0 * bounce * (s(t) <= 0))],
        '_hips': (0.04 * s(t), 0, -0.04 * bounce),
    }


def export(path, animations):
    bpy.ops.export_scene.gltf(
        filepath=path, export_format='GLB', use_selection=False, export_yup=True, export_apply=False,
        export_skins=True, export_animations=animations, export_animation_mode='ACTIONS',
        export_force_sampling=True, export_frame_step=1, export_materials='EXPORT', export_texcoords=True,
        export_normals=True, export_tangents=False)


def main():
    clear()
    rig = make_armature()
    body = make_body()
    # Automatic (bone heat) weights
    bpy.ops.object.select_all(action='DESELECT')
    body.select_set(True)
    rig.select_set(True)
    bpy.context.view_layer.objects.active = rig
    bpy.ops.object.parent_set(type='ARMATURE_AUTO')
    make_cap(rig)

    make_action(rig, 'Idle', 2 * FPS, idle)
    make_action(rig, 'Walk', FPS, walk)
    make_action(rig, 'Wave', 3 * FPS, wave)
    make_action(rig, 'Dance', 2 * FPS, dance)

    os.makedirs(os.path.join(ROOT, 'Models', 'Blender'), exist_ok=True)
    bpy.ops.wm.save_as_mainfile(filepath=os.path.join(ROOT, 'Models', 'Blender', 'Mannequin.blend'))
    export(os.path.join(ROOT, 'Models', 'Mannequin.glb'), False)

    temp = os.path.join(ROOT, 'Models', 'Blender', 'Mannequin-actions.glb')
    export(temp, True)
    events = {
        'Walk': [{'time': 0.0, 'name': 'FootLeft'}, {'time': 0.5, 'name': 'FootRight'}],
        'Wave': [{'time': 0.5, 'name': 'WaveStart'}],
    }
    for file in glb_to_foxanim.convert(temp, os.path.join(ROOT, 'Animations', 'Mannequin'), events):
        print('Wrote', file)
    os.remove(temp)


main()
