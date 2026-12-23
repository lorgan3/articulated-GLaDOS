// Generated from the CAD model. Do not edit by hand.
#pragma once

struct JointDef {
  const char *name;
  int design_min;   // the design range, joint degrees
  int design_max;
  int start;        // the hanging pose, the firmware's home and the assembly pose
  int servo_home;   // the servo command (0..180) at start
  float servo_per_deg;  // servo degrees per joint degree (sign = turn direction)
};

constexpr int JOINT_COUNT = 4;
constexpr JointDef JOINT_DEFS[JOINT_COUNT] = {
  {"lift", 0, 60, 0, 17, 2.444444f},
  {"bend", -20, 60, -20, 170, -2},
  {"roll", -45, 45, 0, 90, 1},
  {"yaw", -90, 90, 0, 90, -1},
};
