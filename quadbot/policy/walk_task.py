"""mjlab task "Quad-Walk": teach the ME193 quadruped to walk forward.

Same robot as the plain-MuJoCo scripts: load_robot.build_spec() (calibrated 12-06 against the real robot:
kp 6, stall 0.18 N*m, feet = 5 mm spheres with friction 1.0). The robot starts in the firmware's walking home pose.

The robot's FRONT is world -y. The policy sees only what the real robot has: the MPU-6050 (angular velocity, gravity direction), its last action
and a gait clock / foot schedule (20 inputs). It outputs 8 corrections to the firmware gait.

Rewards follow the standard recipe for RL quadrupeds:
  * velocity tracking with exponential kernels (legged_gym / mjlab's Go1 velocity task),
  * a per-foot contact schedule (Margolis & Agrawal, "Walk These Ways", 2022): each foot is told WHEN to be in the
    air, and is penalized for pushing on the floor during its swing or sliding during its stance. The schedule is the
    firmware's creep gait order (RL, FL, RR, FR), so all four legs must step, one at a time,
  * the usual regularizers (orientation, body rates, joint limits, action rate, torque).

Importing this file registers the task "Quad-Walk" (see train.py / make_video.py next to it).
Everything you will want to tune is in the constants block and the reward weights.
"""
from __future__ import annotations

import math
from dataclasses import dataclass
import sys
from pathlib import Path
from typing import TYPE_CHECKING

import torch

_HERE = Path(__file__).resolve().parent
for p in (_HERE, _HERE.parent):                 # load_robot.py: next to this file on the cluster, one up in the repo
  if (p / "load_robot.py").exists():
    sys.path.insert(0, str(p))
    break
import load_robot as lr  # noqa: E402

from mjlab.actuator import BuiltinPdActuatorCfg  # noqa: E402
from mjlab.entity import EntityArticulationInfoCfg, EntityCfg  # noqa: E402
from mjlab.envs import ManagerBasedRlEnvCfg  # noqa: E402
from mjlab.envs.mdp import (  # noqa: E402
  action_rate_l2,
  bad_orientation,
  base_ang_vel,
  base_lin_vel,
  flat_orientation_l2,
  is_alive,
  is_terminated,
  joint_pos_limits,
  joint_pos_rel,
  joint_vel_rel,
  last_action,
  projected_gravity,
  reset_joints_by_offset,
  reset_root_state_uniform,
  root_height_below_minimum,
  time_out,
)
from mjlab.envs.mdp.actions import JointPositionActionCfg  # noqa: E402
from mjlab.envs.mdp.actions.actions import JointPositionAction  # noqa: E402
from mjlab.managers.action_manager import ActionTermCfg  # noqa: E402
from mjlab.managers.event_manager import EventTermCfg  # noqa: E402
from mjlab.managers.observation_manager import ObservationGroupCfg, ObservationTermCfg  # noqa: E402
from mjlab.managers.reward_manager import RewardTermCfg  # noqa: E402
from mjlab.managers.termination_manager import TerminationTermCfg  # noqa: E402
from mjlab.rl import RslRlModelCfg, RslRlOnPolicyRunnerCfg, RslRlPpoAlgorithmCfg  # noqa: E402
from mjlab.scene import SceneCfg  # noqa: E402
from mjlab.sensor import ContactMatch, ContactSensorCfg  # noqa: E402
from mjlab.sim import MujocoCfg, SimulationCfg  # noqa: E402
from mjlab.tasks.registry import register_mjlab_task  # noqa: E402
from mjlab.terrains import TerrainEntityCfg  # noqa: E402
from mjlab.viewer import ViewerConfig  # noqa: E402

if TYPE_CHECKING:
  from mjlab.envs import ManagerBasedRlEnv

