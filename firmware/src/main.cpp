// GLaDOS controller for an ESP32-C3: four SG90s driven straight from the C3's LEDC, a web UI to pose, calibrate and
// assemble, and Wi-Fi with a captive-portal access point when no known network is in reach. Every page works in
// both modes; nothing is locked behind a setup step. She also speaks: speech streamed to the voice port plays on
// the I2S amp (voice.cpp) and moves her while it plays (talking, below; TALKING.md).
#include <Arduino.h>
#include <ArduinoOTA.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>

#include "joints_gen.h"
#include "pins.h"
#include "voice.h"
#include "web_ui_gz.h"   // generated from web/ by embed_web.py at build time

static const char *HOSTNAME = "glados";
static const IPAddress AP_IP(192, 168, 4, 1);
static const uint32_t STA_CONNECT_MS = 15000;   // at boot: give up on the saved network after this
static const uint32_t STA_LOST_MS = 60000;      // later: open the access point too after this long offline
static const uint32_t AWAKE_MS = 10 * 60000;    // Wi-Fi power saving stays off this long after the last request

static const uint32_t SERVO_HZ = 50;
static const uint8_t SERVO_BITS = 14;
static const uint32_t SERVO_PERIOD_US = 1000000 / SERVO_HZ;
static const uint16_t US_0 = 500, US_180 = 2400;   // SG90 pulse at 0 and 180 deg

// Ramp limits in joint degrees. The yaw carries the whole figure's inertia, so it gets a
// gentler acceleration than the others.
static const float VMAX[JOINT_COUNT] = {120, 120, 180, 180};       // deg/s at speed 100 %
static const float ACCEL[JOINT_COUNT] = {600, 600, 900, 300};      // deg/s^2
// Between the home pose and the view pose (waking, Home), every joint is held to this, whatever the Speed
// slider says: the long swing out of or into the hang is slow.
static const float TRANSIT_VMAX = 30;   // deg/s

// ---------------------------------------------------------------- state
struct JointCfg {        // saved in NVS, per joint
  float min, max;        // the user's limits, joint degrees
  float home;            // where Home and a boot leave the joint, inside the limits; the roll's is level while she talks
};

struct JointState {
  float pos, vel, target;
  float vcap;            // deg/s, 0: none. Set by the move that set the target (TRANSIT_VMAX for waking and Home)
  bool attached;
  int lastDuty;
};

static JointCfg cfg[JOINT_COUNT];
static JointState st[JOINT_COUNT];
static bool liftOn = true;   // saved: false leaves the lift servo out (no pulses, every command to it ignored)
static uint8_t speedPct = 60, eyeLevel = 180;

// The talking motion runs in its own task (talkTask) and the ramp in loop(): whoever writes st[] or a servo holds
// servoLock. While she is awake the talk task owns the servos and the ramp leaves them alone.
static SemaphoreHandle_t servoLock;
enum TalkState : uint8_t { ASLEEP, WAKING, AWAKE };
static volatile TalkState talkState = ASLEEP;
static bool talkMotion = true;             // move while she speaks; off (CLI, MCP) lasts until a restart: no switch in the UI
static uint8_t volumePct = 60;             // saved
static float viewPose[JOINT_COUNT];        // saved: where her eye is on the viewer (roll unused: her head cocks round its home)
static volatile bool talkWakeReq = false;
static float savedPose[JOINT_COUNT];     // saved: the last pose she held still in (the last-pose section)
static bool poseSaved = false;
static int J_LIFT, J_BEND, J_ROLL, J_YAW;  // rows of JOINT_DEFS, found by name at boot

static Preferences prefs;
static WebServer server(80);
static DNSServer dns;
static bool apOn = false, staWanted = false;
static uint32_t staLostSince = 0, restartAt = 0;
static uint32_t lastRequest = 0;   // millis() of the last HTTP request; boot counts as one
static bool wifiAwake = false;
static bool joining = false;       // trying the saved network: at boot, or after it dropped out
static char apSsid[20];
static String savedSsid, savedPass;

static bool isOff(int j) { return j == J_LIFT && !liftOn; }

// ---------------------------------------------------------------- servo math
// joint degrees where the servo reaches 0 and 180: the furthest any limit may go
static void travel(int j, float &lo, float &hi) {
  const JointDef &d = JOINT_DEFS[j];
  float a = d.start + (0 - d.servo_home) / d.servo_per_deg;
  float b = d.start + (180 - d.servo_home) / d.servo_per_deg;
  lo = min(a, b);
  hi = max(a, b);
}

static float servoCmd(int j, float angle) {   // 0..180, what servo.write() would get
  const JointDef &d = JOINT_DEFS[j];
  float s = d.servo_home + d.servo_per_deg * (angle - d.start);
  return constrain(s, 0.0f, 180.0f);
}

static int dutyFor(float cmd) {   // the PWM duty that sends a 0..180 command
  float us = US_0 + (US_180 - US_0) * cmd / 180.0f;
  return lroundf(us * ((1 << SERVO_BITS) - 1) / SERVO_PERIOD_US);
}

static void writeServo(int j) {
  if (isOff(j)) return;
  int duty = dutyFor(servoCmd(j, st[j].pos));
  if (duty != st[j].lastDuty || !st[j].attached) {
    ledcWrite(SERVO_PINS[j], duty);
    st[j].lastDuty = duty;
  }
  st[j].attached = true;
}

static void release(int j) {
  ledcWrite(SERVO_PINS[j], 0);   // no pulses: the SG90 goes limp
  st[j].attached = false;
  st[j].vel = 0;
  st[j].lastDuty = -1;
}

