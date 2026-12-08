
import bpy
import sys

argv = sys.argv[sys.argv.index("--") + 1:]
in_path, out_path = argv[0], argv[1]

bpy.ops.wm.open_mainfile(filepath=in_path)
bpy.ops.export_scene.gltf(filepath=out_path, export_format='GLB')
