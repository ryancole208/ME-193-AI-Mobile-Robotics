"""Load the ME193 quadruped from the Onshape export, ready to simulate.

Every other script does:   from load_robot import load_robot;  model, data = load_robot()

What load_robot() does to the exported model:
  * adds a freejoint to the trunk so the robot can move,
  * keeps the exported masses and inertias exactly as they are,
  * sets all 8 servos (actuators + joints) to the MG90S values below,
  * turns off collisions on every CAD mesh (the UNO Q model alone has hundreds of parts) and instead gives
      - the trunk one simple box collider (so a fall onto the body is still visible),
      - each lower leg a small sphere at its tip (the foot),
  * places the robot with its feet FOOT_CLEARANCE above the floor.

Directions (from robot.xml): the robot's FRONT is world -y, its left side is world +x, up is +z.

Run it on its own to print a summary:   python3 runIt.py --gpu --with 10_quadruped/onshape 10_quadruped/load_robot.py
"""
from pathlib import Path

import mujoco
import numpy as np

# ---- servo model (MG90S on ~4.8 V) and contact settings ---------------------------------------------------
KP = 6.0               # N*m/rad, position gain. CALIBRATED 12-06 (sweep.py): kp 6 + stall 0.18 walks the firmware
                       # gait 49 mm in 4 cycles, real robot ~50 mm. (kp 3: 23 mm.)
                       # A real hobby servo reaches full torque within a few degrees
                       # of error; kp=1 let the legs sag ~7 deg under load (12-06 walk test).
DAMPRATIO = 1.0        # critical damping
FORCE_LIMIT = 0.18     # N*m, MG90S stall torque at 4.8 V = what the servo can physically push.
                       # 0.12 (derated) and 0.10 (pass) are now heat-warning lines in the plots, not a hard cap.
HEAT_LIMIT = 0.12      # N*m, sustained torque above this overheats an MG90S
ARMATURE = 0.002       # rotor inertia seen at the joint
FRICTIONLOSS = 0.01    # N*m, gearbox friction
FOOT_RADIUS = 0.005    # m
FOOT_FRICTION = 1.0    # try 0.5 too: PLA on a table is slippery
LEG_RADIUS = 0.004     # m, collision capsules along the legs
LEG_GAP = 0.012        # m, the lower-leg capsule ends this far before the foot tip
FOOT_CLEARANCE = 0.005 # m, feet start this far above the floor

JOINTS = ["fl_hip", "fl_knee", "fr_hip", "fr_knee", "rl_hip", "rl_knee", "rr_hip", "rr_knee"]
KNEES = [j for j in JOINTS if j.endswith("knee")]

# robot.xml lives in onshape/ next to this file (that's also how runIt.py lays the files out on the cluster)
_HERE = Path(__file__).resolve().parent
SCENE = _HERE / "onshape" / "scene.xml"        # robot + floor (plain MuJoCo scripts)
ROBOT = _HERE / "onshape" / "robot.xml"        # robot only (mjlab adds its own floor)


def _mesh_points_in_body(model, body_id):
    """All mesh vertices of one body's geoms, expressed in that body's frame. Shape (N, 3)."""
    pts = []
    rot = np.zeros(9)
    for g in range(model.ngeom):
        if model.geom_bodyid[g] != body_id or model.geom_type[g] != mujoco.mjtGeom.mjGEOM_MESH:
            continue
        m = model.geom_dataid[g]
        verts = model.mesh_vert[model.mesh_vertadr[m]: model.mesh_vertadr[m] + model.mesh_vertnum[m]]
        mujoco.mju_quat2Mat(rot, model.geom_quat[g])
        pts.append(verts @ rot.reshape(3, 3).T + model.geom_pos[g])
    return np.concatenate(pts)


def _build_spec(xml):
    spec = mujoco.MjSpec.from_file(str(xml))
    trunk = spec.worldbody.first_body()
    if trunk.name == "":                              # the floor and light are not bodies, so this is the robot
        raise RuntimeError("could not find the robot's trunk body")
    if not any(j.type == mujoco.mjtJoint.mjJNT_FREE for j in spec.joints):
        trunk.add_freejoint()
    return spec, trunk