static float clampToLimits(int j, float a) { return constrain(a, cfg[j].min, cfg[j].max); }

static bool holdOn[JOINT_COUNT] = {};   // the joint holds on purpose: set by toAssembly, cleared by setTarget
static void setTarget(int j, float a, float vcap = 0) {
  if (isOff(j)) return;
  holdOn[j] = false;
  st[j].target = clampToLimits(j, a);
  st[j].vcap = vcap;
  if (!st[j].attached) {   // after a release the true position is unknown; resume from the last one
    st[j].vel = 0;
    writeServo(j);
  }
}

// The assembly angle: the joint's start pose, the servo held at its servo_home command (joints_gen.h). Jumps there at once
// and ignores the user's limits (no horn or gear is on yet while assembling).
static void toAssembly(int j) {
  if (isOff(j)) return;
  holdOn[j] = true;
  st[j].pos = st[j].target = JOINT_DEFS[j].start;
  st[j].vel = 0;
  writeServo(j);
}

static void motionTick() {
  static uint32_t last = millis();
  uint32_t now = millis();
  float dt = (now - last) / 1000.0f;
  if (dt < 0.01f) return;
  last = now;
  if (dt > 0.1f) dt = 0.1f;
  for (int j = 0; j < JOINT_COUNT; j++) {
    JointState &s = st[j];
    if (!s.attached) continue;
    float err = s.target - s.pos;
    if (fabsf(err) < 0.05f && fabsf(s.vel) < 1) {
      if (s.pos != s.target) { s.pos = s.target; writeServo(j); }
      s.vel = 0;
      continue;
    }
    float vmax = VMAX[j] * speedPct / 100.0f, a = ACCEL[j];
    if (s.vcap > 0) vmax = min(vmax, s.vcap);
    float vStop = sqrtf(2 * a * fabsf(err));   // fastest speed that still stops at the target
    float want = copysignf(min(vmax, vStop), err);
    float dv = constrain(want - s.vel, -a * dt, a * dt);
    s.vel += dv;
    float step = s.vel * dt;   // may point away from the target while braking out of a reversed move
    if ((step > 0) == (err > 0) && fabsf(step) >= fabsf(err)) {
      s.pos = s.target;
      s.vel = 0;
    } else {
      s.pos += step;
    }
    writeServo(j);
  }
}

// ---------------------------------------------------------------- talking (TALKING.md)
// Four performance channels, all degrees: swing (lift off the view pose, + toward the viewer), roll (head cock),
// gx / gy (glance off the viewer, sideways and up). Each phrase's gesture is a step target; a damped spring per
// channel follows it, the syllable and idle layers ride on top, and the gaze hold maps the sum to joint angles that
// keep the eye on the viewer. Every number here is from the assembly film's simulation, untested on hardware.
enum { SWING, ROLLC, GX, GY };
struct Spring { float x, v, w, z; };   // w = 2 pi hz, z = damping
static Spring spring[4] = {
    {0, 0, 2 * PI * 0.75f, 0.55f},   // swing
    {0, 0, 2 * PI * 1.0f, 0.50f},    // roll
    {0, 0, 2 * PI * 0.6f, 0.65f},    // gx: 0.6 Hz, not the film's 1.3, keeps the yaw under its 300 deg/s^2 (TALKING.md 5)
    {0, 0, 2 * PI * 1.3f, 0.65f},    // gy
};
static float perfTarget[4];
static const float SETTLE[4] = {6, -5, 0, 0};   // after the answer: eased back a little, eye on the viewer
static const float OVERSHOOT = 1.16f;           // the springs' peak over their step (roll's damping 0.5: 16 %)
// Talking skips the ramp (it would flatten the gestures) but keeps a speed clamp per joint, about 1.5x the film's
// peaks, and the yaw's acceleration limit (it turns the whole figure).
static const float TALK_VMAX[JOINT_COUNT] = {160, 210, 120, 150};   // lift, bend, roll, yaw: deg/s
static const uint32_t TALK_SLEEP_MS = 120000;   // no speech this long: stop the idle drift, hold the pose
static const uint32_t WAKE_TIMEOUT_MS = 6000;   // the ramp to the view pose gets this long before talking takes over:
                                                // 90 deg at TRANSIT_VMAX is 3 s

static bool anyMoving();   // status LED section
static void eyeTick(bool speaking, bool awake, float syl, float dt);   // the eye section

static void stepSpring(Spring &s, float target, float dt) {
  for (int k = 0; k < 4; k++) {
    s.v += (s.w * s.w * (target - s.x) - 2 * s.z * s.w * s.v) * dt / 4;
    s.x += s.v * dt / 4;
  }
}

// With the lift off the body stays where it is. The bend alone keeps the eye on the viewer (the lift it misses, undone
// by the same 1.04), and a swing becomes a small nod instead of a lean, + bowing toward the viewer.
static const float NOD = 0.4f;   // bend per degree of swing, a guess: untested on hardware

