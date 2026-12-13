#!/usr/bin/env python3
"""Converts a Garry's Mod (Source engine) animation into a dance for the BYOND body's 12 parts.

Reads the animation with SourceIO (github.com/REDxEYE/SourceIO, MIT): every bone's local position and rotation per
frame. Then:
  1. Forward kinematics on the ValveBiped skeleton gives each joint's position in the model, per frame.
  2. The joints are projected onto the character's front: x along its left (the viewer's right, as the BYOND body
     faces the viewer), y up. Both axes come from the first frame, so the character turning is not cancelled out.
  3. Each body segment's on-screen angle (shoulder to wrist for an arm, wrist to fingers for a hand, hip to knee,
     knee to ankle, pelvis to neck, neck to head) less its angle in the BYOND sprite gives that part's turn.
  4. Each part turns about its joint in the sprite, after the parts it hangs from (a calf about the knee, then with
     its thigh about the hip; an arm, the head and the chest with the chest about the pelvis), and the whole body
     moves with the pelvis, scaled so the legs are as long as the sprite's.
The groin moves with the pelvis but does not turn. The result is, per kept frame, a BYOND matrix (a, b, c, d, e, f: x' = ax + by + c, y' = dx + ey + f, y up, about the
icon's centre) for each part. Depth (moving toward or away from the viewer) and elbow bends are lost: the sprite is
flat and its arm is one piece.

usage: convert_dance.py MODEL.mdl ANIMATION OUT.json [max_steps]
       convert_dance.py --all FOLDER OUTDIR   every full (non-delta) animation in the anim_m_*.mdl models under FOLDER
                                              (ActMod's female models hold the same animations), one OUTDIR/NAME.json each
Needs PYTHONPATH to hold a SourceIO package (its library folder; Blender is not needed).
"""
import json, math, sys

import numpy as np
from SourceIO.library.models.mdl.load_animations import load_animations_from_mdl
from SourceIO.library.models.mdl.v49.mdl_file import MdlV49
from SourceIO.library.shared.content_manager import ContentManager
from SourceIO.library.utils import FileBuffer
from SourceIO.library.utils.tiny_path import TinyPath

B = "ValveBiped.Bip01_"
# The BYOND sprite (icons/body.dmi): joints in icon pixels, y up from the bottom-left corner.
JOINTS = {
    "pelvis": (15.5, 11), "neck": (15.5, 22),
    "r_shoulder": (9, 21), "l_shoulder": (22, 21), "r_wrist": (9, 13), "l_wrist": (22, 13),
    "r_hip": (13, 11), "l_hip": (18, 11), "r_knee": (13, 7), "l_knee": (18, 7),
}
SPRITE_LEG = 11 - 3  # px from hip to ankle
DOWN, UP = -90.0, 90.0  # each segment's angle in the sprite, degrees anticlockwise from the viewer's right