def build_spec(xml=SCENE):
    """The edited MjSpec (freejoint, servo settings, trunk box, foot spheres), not compiled. Returns (spec, extras)."""
    # Pass 1: compile the raw export once, only to measure the geometry (trunk size, foot positions).
    spec, trunk = _build_spec(xml)
    raw = spec.compile()
    trunk_pts = _mesh_points_in_body(raw, raw.body(trunk.name).id)
    lo, hi = trunk_pts.min(axis=0), trunk_pts.max(axis=0)
    foot_pos = {}
    for knee in KNEES:
        body = raw.jnt_bodyid[raw.joint(knee).id]
        pts = _mesh_points_in_body(raw, body)
        foot_pos[knee] = pts[np.argmax(np.linalg.norm(pts, axis=1))]   # farthest point from the knee axle = the tip

    # Pass 2: edit the spec.
    spec, trunk = _build_spec(xml)
    for g in spec.geoms:                              # no CAD mesh collides with anything ...
        if g.type == mujoco.mjtGeom.mjGEOM_MESH:
            g.contype, g.conaffinity = 0, 0
    trunk.add_geom(                                   # ... except one box for the trunk
        name="trunk_box", type=mujoco.mjtGeom.mjGEOM_BOX,
        size=(hi - lo) / 2, pos=(hi + lo) / 2,
        contype=1, conaffinity=1, group=3, rgba=[1, 0, 0, 0.2], mass=0)
    for knee in KNEES:                                # ... and a sphere at each foot
        leg_body = spec.joint(knee).parent
        leg_body.add_geom(
            name=knee.replace("knee", "foot"), type=mujoco.mjtGeom.mjGEOM_SPHERE,
            size=[FOOT_RADIUS, 0, 0], pos=foot_pos[knee],
            contype=1, conaffinity=1, friction=[FOOT_FRICTION, 0.005, 0.0001],
            rgba=[1, 0.5, 0, 1], mass=0)
        # Solid legs (12-06): with only the feet colliding, the RL policy learned to kneel THROUGH the floor.
        # A thin capsule along each upper and lower leg makes knees and shins hit the floor like the real legs.
        # The lower-leg capsule stops LEG_GAP short of the foot, so standing and walking still touch only the feet.
        knee_pos = np.array(leg_body.pos)                         # knee axle, in the upper leg's frame
        upper_body = leg_body.parent
        upper_body.add_geom(
            name=knee.replace("knee", "thigh"), type=mujoco.mjtGeom.mjGEOM_CAPSULE,
            fromto=[0, 0, 0, *knee_pos], size=[LEG_RADIUS, 0, 0],
            contype=1, conaffinity=1, group=3, mass=0)
        tip = np.array(foot_pos[knee])
        end = tip * (1 - LEG_GAP / np.linalg.norm(tip))
        leg_body.add_geom(
            name=knee.replace("knee", "shin"), type=mujoco.mjtGeom.mjGEOM_CAPSULE,
            fromto=[0, 0, 0, *end], size=[LEG_RADIUS, 0, 0],
            contype=1, conaffinity=1, group=3, mass=0)
    for name in JOINTS:                               # servo settings, set here so they never depend on the export
        j = spec.joint(name)
        j.armature, j.frictionloss = ARMATURE, FRICTIONLOSS
        a = spec.actuator(name)
        a.gainprm[0] = KP
        a.biasprm[0], a.biasprm[1], a.biasprm[2] = 0, -KP, DAMPRATIO   # positive biasprm[2] = dampratio (turned into kv at compile)
        a.forcerange = [-FORCE_LIMIT, FORCE_LIMIT]
        a.forcelimited = mujoco.mjtLimited.mjLIMITED_TRUE

    return spec, (trunk, lo, hi, foot_pos)


def load_robot(verbose=True):
    """Return (model, data) for the quadruped, standing at neutral with feet FOOT_CLEARANCE above the floor."""
    spec, (trunk, lo, hi, foot_pos) = build_spec(SCENE)
    model = spec.compile()
    data = mujoco.MjData(model)

    # Stand at neutral (all targets 0) and lower the robot until the lowest foot is FOOT_CLEARANCE above the floor.
    data.ctrl[:] = 0
    mujoco.mj_forward(model, data)
    feet = [model.geom(k.replace("knee", "foot")).id for k in KNEES]
    lowest_foot = min(data.geom_xpos[f, 2] for f in feet) - FOOT_RADIUS
    data.qpos[2] += FOOT_CLEARANCE - lowest_foot
    mujoco.mj_forward(model, data)

    if verbose:
        trunk_id = model.body(trunk.name).id
        print("trunk body:   ", trunk.name)
        print("joints:       ", [model.joint(i).name for i in range(model.njnt) if model.joint(i).name])
        print("actuators:    ", [model.actuator(i).name for i in range(model.nu)])
        a0 = model.actuator(JOINTS[0])
        print(f"servo check:   kp={a0.gainprm[0]:.3f}  kv={-a0.biasprm[2]:.4f}  forcerange={a0.forcerange}  "
              f"armature={model.dof_armature[model.joint(JOINTS[0]).dofadr[0]]}  "
              f"frictionloss={model.dof_frictionloss[model.joint(JOINTS[0]).dofadr[0]]}")
        print(f"total mass:    {model.body_subtreemass[trunk_id] * 1000:.1f} g")
        print(f"trunk box:     {(hi - lo) * 1000} mm (x, y, z)")
        print("foot tips in each lower leg's frame (mm):")
        for k in KNEES:
            print(f"   {k.replace('knee', 'foot'):8s} {np.round(foot_pos[k] * 1000, 1)}  "
                  f"(knee-to-foot {np.linalg.norm(foot_pos[k]) * 1000:.1f} mm)")
        box_bottom = data.geom_xpos[model.geom("trunk_box").id, 2] - (hi - lo)[2] / 2
        print(f"neutral pose:  trunk origin {(data.qpos[2] - FOOT_CLEARANCE) * 1000:.1f} mm above the feet, "
              f"trunk box bottom {(box_bottom - FOOT_CLEARANCE) * 1000:.1f} mm above the feet")
        print(f"collision geoms: {int(np.sum(model.geom_contype > 0))} (floor + trunk box + 4 feet + 8 leg capsules = 14)")
    return model, data


if __name__ == "__main__":
    load_robot()