// performance -> joints: the linear gaze hold (TALKING.md 4), good to 1.8 deg against the film's exact solve
static void gazeHold(const float p[4], float out[JOINT_COUNT]) {
  out[J_LIFT] = viewPose[J_LIFT] + p[SWING];
  out[J_BEND] = viewPose[J_BEND] - 1.04f * p[SWING] + 0.84f * p[GY];
  if (!liftOn) {
    out[J_LIFT] = st[J_LIFT].pos;
    // limited before the nod is added: a view out of the bend's reach would otherwise swallow it
    float bend = clampToLimits(J_BEND, viewPose[J_BEND] + 1.04f * (viewPose[J_LIFT] - st[J_LIFT].pos));
    out[J_BEND] = bend - NOD * p[SWING] + 0.84f * p[GY];
  }
  out[J_ROLL] = cfg[J_ROLL].home + p[ROLLC];   // home is level: it trims a horn fitted a little crooked
  out[J_YAW] = viewPose[J_YAW] + 0.86f * p[GX] - 0.12f * p[ROLLC];
}

// Scale a gesture down as a whole so that, overshoot included, it stays inside the user's limits: the clamp would
// flatten the move instead (TALKING.md 5).
static void fitGesture(float p[4]) {
  const float zero[4] = {0, 0, 0, 0};
  float full[4], base[JOINT_COUNT], peak[JOINT_COUNT];
  for (int c = 0; c < 4; c++) full[c] = p[c] * OVERSHOOT;
  gazeHold(zero, base);
  gazeHold(full, peak);
  float k = 1;
  for (int j = 0; j < JOINT_COUNT; j++) {
    if (!liftOn && j == J_BEND) continue;   // it may rest at its limit, which would scale every gesture to nothing
    float d = peak[j] - base[j];
    if (d > 0.01f) k = min(k, (cfg[j].max - base[j]) / d);
    else if (d < -0.01f) k = min(k, (cfg[j].min - base[j]) / d);
  }
  k = constrain(k, 0.0f, 1.0f);
  for (int c = 0; c < 4; c++) p[c] *= k;
}

static void talkSleepLocked() {   // hold the pose where it is and hand the servos back to the ramp
  if (talkState == ASLEEP) return;
  for (int j = 0; j < JOINT_COUNT; j++) { st[j].target = st[j].pos; st[j].vel = 0; }
  talkState = ASLEEP;
  voiceHold(false);
}

// Taking the servos for a command from the UI: she stops moving to speech until the next answer (or a wake)
struct ServoGuard {
  explicit ServoGuard(bool sleep = true) {
    xSemaphoreTake(servoLock, portMAX_DELAY);
    if (sleep) talkSleepLocked();
  }
  ~ServoGuard() { xSemaphoreGive(servoLock); }
};

static void talkTick(float dt) {
  static bool wasPending = false;
  static uint32_t lastSpeech = 0, phaseAt = 0;
  VoiceCues c;
  voicePoll(c);   // always: the voice's events and timeline run whether she moves or not
  uint32_t now = millis();
  bool startWake = c.wake || talkWakeReq || (c.pending && !wasPending);   // a new answer, not one already running
  talkWakeReq = false;
  wasPending = c.pending;
  if (c.pending) lastSpeech = now;
  ServoGuard g(false);
  if (c.sleep || !talkMotion || (talkState == AWAKE && now - lastSpeech > TALK_SLEEP_MS)) talkSleepLocked();
  if (talkMotion && talkState == ASLEEP && startWake) {   // ramp to the view pose first, the audio waits
    for (int ch = 0; ch < 4; ch++) { perfTarget[ch] = SETTLE[ch]; spring[ch].x = SETTLE[ch]; spring[ch].v = 0; }
    fitGesture(perfTarget);
    for (int ch = 0; ch < 4; ch++) spring[ch].x = perfTarget[ch];
    float a[JOINT_COUNT];
    gazeHold(perfTarget, a);
    for (int j = 0; j < JOINT_COUNT; j++) setTarget(j, a[j], TRANSIT_VMAX);
    talkState = WAKING;
    voiceHold(true);
    phaseAt = lastSpeech = now;
  }
  if (talkState == WAKING && (!anyMoving() || now - phaseAt > WAKE_TIMEOUT_MS)) {
    for (int j = 0; j < JOINT_COUNT; j++) st[j].vel = 0;
    talkState = AWAKE;
    voiceHold(false);
    phaseAt = now;
  }
  static bool spoke = false;
  spoke |= c.pending;
  eyeTick(c.pending, c.pending || talkState != ASLEEP || (spoke && now - lastSpeech < TALK_SLEEP_MS), c.syl, dt);
  if (talkState != AWAKE) return;

  if (c.target) {
    float p[4] = {c.swing, c.roll, c.gx, c.gy};
    fitGesture(p);
    memcpy(perfTarget, p, sizeof p);
  }
  if (c.settle) {
    memcpy(perfTarget, SETTLE, sizeof perfTarget);
    fitGesture(perfTarget);
  }
  float p[4];
  for (int ch = 0; ch < 4; ch++) { stepSpring(spring[ch], perfTarget[ch], dt); p[ch] = spring[ch].x; }
  // syllables and the idle drift (TALKING.md 3); the drift fades in over 2 s so waking has no step
  float t = (now - phaseAt) / 1000.0f, fade = min(1.0f, t / 2);
  p[SWING] += 2.5f * c.syl + fade * 2.0f * sinf(2 * PI * 0.13f * t);
  p[ROLLC] += fade * 2.0f * sinf(2 * PI * 0.07f * t + 1);
  p[GX] += fade * 1.2f * sinf(2 * PI * 0.05f * t + 2);
  float a[JOINT_COUNT];
  gazeHold(p, a);
  for (int j = 0; j < JOINT_COUNT; j++) {
    if (isOff(j)) continue;
    JointState &s = st[j];
    float want = (clampToLimits(j, a[j]) - s.pos) / dt;
    want = constrain(want, -TALK_VMAX[j], TALK_VMAX[j]);
    if (j == J_YAW) {   // brake in time (as motionTick): the acceleration limit alone overshot 70 % and rang
      float err = clampToLimits(j, a[j]) - s.pos;
      want = copysignf(min(fabsf(want), sqrtf(2 * ACCEL[j] * fabsf(err))), err);
      want = constrain(want, s.vel - ACCEL[j] * dt, s.vel + ACCEL[j] * dt);
    }
    s.vel = want;
    s.pos = clampToLimits(j, s.pos + want * dt);
    s.target = s.pos;
    writeServo(j);
  }
}

