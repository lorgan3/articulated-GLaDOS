// The voice: speech arrives over TCP (port VOICE_PORT, protocol in TALKING.md), plays through the MAX98357A on I2S,
// and its sample clock is the talking motion's timeline. This module knows nothing of servos: each control tick the
// motion asks it for cues (voicePoll) and turns them into joint angles (main.cpp).
#pragma once
#include <stdint.h>

constexpr uint16_t VOICE_PORT = 7700;
constexpr uint32_t VOICE_RATE = 22050;   // Hz, 16-bit signed mono: the host resamples to this

struct VoiceCues {
  bool target;                    // a phrase's gesture is due now (TALKING.md section 1): new spring targets
  float swing, roll, gx, gy;      // the targets, degrees
  bool settle;                    // the answer is over: go to the settle target
  float syl;                      // syllable envelope now, 0..1
  bool pending;                   // speech is queued or playing: she should be awake
  bool wake, sleep;               // the sender asked her to wake (go to the view pose) or sleep
};

void voiceBegin();                       // I2S, the audio task and the TCP listener; call after Wi-Fi is up
void voicePoll(VoiceCues &c);            // the motion's tick (50 Hz); consumes the due events
void voiceHold(bool hold);               // hold playback (the figure is still moving to its view pose)
void voiceStop();                        // interrupt: drop queued speech, settle
bool voiceTestTone();                    // a short tone through the queue; false while a sender is connected
void voiceSetVolume(uint8_t pct);        // 0..100
bool voiceConnected();                   // a sender holds the port
bool voiceSpeaking();                    // audio is queued or playing
const char *voicePeer();
uint32_t voiceUnderruns();               // since boot: times the ring ran dry mid-sound (a gap heard as a stutter)
uint32_t voiceStarvedMs();               // since boot: the total length of those gaps                 // the sender's address, "" when none