# ---- constants you may want to change ----------------------------------------------------------------
# The policy is a RESIDUAL on top of the firmware creep gait (gait.h walkJoints, prototype-2 values from walk.py):
#   servo target = firmware gait target(t) + ACTION_SCALE * action
# so the legs move like the real robot's gait, and RL only learns small corrections that make it walk better.
# (Residual policies on a reference gait: Johannink et al. 2019; Peng et al. 2020 "imitating animals".)
# Same foot path as the firmware (stride, lift, height, sway, bias from walk.py), but a faster cycle:
# period 3.6 s -> 2.7 s = 33% more steps per second (fastest joint 171 -> 228 deg/s; the MG90S can do ~570 deg/s).
FW = dict(period=2.7, stride=39.5, lift=9.9, height=125.2, sway=9.9, gap=0.30, bias=9.9)   # mm / s
ACTION_SCALE = 0.15         # rad (~9 deg): how far RL may move each joint away from the firmware gait
TARGET_SPEED = 0.014        # m/s = stride / period (39.5 mm / 2.7 s). Firmware gait (3.6 s): 4.5 mm/s in mjlab
GAIT_PERIOD = FW["period"]
SWING_FRAC = (1 - FW["gap"]) / 4                 # part of the cycle each foot is in the air (gait.h: sw)
FEET = ("fl_foot", "fr_foot", "rl_foot", "rr_foot")
# gait.h SWING_QUARTER = {FL 1, FR 3, RL 0, RR 2}; each swing starts after the all-feet-down `gap`
SWING_START = {f: (q + FW["gap"]) / 4 for f, q in zip(FEET, (1, 3, 0, 2))}
EPISODE_S = 15.0
MIN_TRUNK_HEIGHT = 0.10     # m; episode ends if the trunk origin drops below this (standing ~0.13).
                            # Was 0.06: the policy learned to lunge and crouch at ~0.07 (12-06).

# Firmware home pose (gait.h homeJoints, GAIT_DEFAULT scaled to prototype 2: foot 9.9 mm ahead, 125.2 mm below hip)
L_UPPER, L_LOWER = 67.2, 67.8                 # mm, measured by walk.py
HOME_X, HOME_Y = 9.9, 125.2                   # mm
# sim -> firmware joint degrees (printed by walk.py, 12-06): joint_deg = offset + sign * sim_deg
OFFSET = {"fl_hip": 2.0, "fl_knee": -0.6, "fr_hip": 2.6, "fr_knee": 0.2,
          "rl_hip": -0.5, "rl_knee": 1.6, "rr_hip": -2.2, "rr_knee": 4.6}
SIGN = {"fl_hip": 1, "fl_knee": -1, "fr_hip": -1, "fr_knee": 1, "rl_hip": 1, "rl_knee": -1, "rr_hip": -1, "rr_knee": 1}
# -------------------------------------------------------------------------------------------------------


def _home_pose() -> dict[str, float]:
  """gait.h legIK for the home foot position, converted to sim joint radians."""
  d = math.hypot(HOME_X, HOME_Y)
  phi = math.atan2(HOME_X, HOME_Y)
  alpha = math.acos((L_UPPER**2 + d * d - L_LOWER**2) / (2 * L_UPPER * d))
  bend = math.pi - math.acos((L_UPPER**2 + L_LOWER**2 - d * d) / (2 * L_UPPER * L_LOWER))
  fw = {}
  for leg in ("fl", "fr", "rl", "rr"):
    front = leg.startswith("f")
    fw[f"{leg}_hip"] = math.degrees(phi + alpha if front else phi - alpha)
    fw[f"{leg}_knee"] = math.degrees(-bend if front else bend)
  return {j: math.radians((fw[j] - OFFSET[j]) * SIGN[j]) for j in lr.JOINTS}


HOME = _home_pose()

# CAL limits from sketch.ino (joint degrees), and the gait.h leg order 0 FL, 1 FR, 2 RL, 3 RR (= lr.JOINTS order)
_CAL_MIN = torch.tensor([-45, -65, -45, -65, -50, -60, -50, -60], dtype=torch.float32)
_CAL_MAX = torch.tensor([50, 60, 50, 60, 45, 75, 45, 75], dtype=torch.float32)
_OFF = torch.tensor([OFFSET[j] for j in lr.JOINTS])
_SGN = torch.tensor([float(SIGN[j]) for j in lr.JOINTS])
_SWING_QUARTER = (1, 3, 0, 2)


def _smooth(x):
  x = torch.clamp(x, 0, 1)
  return x * x * (3 - 2 * x)