static void talkTask(void *) {
  const float dt = 1.0f / SERVO_HZ;   // one servo frame
  TickType_t t = xTaskGetTickCount();
  for (;;) {
    vTaskDelayUntil(&t, pdMS_TO_TICKS(1000 / SERVO_HZ));
    talkTick(dt);
  }
}

static const char *talkStateName() {
  return talkState == AWAKE ? "awake" : talkState == WAKING ? "waking" : "asleep";
}

// ---------------------------------------------------------------- the eye
// The eye LED follows the voice, whether she moves or not: a low steady glow asleep, a slow breath while awake and
// quiet, and her syllables while she speaks. eyeLevel (the UI's slider) is the full brightness; for a moment after
// the slider moves the eye shows exactly that, so it can be judged. The factor eases between moods and is squared on
// the way out, roughly how the eye sees brightness; 12-bit PWM keeps the dim end smooth.
static const uint8_t EYE_BITS = 12;
static const float EYE_ASLEEP = 0.35f;               // asleep: about 12 % of full
static const float EYE_BREATH_LO = 0.40f, EYE_BREATH_HZ = 0.25f;  // awake: breathes 0.4..1 (16 % to full) every 4 s
static const float EYE_TALK_LO = 0.45f;              // speaking: 0.45 between syllables, 1 on their peaks
static const uint32_t EYE_PREVIEW_MS = 2500;
static volatile uint32_t eyePreviewUntil = 0;

static void eyeWrite(float f) {
  ledcWrite(EYE_LED_PIN, (uint32_t)(eyeLevel * 16.06f * f * f + 0.5f));   // 255 * 16.06 = 4095
}

static void setEye(uint8_t v) {   // the slider: full brightness, shown for a moment
  eyeLevel = v;
  eyePreviewUntil = millis() + EYE_PREVIEW_MS;
}

static void eyeTick(bool speaking, bool awake, float syl, float dt) {
  static float f = EYE_ASLEEP, t = 0;
  t += dt;
  float want, tau;
  if ((int32_t)(eyePreviewUntil - millis()) > 0) want = 1, tau = 0.05f;
  else if (speaking) want = EYE_TALK_LO + (1 - EYE_TALK_LO) * constrain(syl, 0.0f, 1.0f), tau = 0.04f;
  else if (awake) want = EYE_BREATH_LO + (1 - EYE_BREATH_LO) * 0.5f * (1 - cosf(2 * PI * EYE_BREATH_HZ * t)), tau = 0.4f;
  else want = EYE_ASLEEP, tau = 1.2f;   // falls asleep slowly
  f += (want - f) * min(1.0f, dt / tau);
  eyeWrite(f);
}

// ---------------------------------------------------------------- settings
static void defaultCfg(int j) {
  cfg[j].min = JOINT_DEFS[j].design_min;
  cfg[j].max = JOINT_DEFS[j].design_max;
  cfg[j].home = JOINT_DEFS[j].start;
}

static void saveCfg(int j) {
  char key[8];
  snprintf(key, sizeof key, "j_%s", JOINT_DEFS[j].name);
  prefs.putBytes(key, &cfg[j], sizeof(JointCfg));
}

static void loadCfg(int j) {
  char key[8];
  snprintf(key, sizeof key, "j_%s", JOINT_DEFS[j].name);
  size_t n = prefs.getBytesLength(key);
  defaultCfg(j);
  if (n == sizeof(JointCfg)) {
    prefs.getBytes(key, &cfg[j], sizeof(JointCfg));
  } else if (n == 16) {   // before 2026-12-23: min, max, then the pulse widths and direction; keep the limits
    float old[4];
    if (prefs.getBytes(key, old, sizeof old) != sizeof old) return;
    cfg[j].min = old[0];
    cfg[j].max = old[1];
    cfg[j].home = clampToLimits(j, cfg[j].home);
  }
}

static void loadSettings() {
  prefs.begin("glados", false);
  for (int j = 0; j < JOINT_COUNT; j++) loadCfg(j);
  liftOn = prefs.getUChar("lift_on", 1);
  speedPct = prefs.getUChar("speed", speedPct);
  eyeLevel = prefs.getUChar("eye", eyeLevel);
  volumePct = prefs.getUChar("vol", volumePct);
  // the view pose: the film's (lift 30, bend 41, yaw 30) until one is saved
  viewPose[J_LIFT] = 30; viewPose[J_BEND] = 41; viewPose[J_ROLL] = 0; viewPose[J_YAW] = 30;
  if (prefs.getBytesLength("view") == sizeof viewPose) prefs.getBytes("view", viewPose, sizeof viewPose);
  poseSaved = prefs.getBytesLength("pose") == sizeof savedPose && prefs.getBytes("pose", savedPose, sizeof savedPose);
  savedSsid = prefs.getString("ssid", "");
  savedPass = prefs.getString("pass", "");
}

