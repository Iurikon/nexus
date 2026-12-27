"""Render raw frames. Runs in Blender:

blender -b --factory-startup --python-exit-code 1 --python art/render.py --
    [--theme ID] [--only NAME[,NAME...]] [--out DIR] [--save-blend FILE] [--frame N]
"""
import argparse
import importlib
import os
import shutil
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.dont_write_bytecode = True

import bpy

import spec


def parse():
    argv = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
    ap = argparse.ArgumentParser(prog="render.py")
    ap.add_argument("--theme", default="nexus")
    ap.add_argument("--only")
    ap.add_argument("--out")
    ap.add_argument("--save-blend")
    ap.add_argument("--frame", type=int, help="this frame only, for quick looks")
    args = ap.parse_args(argv)
    try:
        spec.use(args.theme)
        args.names = spec.select(args.only)
    except ValueError as e:
        print(e, file=sys.stderr)
        sys.exit(2)
    args.out = os.path.abspath(args.out or spec.RAW_DIR)
    return args


def load_builders():
    if spec.THEME == "nexus":
        import agents
        import environment
        return environment, agents
    environment = importlib.import_module(f"themes.{spec.THEME}.environment")
    agents = importlib.import_module(f"themes.{spec.THEME}.agents")
    return environment, agents


def main():
    args = parse()
    import lib
    environment, agents = load_builders()

    start = time.time()
    scene = lib.setup_scene()
    collections = {}
    for name in args.names:
        t = time.time()
        s = spec.SPRITES[name]
        col = bpy.data.collections.new(name)
        scene.collection.children.link(col)
        collections[name] = col
        scene.camera = lib.make_camera(name, col)
        scene.render.resolution_x = s["frame_w"] * spec.SUPERSAMPLE
        scene.render.resolution_y = s["frame_h"] * spec.SUPERSAMPLE

        role = name.split("_")[1] if name.startswith("agent_") else None
        kit = lib.Kit(name, col, role)
        build = agents.build if role else environment.BUILDERS[name]

        folder = os.path.join(args.out, name)
        shutil.rmtree(folder, ignore_errors=True)
        os.makedirs(folder)
        most = 0
        for i in range(s["frames"]) if args.frame is None else [args.frame % s["frames"]]:
            kit.reset()
            build(kit, i, s["frames"])
            bpy.context.view_layer.update()
            most = max(most, lib.triangles(kit.objects))
            scene.render.filepath = os.path.join(folder, f"{i:02d}.png")
            bpy.ops.render.render(write_still=True)
        if most > spec.MAX_TRIANGLES:
            raise RuntimeError(f"{name}: {most} triangles, at most {spec.MAX_TRIANGLES}")
        kit.reset()
        if args.save_blend:
            build(kit, 0, s["frames"])
            col.hide_render = col.hide_viewport = True
        lib.purge()
        print(f"[render] {name}: {s['frames']} frames, {most} triangles, "
              f"{time.time() - t:.1f} s", flush=True)

    if args.save_blend:
        first = args.names[0]
        collections[first].hide_render = collections[first].hide_viewport = False
        scene.camera = bpy.data.objects[f"cam_{first}"]
        path = os.path.abspath(args.save_blend)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        bpy.context.preferences.filepaths.save_version = 0
        bpy.ops.wm.save_as_mainfile(filepath=path, compress=True)
        print(f"[render] saved {path}")
    print(f"[render] done in {time.time() - start:.1f} s", flush=True)


main()