def quat_matrix(x, y, z, w):
    return np.array([
        [1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
        [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
        [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])


def joint_positions(mdl, anim, frame):
    """World position of every bone at a frame, by forward kinematics."""
    world = []
    for i, bone in enumerate(mdl.bones):
        if bone.name in anim.frames:
            pos, rot = anim.frames[bone.name][frame]["pos"], anim.frames[bone.name][frame]["rot"]
        else:
            pos, rot = bone.position, bone.quat
        local = np.identity(4)
        local[:3, :3] = quat_matrix(*rot)
        local[:3, 3] = pos
        world.append(world[bone.parent_id] @ local if bone.parent_id >= 0 else local)
    return {b.name: world[i][:3, 3] for i, b in enumerate(mdl.bones)}


def rot_about(point, degrees):
    """3x3 affine: turn `degrees` anticlockwise about a sprite point, in coordinates about the icon's centre."""
    px, py = point[0] - 16, point[1] - 16
    c, s = math.cos(math.radians(degrees)), math.sin(math.radians(degrees))
    t = np.array([[1, 0, px], [0, 1, py], [0, 0, 1.0]])
    r = np.array([[c, -s, 0], [s, c, 0], [0, 0, 1.0]])
    ti = np.array([[1, 0, -px], [0, 1, -py], [0, 0, 1.0]])
    return t @ r @ ti


def load(path):
    buf = FileBuffer(path)
    mdl = MdlV49.from_buffer(buf)
    return mdl, load_animations_from_mdl(mdl, buf, ContentManager(), TinyPath(path))


def main():
    if sys.argv[1] == "--all":
        convert_all(sys.argv[2], sys.argv[3])
        return
    path, name, out = sys.argv[1], sys.argv[2], sys.argv[3]
    max_steps = int(sys.argv[4]) if len(sys.argv) > 4 else 124
    mdl, anims = load(path)
    anim = next((a for a in anims if a.name.lstrip("@") == name.lstrip("@")), None)
    if anim is None:
        sys.exit(f"no animation {name!r} in {path}")
    write(convert(mdl, anim, max_steps), out)


def convert_all(folder, outdir):
    import os
    done, failed = set(), []
    for dirpath, _, files in sorted(os.walk(folder)):
        for fn in sorted(files):
            if not (fn.startswith("anim_m_") and fn.endswith(".mdl")):
                continue
            mdl, anims = load(os.path.join(dirpath, fn))
            for anim in anims:
                name = anim.name.lstrip("@")
                if anim.is_delta or name in done or anim.frame_count < 2:
                    continue
                try:
                    write(convert(mdl, anim), os.path.join(outdir, name.replace("/", "_") + ".json"))
                    done.add(name)
                except Exception as e:  # an animation missing bones this needs, say
                    failed.append(f"{name}: {e}")
    print(f"converted {len(done)}; failed {len(failed)}")
    for f in failed:
        print("  " + f)


def write(dance, out):
    with open(out, "w") as fp:
        json.dump(dance, fp)
    print(f"{dance['name']}: {dance['source_frames']} frames -> {len(dance['frames'])} steps of {dance['step']} ds")


def convert(mdl, anim, max_steps=124):
    name = anim.name
    # The character's front, from the first frame: up from pelvis to head, its left from right hip to left hip.
    j0 = joint_positions(mdl, anim, 0)
    up = j0[B + "Head1"] - j0[B + "Pelvis"]
    up /= np.linalg.norm(up)
    left = j0[B + "L_Thigh"] - j0[B + "R_Thigh"]
    left -= up * left.dot(up)
    left /= np.linalg.norm(left)
    leg = np.linalg.norm(j0[B + "R_Calf"] - j0[B + "R_Thigh"]) + np.linalg.norm(j0[B + "R_Foot"] - j0[B + "R_Calf"])
    scale = SPRITE_LEG / leg  # sprite px per model unit
    pelvis0 = np.array([j0[B + "Pelvis"].dot(left), j0[B + "Pelvis"].dot(up)])

    step = max(1, math.ceil(anim.frame_count / max_steps))
    frames = []
    for f in range(0, anim.frame_count, step):
        j = joint_positions(mdl, anim, f)
        scr = {k: np.array([v.dot(left), v.dot(up)]) for k, v in j.items()}

        def angle(a, b, rest):
            d = scr[B + b] - scr[B + a]
            return math.degrees(math.atan2(d[1], d[0])) - rest

        a = {
            "chest": angle("Pelvis", "Neck1", UP), "head": angle("Neck1", "Head1", UP),
            "r_arm": angle("R_UpperArm", "R_Hand", DOWN), "l_arm": angle("L_UpperArm", "L_Hand", DOWN),
            "r_hand": angle("R_Hand", "R_Finger2", DOWN), "l_hand": angle("L_Hand", "L_Finger2", DOWN),
            "r_leg": angle("R_Thigh", "R_Calf", DOWN), "l_leg": angle("L_Thigh", "L_Calf", DOWN),
            "r_calf": angle("R_Calf", "R_Foot", DOWN), "l_calf": angle("L_Calf", "L_Foot", DOWN),
        }
        move = (scr[B + "Pelvis"] - pelvis0) * scale
        root = np.array([[1, 0, move[0]], [0, 1, move[1]], [0, 0, 1.0]])
        chest = root @ rot_about(JOINTS["pelvis"], a["chest"])
        m = {"chest": chest, "head": chest @ rot_about(JOINTS["neck"], a["head"] - a["chest"]), "groin": root}
        for s in ("r", "l"):
            arm = chest @ rot_about(JOINTS[s + "_shoulder"], a[s + "_arm"] - a["chest"])
            m[s + "_arm"] = arm
            m[s + "_hand"] = arm @ rot_about(JOINTS[s + "_wrist"], a[s + "_hand"] - a[s + "_arm"])
            thigh = root @ rot_about(JOINTS[s + "_hip"], a[s + "_leg"])
            calf = thigh @ rot_about(JOINTS[s + "_knee"], a[s + "_calf"] - a[s + "_leg"])
            m[s + "_leg"], m[s + "_calf"], m[s + "_foot"] = thigh, calf, calf
        frames.append({k: [round(float(v), 3) for v in (x[0, 0], x[0, 1], x[0, 2], x[1, 0], x[1, 1], x[1, 2])]
                       for k, x in m.items()})

    return {"name": name.lstrip("@"), "step": round(10 * step / anim.fps, 3), "source_frames": anim.frame_count,
            "frames": frames}


if __name__ == "__main__":
    main()