def firmware_gait(t: torch.Tensor) -> torch.Tensor:
  """gait.h walkJoints (walking forward, ramping up over the first half cycle), batched over envs.

  t: [B] seconds since the episode started. Returns [B, 8] sim joint angles (radians) in lr.JOINTS order.
  """
  P, g = FW["period"], FW["gap"]
  a = _smooth(t / (P * 0.5))
  ph = torch.remainder(t / P, 1.0)
  sw = (1 - g) / 4
  q = torch.floor(ph * 4)
  w = ph * 4 - q
  sway_now = torch.where(torch.remainder(q, 2) == 1, FW["sway"], -FW["sway"])
  sway = a * (-sway_now + 2 * sway_now * _smooth(w / g))
  out = []
  for leg in range(4):
    s = a * FW["stride"]
    u = torch.remainder(ph - (_SWING_QUARTER[leg] + g) / 4, 1.0)
    swing = u < sw
    k_sw, k_st = u / sw, (u - sw) / (1 - sw)
    x = torch.where(swing, -s / 2 + s * (0.5 - 0.5 * torch.cos(math.pi * k_sw)), s / 2 - s * k_st)
    lift = torch.where(swing, a * FW["lift"] * torch.sin(math.pi * k_sw), torch.zeros_like(t))
    fx, fy = x + sway + FW["bias"], FW["height"] - lift
    d = torch.clamp(torch.hypot(fx, fy), abs(L_UPPER - L_LOWER) + 1.0, L_UPPER + L_LOWER - 0.01)
    phi = torch.atan2(fx, fy)
    alpha = torch.acos(torch.clamp((L_UPPER**2 + d * d - L_LOWER**2) / (2 * L_UPPER * d), -1, 1))
    bend = math.pi - torch.acos(torch.clamp((L_UPPER**2 + L_LOWER**2 - d * d) / (2 * L_UPPER * L_LOWER), -1, 1))
    front = leg < 2
    out += [torch.rad2deg(phi + alpha if front else phi - alpha), torch.rad2deg(-bend if front else bend)]
  fw = torch.stack(out, dim=-1)
  fw = torch.max(torch.min(fw, _CAL_MAX.to(t.device)), _CAL_MIN.to(t.device))
  return torch.deg2rad((fw - _OFF.to(t.device)) * _SGN.to(t.device))


class FirmwareResidualAction(JointPositionAction):
  """Servo target = firmware gait target at this moment + ACTION_SCALE * policy action."""

  def __init__(self, cfg, env):
    super().__init__(cfg=cfg, env=env)
    self._walk_env = env
    order = [next(i for i, j in enumerate(lr.JOINTS) if n.endswith(j)) for n in self._target_names]
    self._order = torch.tensor(order, device=self.device)

  def process_actions(self, actions: torch.Tensor):
    self._raw_actions[:] = actions
    t = self._walk_env.episode_length_buf.float() * self._walk_env.step_dt
    self._processed_actions = firmware_gait(t)[:, self._order] + actions * self._scale


@dataclass(kw_only=True)
class FirmwareResidualActionCfg(JointPositionActionCfg):
  def build(self, env):
    return FirmwareResidualAction(self, env)


def _servo_kv() -> float:
  """The damping the plain-MuJoCo sim gets from dampratio=1 (so mjlab's servo is the same calibrated servo)."""
  model, _ = lr.load_robot(verbose=False)
  return float(-model.actuator_biasprm[model.actuator(lr.JOINTS[0]).id, 2])


KV = _servo_kv()
TRUNK = lr.build_spec(lr.ROBOT)[1][0].name     # the trunk body (named after its first CAD part)


def _get_spec():
  spec, _ = lr.build_spec(lr.ROBOT)
  for actuator in list(spec.actuators):     # mjlab adds its own servos (below)
    spec.delete(actuator)
  return spec


def _robot_cfg() -> EntityCfg:
  return EntityCfg(
    spec_fn=_get_spec,
    init_state=EntityCfg.InitialStateCfg(pos=(0.0, 0.0, 0.145), joint_pos=HOME, joint_vel={".*": 0.0}),
    articulation=EntityArticulationInfoCfg(
      actuators=(
        BuiltinPdActuatorCfg(
          target_names_expr=(".*",), stiffness=lr.KP, damping=KV, effort_limit=lr.FORCE_LIMIT,
          armature=lr.ARMATURE, frictionloss=lr.FRICTIONLOSS,
        ),
      ),
    ),
  )


# ---- observations and rewards ---------------------------------------------------------------------------


