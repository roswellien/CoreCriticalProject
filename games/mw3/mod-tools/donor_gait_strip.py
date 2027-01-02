"""Render measured gait poses: Blender --background --threads 2 --python ... -- poses.npz output.png.

Only the product check's strip files are accepted. This renderer does no posing,
ground correction or joint solving. Orthographic side views expose penetration.
"""
import sys
from pathlib import Path


def render(source, destination):
    import bpy
    import numpy as np
    from mathutils import Vector

    data = np.load(source, allow_pickle=False)
    require_shape = data['v'].ndim == 3 and data['v'].shape[0] == 8 and data['v'].shape[2] == 3
    if not require_shape:
        raise ValueError('Expected eight measured frames.')
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    height = float(data['height'])
    spacing = height*1.05
    scene.render.engine = 'CYCLES'
    scene.cycles.device = 'CPU'
    scene.cycles.samples = 8
    scene.render.threads_mode = 'FIXED'
    scene.render.threads = 2
    scene.render.resolution_x = 1600
    scene.render.resolution_y = 840
    scene.world = bpy.data.worlds.new('World')
    scene.world.use_nodes = True
    scene.world.node_tree.nodes['Background'].inputs[0].default_value = (.3, .3, .3, 1)
    colors = {'Thigh':(.6,.35,.12,1), 'Calf':(.2,.5,.7,1), 'Foot':(.3,.7,.4,1),
              'Toe':(.3,.7,.4,1), 'Upperarm':(.7,.4,.35,1), 'Forearm':(.5,.3,.6,1)}
    materials = []
    for name in data['names']:
        material = bpy.data.materials.new(str(name))
        material.diffuse_color = next((color for prefix, color in colors.items() if str(name).startswith(prefix)), (.6,.6,.6,1))
        materials.append(material)
    for frame in range(8):
        column, row = frame % 4, frame // 4
        vertices = data['v'][frame].astype(float)+np.array([column*spacing, 0, -row*height*1.3])
        mesh = bpy.data.meshes.new(f'Frame {frame}')
        mesh.from_pydata(vertices.tolist(), [], np.arange(len(vertices)).reshape(-1,3).tolist())
        for material in materials:
            mesh.materials.append(material)
        mesh.polygons.foreach_set('material_index', data['owner'].astype(np.int32))
        mesh.update()
        scene.collection.objects.link(bpy.data.objects.new(f'Frame {frame}', mesh))
    for row in range(2):
        bpy.ops.mesh.primitive_cube_add(size=1, location=(1.5*spacing, 0, -row*height*1.3-.005*height))
        bpy.context.object.scale = (4.2*spacing, height*.9, .01*height)
    light = bpy.data.lights.new('Sun', 'SUN')
    light.energy = 3
    lamp = bpy.data.objects.new('Sun', light)
    scene.collection.objects.link(lamp)
    lamp.rotation_euler = (.9, 0, -.4)
    camera = bpy.data.cameras.new('Side')
    camera.type = 'ORTHO'
    camera.ortho_scale = 4.3*spacing
    camera_object = bpy.data.objects.new('Side', camera)
    scene.collection.objects.link(camera_object)
    scene.camera = camera_object
    focus = Vector((1.5*spacing, 0, -.15*height))
    camera_object.location = focus+Vector((0, -max(60, 5*height), 0))
    camera_object.rotation_euler = (focus-camera_object.location).to_track_quat('-Z', 'Y').to_euler()
    scene.render.filepath = str(Path(destination).resolve())
    Path(destination).parent.mkdir(parents=True, exist_ok=True)
    bpy.ops.render.render(write_still=True)


if __name__ == '__main__':
    arguments = sys.argv[sys.argv.index('--')+1:]
    render(*arguments)