// ---------------------------------------------------------------- status LED
// The SuperMini's blue LED (single colour, lit when GPIO 8 is low), most urgent first: joining the network blinks,
// a servo moving flickers fast, Wi-Fi awake (power saving off) is steady on, power saving is off. The red LED next
// to it is the power indicator, wired to 3.3 V: software can't switch it.
static const uint32_t JOIN_BLINK_MS = 300;   // half a blink period while joining
static const uint32_t MOVE_BLINK_MS = 60;    // half a flicker period while a servo moves

static bool anyMoving() {
  for (int j = 0; j < JOINT_COUNT; j++)
    if (st[j].attached && fabsf(st[j].pos - st[j].target) > 0.05f) return true;
  return false;
}

// ---------------------------------------------------------------- the last pose
// The SG90s report nothing, so a reboot doesn't know where they are. The pose is saved whenever it holds still
// (asleep, the ramp done) and before an OTA flash or a restart; boot starts from it and ramps to the home pose
// slowly instead of jumping there. A power cut while she is awake loses the pose since she last held still.
static const float POSE_SAVE_DEG = 1;   // save when a joint has moved this far from the saved pose

static void savePose() {
  bool changed = !poseSaved;
  for (int j = 0; j < JOINT_COUNT; j++)
    if (st[j].attached && fabsf(st[j].pos - savedPose[j]) > POSE_SAVE_DEG) changed = true;
  if (!changed) return;
  for (int j = 0; j < JOINT_COUNT; j++) savedPose[j] = st[j].pos;
  prefs.putBytes("pose", savedPose, sizeof savedPose);
  poseSaved = true;
}

// Joints at rest: an SG90 hunts round a steady command (the yaw shook the figure left and right holding still; the
// others buzz now and then). Every joint holds without power (the user: she holds her pose with the servos released),
// so once a joint has stood still a while asleep, its pulses stop; the next move (setTarget, the talking motion) sends
// them again. Not after the assembly angle, which holds a servo on purpose.
static const uint32_t REST_MS = 1500;

static void restTick() {
  static uint32_t stillSince[JOINT_COUNT] = {};
  static_assert(JOINT_COUNT == 4, "stillAt starts as one NAN per joint");
  static float stillAt[JOINT_COUNT] = {NAN, NAN, NAN, NAN};
  for (int j = 0; j < JOINT_COUNT; j++) {
    JointState &s = st[j];
    if (!s.attached || talkState != ASLEEP || holdOn[j] || fabsf(s.pos - s.target) > 0.05f || s.pos != stillAt[j]) {
      stillSince[j] = millis();
      stillAt[j] = s.pos;
      continue;
    }
    if (millis() - stillSince[j] > REST_MS) {
      ServoGuard g(false);
      if (talkState == ASLEEP && s.pos == s.target) release(j);
    }
  }
}

static void poseTick() {   // in loop(): save once a move has ended and she holds still
  static uint32_t last = 0;
  if (millis() - last < 1000) return;
  last = millis();
  if (talkState == ASLEEP && !anyMoving()) savePose();
}

static void statusTick() {
  static int shown = -1;
  bool on;
  if (joining) on = (millis() / JOIN_BLINK_MS) & 1;
  else if (anyMoving()) on = (millis() / MOVE_BLINK_MS) & 1;
  else on = wifiAwake;
  if (on == shown) return;
  if (shown < 0) pinMode(STATUS_LED_PIN, OUTPUT);
  digitalWrite(STATUS_LED_PIN, on ? LOW : HIGH);
  shown = on;
}

// ---------------------------------------------------------------- wifi
// Modem sleep holds each request until the next beacon (100-400 ms), so it is off while the UI is in use: from
// any request until AWAKE_MS after the last one (the UI polls, so an open tab keeps it awake). The first request
// after a quiet spell still pays that delay once.
static void setWifiAwake(bool awake) {
  if (awake == wifiAwake) return;
  WiFi.setSleep(!awake);
  wifiAwake = awake;
  Serial.println(awake ? "wifi awake" : "wifi power saving");
}

static void startAp() {
  if (apOn) return;
  WiFi.mode(WIFI_AP_STA);   // keep the station side so scans work and the saved network can still come back
  WiFi.softAPConfig(AP_IP, AP_IP, IPAddress(255, 255, 255, 0));
  WiFi.softAP(apSsid);      // open network: the captive portal must come up without a password
#if ESP_ARDUINO_VERSION >= ESP_ARDUINO_VERSION_VAL(3, 1, 0)
  WiFi.AP.enableDhcpCaptivePortal();
#endif
  dns.setErrorReplyCode(DNSReplyCode::NoError);
  dns.start(53, "*", AP_IP);
  apOn = true;
  Serial.printf("AP %s at http://%s/\n", apSsid, AP_IP.toString().c_str());
}

static void stopAp() {
  if (!apOn) return;
  dns.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  apOn = false;
  Serial.println("AP off");
}