def _forward_heading(env: ManagerBasedRlEnv) -> tuple[torch.Tensor, torch.Tensor]:
  """The robot's front direction in the world (x, y). The front is the trunk's -y axis."""
  w, x, y, z = env.scene["robot"].data.root_link_quat_w.unbind(-1)
  fx = -(2 * (x * y - w * z))
  fy = -(1 - 2 * (x * x + z * z))
  return fx, fy


def gait_clock(env: ManagerBasedRlEnv) -> torch.Tensor:
  """[sin, cos] of a GAIT_PERIOD clock, so the policy can time a periodic gait."""
  t = env.episode_length_buf.float() * env.step_dt
  phase = 2 * math.pi * t / GAIT_PERIOD
  return torch.stack([torch.sin(phase), torch.cos(phase)], dim=-1)


def _body_velocity(env: ManagerBasedRlEnv) -> tuple[torch.Tensor, torch.Tensor]:
  """Forward and sideways speed in the robot's own frame (front = trunk -y, left = trunk +x)."""
  v = env.scene["robot"].data.root_link_lin_vel_b
  return -v[:, 1], v[:, 0]


def track_velocity(env: ManagerBasedRlEnv) -> torch.Tensor:
  """exp(-error^2 / std^2): 1 when walking straight ahead at TARGET_SPEED (Go1 velocity task: track_linear_velocity)."""
  fwd, side = _body_velocity(env)
  err = torch.square(fwd - TARGET_SPEED) + torch.square(side)
  return torch.exp(-err / (0.5 * TARGET_SPEED) ** 2)


def body_sway(env: ManagerBasedRlEnv) -> torch.Tensor:
  """Penalize the body surging back and forth / side to side around the target speed (in units of TARGET_SPEED).

  Unlike track_velocity (which saturates), this keeps growing with bigger swings, so large sways cost the most.
  """
  fwd, side = _body_velocity(env)
  return (torch.square(fwd - TARGET_SPEED) + torch.square(side)) / TARGET_SPEED**2


def track_yaw_rate(env: ManagerBasedRlEnv) -> torch.Tensor:
  """exp(-yaw_rate^2 / std^2): 1 when not turning (Go1 velocity task: track_angular_velocity, command = 0)."""
  wz = env.scene["robot"].data.root_link_ang_vel_b[:, 2]
  return torch.exp(-torch.square(wz) / 0.2**2)


def heading_error(env: ManagerBasedRlEnv) -> torch.Tensor:
  fx, fy = _forward_heading(env)
  return torch.square(torch.atan2(fx, -fy))     # 0 when facing world -y (the start heading)


def body_roll_pitch_rate(env: ManagerBasedRlEnv) -> torch.Tensor:
  """legged_gym ang_vel_xy: penalize rocking."""
  return torch.sum(torch.square(env.scene["robot"].data.root_link_ang_vel_b[:, :2]), dim=1)


def servo_torque(env: ManagerBasedRlEnv) -> torch.Tensor:
  """Sum of squared servo torques (N*m^2), as the joints actually feel them (after the 0.18 N*m clamp)."""
  return torch.sum(torch.square(env.scene["robot"].data.qfrc_actuator), dim=1)


def desired_swing(env: ManagerBasedRlEnv) -> torch.Tensor:
  """[B, 4] 1 where the schedule wants that foot in the air right now (FEET order)."""
  t = env.episode_length_buf.float() * env.step_dt
  cycle = torch.remainder(t / GAIT_PERIOD, 1.0)[:, None]
  start = torch.tensor([SWING_START[f] for f in FEET], device=env.device)
  return (torch.remainder(cycle - start, 1.0) < SWING_FRAC).float()


_FOOT_INDEX: dict = {}


def _feet(env: ManagerBasedRlEnv) -> tuple[torch.Tensor, torch.Tensor, torch.Tensor]:
  """Per foot, in FEET order: contact force magnitude (N), in-contact flag, horizontal foot speed (m/s)."""
  sensor = env.scene["feet_contact"]
  robot = env.scene["robot"]
  if not _FOOT_INDEX:
    names = sensor.primary_names
    _FOOT_INDEX["sensor"] = [next(i for i, n in enumerate(names) if n.endswith(f)) for f in FEET]
    _FOOT_INDEX["geom"] = robot.find_geoms(FEET, preserve_order=True)[0]
  si = _FOOT_INDEX["sensor"]
  force = torch.norm(sensor.data.force[:, si, :], dim=-1)
  contact = (sensor.data.found[:, si] > 0).float()
  speed = torch.norm(robot.data.geom_lin_vel_w[:, _FOOT_INDEX["geom"], :2], dim=-1)
  return force, contact, speed


