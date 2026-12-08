// legs.h - shared types + picks the leg prototype's numbers.
//
// Set LEGS in sketch.ino (right above #include "legs.h"):
//   1 = prototype1: 42 / 40 mm links (Sessions 3-6, 12-03..12-05; all motions tested on the robot)
//   2 = prototype2: 67.2 / 53.134 mm links (12-07)
// Each legs_prototypeN.h holds everything that depends on the legs: L_UPPER / L_LOWER,
// CAL[] (offsets, directions, limits), the pose angles, GAIT_DEFAULT, the gait_set height
// range and the motion constants. The math (gait.h) and the sketch logic are shared.
// CAL offsets/directions belong to the servos + horns, so keep them the same in every
// prototype file unless a horn is refitted for one build only.
#pragma once
#include <stdint.h>

#ifndef LEGS
#error "define LEGS (1 or 2) before including legs.h"
#endif

const int N_JOINTS = 8;                            // joint index 0-7 (PCA channel: JOINT_CH in sketch.ino)
struct JointCal { int8_t offset, dir, minDeg, maxDeg; };
struct Pose { int8_t fh, fk, rh, rk; };            // front (hip, knee), rear (hip, knee), joint deg

struct GaitParams {
  float period;   // s, one full gait cycle (every leg steps once) = one "step" for walk/turn
  float stride;   // mm, how far a foot travels per cycle
  float lift;     // mm, foot lift during swing
  float height;   // mm, hip height while walking (home pose of every motion)
  float sway;     // mm, fore/aft body shift before each leg lifts
  float gap;      // 0..1, part of each quarter cycle with all 4 feet down (sway happens here)
  float bias;     // mm, constant fore/aft offset of every foot (+ = feet forward = body/COM BACK).
                  //     The robot is front heavy (RQD2, 12-03), so a + bias moves the COM back
                  //     over the support feet. Part of the home pose, so all motions use it.
  float turnStride; // mm per cycle for each side when turning (skid steer; smaller than walking)
  float turnSway;   // mm, sway while turning (skid-steered feet make the support triangle smaller)
  float waveLean;   // mm, wave: how far the REAR feet move forward under the body (front feet +4)
  float waveFlKnee; // deg, wave: straighten the FL knee by this much while FR is up, so the FL
                    //      foot presses firmly on the floor (RQD2, 12-03: it bent too much)
  float roll;       // mm, walk/turn only: RIGHT feet this much closer to the hips (right side lower),
                    //      so the body leans right and the COM moves right (~1 mm per mm). 12-08: the
                    //      robot stands ~1.2 deg left-side-down and slipped whenever a LEFT leg was up.
                    //      Last member: a GAIT_DEFAULT that leaves it out gets 0 (prototype1).
};

#if LEGS == 1
#include "legs_prototype1.h"
#elif LEGS == 2
#include "legs_prototype2.h"
#else
#error "LEGS must be 1 or 2"
#endif