static void startWifi() {
  uint16_t suffix = (ESP.getEfuseMac() >> 32) & 0xFFFF;
  snprintf(apSsid, sizeof apSsid, "GLaDOS-%04X", suffix);
  WiFi.persistent(false);
  WiFi.setHostname(HOSTNAME);
  if (savedSsid.length()) {
    staWanted = true;
    WiFi.mode(WIFI_STA);
    // A link-local IPv6 address gives mDNS an AAAA record to answer. Without one, macOS and iOS wait about 5 s
    // for the AAAA reply before using the IPv4 address, so every visit to glados.local stalls.
    WiFi.enableIPv6();
    WiFi.begin(savedSsid.c_str(), savedPass.c_str());
    // The C3 SuperMini's chip antenna is badly matched: at full power (20 dBm) the router's replies get lost and
    // joining fails with AUTH_EXPIRE / 4WAY_HANDSHAKE_TIMEOUT. 8.5 dBm joins reliably and still reaches the room.
    WiFi.setTxPower(WIFI_POWER_8_5dBm);
    Serial.printf("joining %s", savedSsid.c_str());
    joining = true;
    uint32_t t0 = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < STA_CONNECT_MS) {
      motionTick();
      statusTick();
      delay(100);
      Serial.print('.');
    }
    Serial.println();
    joining = false;   // joined, or given up (wifiTick takes over while the station is still wanted)
  }
  if (WiFi.status() == WL_CONNECTED)
    Serial.printf("joined, http://%s/ or http://%s.local/\n", WiFi.localIP().toString().c_str(), HOSTNAME);
  else {
    // stop retrying: a station hunting for a missing network hops channels and drops the access point's clients.
    // Saving the network again in the UI restarts and tries once more.
    if (staWanted) WiFi.disconnect(false, false);
    staWanted = false;
    startAp();
  }
  lastRequest = millis();
  setWifiAwake(true);   // awake for the first AWAKE_MS after boot, when someone is likely about to connect
  MDNS.begin(HOSTNAME);
  MDNS.addService("http", "tcp", 80);
  MDNS.addService("glados-voice", "tcp", VOICE_PORT);
}

static void wifiTick() {
  if (apOn) dns.processNextRequest();
  if (voiceConnected()) {   // modem sleep would stall the speech stream: a connected sender counts as a request
    lastRequest = millis();
    setWifiAwake(true);
  }
  if (wifiAwake && millis() - lastRequest > AWAKE_MS) setWifiAwake(false);
  if (!staWanted) return;
  bool up = WiFi.status() == WL_CONNECTED;
  joining = !up;
  if (up) {
    staLostSince = 0;
  } else {
    if (!staLostSince) staLostSince = millis();
    if (!apOn && millis() - staLostSince > STA_LOST_MS) startAp();
  }
}

// ---------------------------------------------------------------- json helpers
static void jsonStr(String &o, const String &s) {
  o += '"';
  for (char c : s) {
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
    else o += c;
  }
  o += '"';
}

static String num(float v) { return String(v, 1); }
static String fine(float v) { return String(v, 3); }   // joint angles: the UI shows them at the servo, up to 2.44x

static String stateJson() {
  String o = "{\"joints\":[";
  for (int j = 0; j < JOINT_COUNT; j++) {
    const JointDef &d = JOINT_DEFS[j];
    float lo, hi;
    travel(j, lo, hi);
    if (j) o += ',';
    o += "{\"name\":\"" + String(d.name) + "\",\"pos\":" + fine(st[j].pos) + ",\"target\":" + fine(st[j].target) +
         ",\"servo\":" + num(servoCmd(j, st[j].pos)) + ",\"attached\":" + (st[j].attached ? "true" : "false") +
         ",\"min\":" + fine(cfg[j].min) + ",\"max\":" + fine(cfg[j].max) + ",\"designMin\":" + d.design_min +
         ",\"designMax\":" + d.design_max + ",\"travelMin\":" + num(lo) + ",\"travelMax\":" + num(hi) +
         ",\"start\":" + d.start + ",\"home\":" + fine(cfg[j].home) + ",\"assemblyServo\":" + num(servoCmd(j, d.start)) +
         ",\"per\":" + String(d.servo_per_deg, 5) + ",\"enabled\":" + (isOff(j) ? "false" : "true") + "}";
  }
  bool sta = WiFi.status() == WL_CONNECTED;
  o += "],\"speed\":" + String(speedPct) + ",\"eye\":" + String(eyeLevel) + ",\"wifi\":{\"connected\":" +
       (sta ? "true" : "false") + ",\"ssid\":";
  jsonStr(o, savedSsid);
  o += ",\"ip\":\"" + (sta ? WiFi.localIP().toString() : String("")) + "\",\"rssi\":" + (sta ? WiFi.RSSI() : 0) +
       ",\"ap\":" + (apOn ? "true" : "false") + ",\"apSsid\":\"" + apSsid + "\",\"host\":\"" + HOSTNAME + ".local\"}";
  o += ",\"talk\":{\"state\":\"" + String(talkStateName()) + "\",\"motion\":" + (talkMotion ? "true" : "false") +
       ",\"speaking\":" + (voiceSpeaking() ? "true" : "false") + ",\"sender\":\"" + voicePeer() +
       "\",\"underruns\":" + voiceUnderruns() + ",\"starvedMs\":" + voiceStarvedMs() + ",\"port\":" + VOICE_PORT + ",\"volume\":" + volumePct + ",\"view\":{\"lift\":" + num(viewPose[J_LIFT]) +
       ",\"bend\":" + num(viewPose[J_BEND]) + ",\"yaw\":" + num(viewPose[J_YAW]) + "}}}";
  return o;
}

// ---------------------------------------------------------------- http
static void sendState() { server.send(200, "application/json", stateJson()); }

static void bad(const char *msg) { server.send(400, "text/plain", msg); }

// "j" is a joint name or "all"; returns -1 for all, -2 for unknown
static int jointArg() {
  String n = server.arg("j");
  if (n == "all") return -1;
  for (int j = 0; j < JOINT_COUNT; j++)
    if (n == JOINT_DEFS[j].name) return j;
  return -2;
}