def swing_foot_force(env: ManagerBasedRlEnv) -> torch.Tensor:
  """Walk These Ways 'tracking_contacts_shaped_force': a foot scheduled to swing should carry no weight."""
  force, _, _ = _feet(env)
  return torch.sum(desired_swing(env) * (1 - torch.exp(-torch.square(force / 1.0))), dim=1)


def stance_foot_slip(env: ManagerBasedRlEnv) -> torch.Tensor:
  """Walk These Ways 'tracking_contacts_shaped_vel': a foot scheduled to stand should not slide."""
  _, contact, speed = _feet(env)
  stance = 1 - desired_swing(env)
  return torch.sum(stance * contact * (1 - torch.exp(-torch.square(speed / 0.02))), dim=1)


def residual_size(env: ManagerBasedRlEnv) -> torch.Tensor:
  """Stay close to the firmware gait unless deviating clearly helps."""
  return torch.sum(torch.square(env.action_manager.action), dim=1)


def feet_air_time(env: ManagerBasedRlEnv) -> torch.Tensor:
  """legged_gym feet_air_time: at each touch-down, reward (air time - 0.2 s). Every foot that steps earns it."""
  sensor = env.scene["feet_contact"]
  if not _FOOT_INDEX:
    _feet(env)                                   # fills the foot index cache
  si = _FOOT_INDEX["sensor"]
  first = sensor.compute_first_contact(dt=env.step_dt)[:, si].float()
  return torch.sum((sensor.data.last_air_time[:, si] - 0.2) * first, dim=1)


# ---- environment ----------------------------------------------------------------------------------------


