"""Builds a rigged bush in Blender and exports it for the engine:

    blender --background --python Tools/make_bush.py

Run from the project folder (FoxVulkanPathTracer/). Writes Models/bush.glb (its rig and skinned mesh) and
Models/Blender/Bush.blend. It also runs inside an open Blender (exec the file with __file__ set).

The bush is a Root bone with BRANCHES branches growing out of it, each a chain of four bones (the last a short tip),
so the engine's FoliageComponent finds every branch as an IK chain and bends it aside when a collider pushes in.
Branches are tapered tubes; leaves are leaf cards over lumpy clumps, each weighted to the bones of its branch.

Blender: Z up (glTF: Y up).
"""

import math
import os
import random

import bpy
import bmesh
from mathutils import Matrix, Vector, noise


def _root():
    path = globals().get('__file__')
    if path:
        return os.path.dirname(os.path.dirname(os.path.abspath(path)))
    return os.path.abspath(os.getcwd())


ROOT = _root()
SEED = 7
BRANCHES = 9
JOINTS = (0.0, 0.32, 0.62, 0.88, 1.0)   # Where along a branch its bones start (the last one is the short tip)
Z = Vector((0, 0, 1))


def clear():
    if bpy.app.background:
        bpy.ops.wm.read_factory_settings(use_empty=True)
    else:
        if bpy.context.object and bpy.context.object.mode != 'OBJECT':
            bpy.ops.object.mode_set(mode='OBJECT')
        for o in list(bpy.data.objects):
            bpy.data.objects.remove(o, do_unlink=True)
    for collection in (bpy.data.meshes, bpy.data.armatures, bpy.data.materials, bpy.data.actions):
        for block in list(collection):
            if block.users == 0:
                collection.remove(block)


def material(name, color, roughness, sheen=0.0):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    bsdf = m.node_tree.nodes['Principled BSDF']
    bsdf.inputs['Base Color'].default_value = (*color, 1.0)
    bsdf.inputs['Roughness'].default_value = roughness
    if sheen and 'Sheen Weight' in bsdf.inputs:
        bsdf.inputs['Sheen Weight'].default_value = sheen
    m.use_backface_culling = False
    return m


class Branch:
    def __init__(self, index, rng):
        self.name = 'Branch%d' % (index + 1)
        angle = index * 2 * math.pi / BRANCHES + rng.uniform(-0.25, 0.25)
        self.out = Vector((math.cos(angle), math.sin(angle), 0.0))
        self.spread = rng.uniform(0.55, 0.95)       # How far out it reaches (m)
        self.height = rng.uniform(0.65, 1.0)       # How high
        self.base = self.out * rng.uniform(0.04, 0.12) + Vector((0, 0, 0.02))
        self.wobble = rng.uniform(0, 100)
        if index % 3 == 0:                          # A few stand straighter, in the middle
            self.spread *= 0.45
            self.height *= 1.1

    def point(self, t):
        # Up first, then arching outwards: a bush branch
        rise = self.height * (1 - (1 - t) ** 1.6)
        reach = self.spread * t ** 0.95
        p = self.base + self.out * reach + Z * rise
        side = Vector((-self.out.y, self.out.x, 0))
        return p + side * 0.06 * math.sin(self.wobble + t * 5.0) * t

    def bone(self, k):
        return '%s_%d' % (self.name, k + 1)

    def weights(self, t):
        """Bones and weights for a point at t along the branch: blended across each joint."""
        for k in range(len(JOINTS) - 1):
            if t <= JOINTS[k + 1] or k == len(JOINTS) - 2:
                break
        result = {self.bone(k): 1.0}
        blend = 0.06
        if k + 1 < len(JOINTS) - 1 and t > JOINTS[k + 1] - blend:
            w = (t - (JOINTS[k + 1] - blend)) / (2 * blend)
            result = {self.bone(k): 1 - w, self.bone(k + 1): w}
        elif k > 0 and t < JOINTS[k] + blend:
            w = ((JOINTS[k] + blend) - t) / (2 * blend)
            result = {self.bone(k): 1 - w, self.bone(k - 1): w}
        return result