static void handleMove() {
  int j = jointArg();
  if (j < 0 || !server.hasArg("a")) return bad("need j=<joint>&a=<deg>");
  {
    ServoGuard g;
    setTarget(j, server.arg("a").toFloat());
  }
  sendState();
}

static void handleHome() {
  {
    ServoGuard g;
    for (int j = 0; j < JOINT_COUNT; j++) setTarget(j, cfg[j].home, TRANSIT_VMAX);
  }
  sendState();
}

static void handleAssembly() {
  int j = jointArg();
  if (j == -2) return bad("unknown joint");
  {
    ServoGuard g;
    for (int k = 0; k < JOINT_COUNT; k++)
      if (j == -1 || j == k) toAssembly(k);
  }
  sendState();
}

static void handleRelease() {
  int j = jointArg();
  if (j == -2) return bad("unknown joint");
  {
    ServoGuard g;
    for (int k = 0; k < JOINT_COUNT; k++)
      if (j == -1 || j == k) release(k);
  }
  sendState();
}

static void setLiftOn(bool on) {
  if (on == liftOn) return;
  ServoGuard g;   // asleep first: her poses are worked out differently without the lift
  if (!on) {
    release(J_LIFT);
    st[J_LIFT].target = st[J_LIFT].pos;   // it stays where it was; a move in progress ends here
    holdOn[J_LIFT] = false;
  }
  liftOn = on;
  prefs.putUChar("lift_on", on);
}

static void handleConfig() {
  int j = jointArg();
  if (j < 0) return bad("need j=<joint>");
  if (server.hasArg("enabled") && j != J_LIFT) return bad("only the lift can be turned off");
  float lo, hi;
  travel(j, lo, hi);
  JointCfg c = cfg[j];
  if (server.hasArg("min")) c.min = server.arg("min").toFloat();
  if (server.hasArg("max")) c.max = server.arg("max").toFloat();
  if (server.hasArg("home")) c.home = server.arg("home").toFloat();
  c.min = constrain(c.min, lo, hi);
  c.max = constrain(c.max, lo, hi);
  if (c.min > c.max) return bad("min is above max");
  c.home = constrain(c.home, c.min, c.max);
  if (server.hasArg("enabled")) setLiftOn(server.arg("enabled") == "1");
  {
    ServoGuard g(false);   // she may go on talking: the talk tick clamps to the new limits
    cfg[j] = c;
    saveCfg(j);
    if (st[j].attached) st[j].target = clampToLimits(j, st[j].target);
  }
  sendState();
}

static void handleConfigReset() {
  int j = jointArg();
  if (j == -2) return bad("unknown joint");
  ServoGuard g(false);
  for (int k = 0; k < JOINT_COUNT; k++)
    if (j == -1 || j == k) {
      defaultCfg(k);
      saveCfg(k);
      if (st[k].attached) st[k].target = clampToLimits(k, st[k].target);
    }
  sendState();
}

static void handleSpeed() {
  speedPct = constrain(server.arg("v").toInt(), 5, 100);
  if (server.arg("save") != "0") prefs.putUChar("speed", speedPct);
  sendState();
}

static void handleEye() {
  setEye(constrain(server.arg("v").toInt(), 0, 255));
  if (server.arg("save") == "1") prefs.putUChar("eye", eyeLevel);
  sendState();
}

static void handleScan() {
  int n = WiFi.scanNetworks(false, false);
  String o = "[";
  for (int i = 0; i < n; i++) {
    if (WiFi.SSID(i).isEmpty()) continue;
    if (o.length() > 1) o += ',';
    o += "{\"ssid\":";
    jsonStr(o, WiFi.SSID(i));
    o += ",\"rssi\":" + String(WiFi.RSSI(i)) + ",\"open\":" + (WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "true" : "false") + "}";
  }
  o += "]";
  WiFi.scanDelete();
  server.send(200, "application/json", o);
}

static void handleWifiSave() {
  String ssid = server.arg("ssid");
  if (ssid.isEmpty() || ssid.length() > 32 || server.arg("pass").length() > 64) return bad("ssid 1..32, password <= 64");
  prefs.putString("ssid", ssid);
  prefs.putString("pass", server.arg("pass"));
  server.send(200, "text/plain", "saved, restarting");
  restartAt = millis() + 1500;
}

static void handleWifiForget() {
  prefs.remove("ssid");
  prefs.remove("pass");
  server.send(200, "text/plain", "forgotten, restarting");
  restartAt = millis() + 1500;
}

static void handleWifiAp() {   // close or open the access point while joined to a network
  if (server.arg("on") == "1") startAp();
  else if (WiFi.status() == WL_CONNECTED) stopAp();
  else return bad("not joined to a network; the access point stays on");
  sendState();
}

// the view pose: the joints as they stand now, or lift / bend / yaw given
static void handleTalkView() {
  float v[JOINT_COUNT];
  memcpy(v, viewPose, sizeof v);
  {
    ServoGuard g(false);
    for (int j : {J_LIFT, J_BEND, J_YAW}) {
      v[j] = server.hasArg(JOINT_DEFS[j].name) ? server.arg(JOINT_DEFS[j].name).toFloat() : st[j].pos;
      v[j] = clampToLimits(j, v[j]);
    }
    v[J_ROLL] = 0;
    memcpy(viewPose, v, sizeof v);
  }
  prefs.putBytes("view", viewPose, sizeof viewPose);
  sendState();
}