def quad_walk_env_cfg(play: bool = False) -> ManagerBasedRlEnvCfg:
  # The policy (actor) sees only what the real robot has: the MPU-6050 (gyro + accelerometer), its own previous
  # output, and a timer. MG90S servos do not report their angle or speed, so joint_pos/joint_vel are NOT inputs.
  actor_terms = {
    "ang_vel": ObservationTermCfg(func=base_ang_vel),            # MPU-6050 gyro
    "gravity": ObservationTermCfg(func=projected_gravity),       # MPU-6050 accelerometer
    "last_action": ObservationTermCfg(func=last_action),         # remembered
    "clock": ObservationTermCfg(func=gait_clock),                # timer
    "swing_schedule": ObservationTermCfg(func=desired_swing),    # timer
  }
  # The critic only exists during training (never on the robot), so it may use sim-only information.
  critic_terms = {
    **actor_terms,
    "joint_pos": ObservationTermCfg(func=joint_pos_rel),
    "joint_vel": ObservationTermCfg(func=joint_vel_rel),
    "lin_vel": ObservationTermCfg(func=base_lin_vel),
  }
  observations = {
    "actor": ObservationGroupCfg(actor_terms, enable_corruption=not play),
    "critic": ObservationGroupCfg(critic_terms),
  }

  actions: dict[str, ActionTermCfg] = {
    "joints": FirmwareResidualActionCfg(
      entity_name="robot", actuator_names=(".*",), scale=ACTION_SCALE, use_default_offset=True
    ),
  }

  events = {
    "reset_pose": EventTermCfg(
      func=reset_root_state_uniform, mode="reset",
      params={"pose_range": {"yaw": (-0.1, 0.1)}, "velocity_range": {}},
    ),
    "reset_joints": EventTermCfg(
      func=reset_joints_by_offset, mode="reset",
      params={"position_range": (-0.05, 0.05), "velocity_range": (0.0, 0.0)},
    ),
  }

  rewards = {
    # task (Go1 velocity task style: exponential tracking kernels)
    "track_velocity": RewardTermCfg(func=track_velocity, weight=2.0),
    "track_yaw_rate": RewardTermCfg(func=track_yaw_rate, weight=0.5),
    "body_sway": RewardTermCfg(func=body_sway, weight=-0.1),
    "heading": RewardTermCfg(func=heading_error, weight=-1.0),
    # gait (Walk These Ways contact schedule + legged_gym air time): all four feet step, in the creep order
    "swing_foot_force": RewardTermCfg(func=swing_foot_force, weight=-1.0),
    "stance_foot_slip": RewardTermCfg(func=stance_foot_slip, weight=-0.5),
    "air_time": RewardTermCfg(func=feet_air_time, weight=1.0),
    # regularizers (legged_gym / Go1)
    "upright": RewardTermCfg(func=flat_orientation_l2, weight=-2.0),
    "roll_pitch_rate": RewardTermCfg(func=body_roll_pitch_rate, weight=-0.05),
    "joint_limits": RewardTermCfg(func=joint_pos_limits, weight=-1.0),
    "action_rate": RewardTermCfg(func=action_rate_l2, weight=-0.01),
    "residual": RewardTermCfg(func=residual_size, weight=-0.05),
    "torque": RewardTermCfg(func=servo_torque, weight=-1.0),
    "fell": RewardTermCfg(func=is_terminated, weight=-10.0),
    # Survival bonus, larger than the per-step penalties can add up to. Without it (12-06 run) every step cost
    # reward, so the best policy was to sink until the episode ended at ~6 s (legged_gym avoids this the same way,
    # by keeping the per-step reward positive: its `only_positive_rewards` option).
    "alive": RewardTermCfg(func=is_alive, weight=3.0),
  }

  terminations = {
    "time_out": TerminationTermCfg(func=time_out, time_out=True),
    "tipped_over": TerminationTermCfg(func=bad_orientation, params={"limit_angle": math.radians(60.0)}),
    "trunk_low": TerminationTermCfg(func=root_height_below_minimum, params={"minimum_height": MIN_TRUNK_HEIGHT}),
  }

  return ManagerBasedRlEnvCfg(
    scene=SceneCfg(
      terrain=TerrainEntityCfg(terrain_type="plane"),
      entities={"robot": _robot_cfg()},
      sensors=(
        ContactSensorCfg(                 # which feet touch the floor, with what force, for how long
          name="feet_contact",
          primary=ContactMatch(mode="geom", pattern=FEET, entity="robot"),
          secondary=ContactMatch(mode="body", pattern="terrain"),
          fields=("found", "force"),
          reduce="netforce",
          num_slots=1,
          track_air_time=True,
        ),
      ),
      num_envs=1,
      env_spacing=1.0,
    ),
    observations=observations,
    actions=actions,
    events=events,
    rewards=rewards,
    terminations=terminations,
    viewer=ViewerConfig(
      origin_type=ViewerConfig.OriginType.ASSET_BODY,
      entity_name="robot",
      body_name=TRUNK,
      distance=0.8,
      elevation=-20.0,
      azimuth=30.0,
    ),
    sim=SimulationCfg(mujoco=MujocoCfg(timestep=0.002)),   # same timestep the calibration used
    decimation=10,                                          # policy at 50 Hz, like the firmware gait
    episode_length_s=1e10 if play else EPISODE_S,
  )


def quad_walk_ppo_runner_cfg() -> RslRlOnPolicyRunnerCfg:
  return RslRlOnPolicyRunnerCfg(
    actor=RslRlModelCfg(
      hidden_dims=(128, 128),
      activation="elu",
      obs_normalization=True,
      distribution_cfg={"class_name": "GaussianDistribution", "init_std": 0.5, "std_type": "scalar"},
    ),
    critic=RslRlModelCfg(hidden_dims=(128, 128), activation="elu", obs_normalization=True),
    algorithm=RslRlPpoAlgorithmCfg(
      value_loss_coef=1.0,
      use_clipped_value_loss=True,
      clip_param=0.2,
      entropy_coef=0.005,
      num_learning_epochs=5,
      num_mini_batches=4,
      learning_rate=1.0e-3,
      schedule="adaptive",
      gamma=0.99,
      lam=0.95,
      desired_kl=0.01,
      max_grad_norm=1.0,
    ),
    experiment_name="quad_walk",
    logger="tensorboard",
    save_interval=100,
    num_steps_per_env=24,
    max_iterations=1000,
  )


register_mjlab_task(
  task_id="Quad-Walk",
  env_cfg=quad_walk_env_cfg(),
  play_env_cfg=quad_walk_env_cfg(play=True),
  rl_cfg=quad_walk_ppo_runner_cfg(),
)