def build():
    rng = random.Random(SEED)
    clear()
    branches = [Branch(i, rng) for i in range(BRANCHES)]

    # --- The rig ---
    arm = bpy.data.armatures.new('BushRig')
    rig = bpy.data.objects.new('BushRig', arm)
    bpy.context.scene.collection.objects.link(rig)
    bpy.context.view_layer.objects.active = rig
    bpy.ops.object.mode_set(mode='EDIT')
    root = arm.edit_bones.new('Root')
    root.head, root.tail = Vector((0, 0, 0)), Vector((0, 0, 0.05))
    for b in branches:
        parent = root
        for k in range(len(JOINTS) - 1):
            bone = arm.edit_bones.new(b.bone(k))
            bone.head, bone.tail = b.point(JOINTS[k]), b.point(JOINTS[k + 1])
            bone.parent = parent
            bone.use_connect = k > 0
            parent = bone
    bpy.ops.object.mode_set(mode='OBJECT')

    # --- The mesh: bark tubes, leaf clumps and leaf cards ---
    bark = material('BushBark', (0.22, 0.15, 0.09), 0.85)
    leaf_materials = [material('BushLeaf', (0.13, 0.33, 0.07), 0.55, 0.3),
                      material('BushLeafLight', (0.22, 0.42, 0.09), 0.5, 0.3),
                      material('BushLeafDark', (0.07, 0.21, 0.05), 0.65, 0.2)]
    bm = bmesh.new()
    deform = bm.verts.layers.deform.verify()
    group_index = {}

    def weigh(vert, weights):
        for name, w in weights.items():
            if name not in group_index:
                group_index[name] = len(group_index)
            vert[deform][group_index[name]] = w

    def add_face(verts, mat):
        f = bm.faces.new(verts)
        f.material_index = mat
        f.smooth = True
        return f

    SIDES = 6
    SAMPLES = 14
    for b in branches:
        rings = []
        for s in range(SAMPLES + 1):
            t = s / SAMPLES
            p = b.point(t)
            ahead = (b.point(min(t + 0.02, 1)) - b.point(max(t - 0.02, 0))).normalized()
            side = ahead.cross(Z if abs(ahead.z) < 0.95 else Vector((1, 0, 0))).normalized()
            up = side.cross(ahead)
            radius = 0.028 * (1 - t) + 0.005
            ring = []
            for i in range(SIDES):
                a = i * 2 * math.pi / SIDES
                v = bm.verts.new(p + (side * math.cos(a) + up * math.sin(a)) * radius)
                weigh(v, b.weights(t))
                ring.append(v)
            rings.append(ring)
        for r0, r1 in zip(rings, rings[1:]):
            for i in range(SIDES):
                add_face([r0[i], r0[(i + 1) % SIDES], r1[(i + 1) % SIDES], r1[i]], 0)
        tip = bm.verts.new(b.point(1.0) + (b.point(1.0) - b.point(0.97)).normalized() * 0.01)
        weigh(tip, b.weights(1.0))
        for i in range(SIDES):
            add_face([rings[-1][i], rings[-1][(i + 1) % SIDES], tip], 0)

        # Twigs off the branch, each ending in leaves
        for c in range(22):
            t = rng.uniform(0.12, 1.0)
            p = b.point(t)
            offset = Vector((rng.gauss(0, 1), rng.gauss(0, 1), rng.gauss(0, 0.7) + 0.4)).normalized()
            centre = p + offset * rng.uniform(0.03, 0.13)
            weights = b.weights(t)

            # A lumpy clump inside: so the bush reads as full, not as a few cards
            if c % 3 == 0:
                clump = bmesh.ops.create_icosphere(bm, subdivisions=1, radius=rng.uniform(0.05, 0.09),
                                                   matrix=Matrix.Translation(centre))
                for v in clump['verts']:
                    d = v.co - centre
                    v.co = centre + d * (0.75 + 0.5 * noise.noise(v.co * 9 + Vector((b.wobble, 0, 0)))) \
                        * Vector((1, 1, 0.75))
                    weigh(v, weights)
                faces = {f for v in clump['verts'] for f in v.link_faces}
                for f in faces:
                    f.material_index = 3
                    f.smooth = True

            # Leaf cards around it, facing out and up
            for _ in range(10):
                normal = (offset * 0.6 + Vector((rng.gauss(0, 0.6), rng.gauss(0, 0.6), rng.gauss(0.6, 0.4)))).normalized()
                at = centre + Vector((rng.gauss(0, 1), rng.gauss(0, 1), rng.gauss(0, 1))).normalized() * rng.uniform(0.05, 0.12)
                length = rng.uniform(0.06, 0.1)
                width = length * rng.uniform(0.35, 0.5)
                along = normal.cross(Vector((rng.gauss(0, 1), rng.gauss(0, 1), rng.gauss(0, 1)))).normalized()
                across = normal.cross(along)
                fold = normal * width * 0.25
                stem = bm.verts.new(at - along * length * 0.5)
                tip_v = bm.verts.new(at + along * length * 0.5 - normal * length * 0.12)
                left = bm.verts.new(at - across * width * 0.5 + fold * 0.3)
                right = bm.verts.new(at + across * width * 0.5 + fold * 0.3)
                mid = bm.verts.new(at - fold * 0.4)
                for v in (stem, tip_v, left, right, mid):
                    weigh(v, weights)
                mat = 1 + rng.choice((0, 0, 1, 2))
                add_face([stem, mid, left], mat)
                add_face([mid, tip_v, left], mat)
                add_face([stem, right, mid], mat)
                add_face([mid, right, tip_v], mat)

    mesh_data = bpy.data.meshes.new('Bush')
    for m in [bark] + leaf_materials:
        mesh_data.materials.append(m)
    bm.to_mesh(mesh_data)
    bm.free()
    mesh_data.uv_layers.new(name='UVMap')   # Plain colours: one (unused) UV set, for loaders that expect it
    mesh = bpy.data.objects.new('Bush', mesh_data)
    bpy.context.scene.collection.objects.link(mesh)
    for name, index in sorted(group_index.items(), key=lambda item: item[1]):
        mesh.vertex_groups.new(name=name)
    mesh.parent = rig
    modifier = mesh.modifiers.new('Armature', 'ARMATURE')
    modifier.object = rig
    return rig, mesh


def export(path, rig, mesh):
    for o in bpy.data.objects:
        if o.name in bpy.context.view_layer.objects:
            o.select_set(False)
    rig.select_set(True)
    mesh.select_set(True)
    bpy.context.view_layer.objects.active = rig
    bpy.ops.export_scene.gltf(
        filepath=path, export_format='GLB', use_selection=True, export_yup=True, export_apply=False,
        export_skins=True, export_animations=False, export_materials='EXPORT', export_texcoords=True,
        export_normals=True, export_tangents=False, export_cameras=False, export_lights=False)


def main(write=True):
    rig, mesh = build()
    if write:
        os.makedirs(os.path.join(ROOT, 'Models', 'Blender'), exist_ok=True)
        export(os.path.join(ROOT, 'Models', 'bush.glb'), rig, mesh)
        bpy.ops.wm.save_as_mainfile(filepath=os.path.join(ROOT, 'Models', 'Blender', 'Bush.blend'), copy=True)
    return rig, mesh


if __name__ == '__main__':
    main()