static void handleTalkWake() {
  if (!talkMotion) return bad("moving while speaking is off: glados --motion on, or restart her");
  talkWakeReq = true;
  sendState();
}

static void handleTalkSleep() {
  { ServoGuard g; }   // taking the servos puts her to sleep
  sendState();
}

static void handleTalkStop() {
  voiceStop();
  sendState();
}

static void handleTalkTest() {
  if (!voiceTestTone()) return bad("a sender holds the voice port; the test tone waits until it lets go");
  sendState();
}

static void handleTalkConfig() {
  if (server.hasArg("motion")) talkMotion = server.arg("motion") == "1";
  if (server.hasArg("volume")) {
    volumePct = constrain(server.arg("volume").toInt(), 0, 100);
    voiceSetVolume(volumePct);
    if (server.arg("save") != "0") prefs.putUChar("vol", volumePct);
  }
  sendState();
}

// Captive portal: any request for a host that is not us goes to the UI. That covers the phone and laptop probes
// (generate_204, hotspot-detect.html, connecttest.txt, ...).
static bool captive() {
  if (!apOn) return false;
  String host = server.hostHeader();
  if (host == AP_IP.toString() || host == String(HOSTNAME) + ".local" || host == WiFi.localIP().toString()) return false;
  server.sendHeader("Location", String("http://") + AP_IP.toString() + "/", true);
  server.send(302, "text/plain", "");
  return true;
}

static void handleRoot() {
  if (captive()) return;
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("Content-Encoding", "gzip");
  server.send_P(200, "text/html", (const char *)INDEX_HTML_GZ, INDEX_HTML_GZ_LEN);
}

static void setupServer() {
  server.addMiddleware([](WebServer &, Middleware::Callback next) {
    lastRequest = millis();
    setWifiAwake(true);
    return next();
  });
  server.on("/", HTTP_GET, handleRoot);
  server.on("/api/state", HTTP_GET, sendState);
  server.on("/api/move", HTTP_POST, handleMove);
  server.on("/api/home", HTTP_POST, handleHome);
  server.on("/api/assembly", HTTP_POST, handleAssembly);
  server.on("/api/release", HTTP_POST, handleRelease);
  server.on("/api/config", HTTP_POST, handleConfig);
  server.on("/api/config/reset", HTTP_POST, handleConfigReset);
  server.on("/api/speed", HTTP_POST, handleSpeed);
  server.on("/api/eye", HTTP_POST, handleEye);
  server.on("/api/wifi/scan", HTTP_GET, handleScan);
  server.on("/api/wifi", HTTP_POST, handleWifiSave);
  server.on("/api/wifi/forget", HTTP_POST, handleWifiForget);
  server.on("/api/wifi/ap", HTTP_POST, handleWifiAp);
  server.on("/api/talk/view", HTTP_POST, handleTalkView);
  server.on("/api/talk/wake", HTTP_POST, handleTalkWake);
  server.on("/api/talk/sleep", HTTP_POST, handleTalkSleep);
  server.on("/api/talk/stop", HTTP_POST, handleTalkStop);
  server.on("/api/talk/test", HTTP_POST, handleTalkTest);
  server.on("/api/talk/config", HTTP_POST, handleTalkConfig);
  server.onNotFound([] {
    if (!captive()) server.send(404, "text/plain", "not found");
  });
  server.begin();
}

// ---------------------------------------------------------------- main
static int jointRow(const char *name) {
  for (int j = 0; j < JOINT_COUNT; j++)
    if (!strcmp(JOINT_DEFS[j].name, name)) return j;
  Serial.printf("no joint named %s in joints_gen.h\n", name);
  return 0;
}

void setup() {
  Serial.begin(115200);
  J_LIFT = jointRow("lift");
  J_BEND = jointRow("bend");
  J_ROLL = jointRow("roll");
  J_YAW = jointRow("yaw");
  servoLock = xSemaphoreCreateMutex();
  loadSettings();
  for (int j = 0; j < JOINT_COUNT; j++) {
    ledcAttach(SERVO_PINS[j], SERVO_HZ, SERVO_BITS);
    st[j].lastDuty = -1;
    // from the last saved pose (else the start pose) to the home pose, as slowly as Home
    st[j].pos = st[j].target = poseSaved ? savedPose[j] : JOINT_DEFS[j].start;
    writeServo(j);
    setTarget(j, cfg[j].home, TRANSIT_VMAX);
  }
  ledcAttach(EYE_LED_PIN, 5000, EYE_BITS);
  eyeWrite(EYE_ASLEEP);   // talkTask takes it from here
  startWifi();
  // Over-the-air updates: `pio run -e ota -t upload` (platformio.ini). The mDNS name is ours already (wifiTick)
  ArduinoOTA.setHostname(HOSTNAME);
  ArduinoOTA.setMdnsEnabled(false);
  ArduinoOTA.onStart([] { voiceStop(); savePose(); });   // the flash write stalls everything: no half sentence
  ArduinoOTA.begin();
  setupServer();
  voiceSetVolume(volumePct);
  voiceBegin();
  xTaskCreate(talkTask, "talk", 4096, nullptr, 3, nullptr);
}

void loop() {
  wifiTick();
  server.handleClient();
  ArduinoOTA.handle();
  if (talkState != AWAKE) {
    ServoGuard g(false);
    if (talkState != AWAKE) motionTick();
  }
  statusTick();
  poseTick();
  restTick();
  if (restartAt && (int32_t)(millis() - restartAt) > 0) { savePose(); ESP.restart(); }
  delay(1);
}
