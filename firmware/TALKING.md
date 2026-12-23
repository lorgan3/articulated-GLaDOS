# Talking: how GLaDOS moves while she speaks

How the motion while she speaks works, and the protocol the computer uses to stream speech to the board. The motion was
designed in an animated film of this model, after reference clips of GLaDOS in Portal: "the film" below. The numbers come
from that simulation (same joints, same ranges), not from measurements on the figure.

The board (`src/voice.cpp`, the talking section of `src/main.cpp`) plays the speech and runs sections 2 to 5 on the
audio's own clock. The sending side, `cli/glados_voice.py`, does the analysis of section 1, picks the gestures and streams.

## The idea in one paragraph

She does not nod on syllables. Each phrase gets one slow move that overshoots slightly and settles: a swing toward the
viewer, a head cock, or a turn away. She holds it through the pause that follows, and the next phrase brings the next
move. While the body moves, her eye stays on the viewer (yaw and bend counter the swing). Under that runs a faint
swing on the syllables and a slow drift, so she is never quite still. Talking makes no sound of its own. The eye LED glows with her syllables while she speaks (`eyeTick` in `src/main.cpp`; README, The UI).

## Layers

Per control tick (50 Hz, the servo frame rate), in this order:

1. **Performance** (what she means): four channels, all in degrees.
   - `swing`: the tilt (lift) off the view pose. + swings the body toward the viewer.
   - `roll`: head cock.
   - `gx`, `gy`: glance off the viewer, sideways and up (+ = yaw +, and up).
2. **Gesture springs:** each channel follows a step target through a damped spring.
3. **Syllable and idle layers** added on top.
4. **Gaze hold:** the performance mapped to joint angles so the eye stays on the viewer.
5. **Limits:** clamp to the user's limits (`cfg[j].min/max`), then out to the servos.

## 1. Phrases and gestures

**Phrases come from the voice audio:**

- 10 ms frames, RMS per frame, normalised by the utterance's 95th-percentile RMS.
- Speaking = RMS > 0.08 × that reference.
- Speech runs whose gap is shorter than 0.30 s merge into one phrase (that's a breath, not a pause).

**Each phrase sets one target** for all four channels. The target switches **0.22 s before the phrase's first sound**
(anticipation). Because of this lead the motion needs the audio ahead of playback; see Architecture.

The film's gestures were directed by hand, line by line. They are the target look for the automatic chooser below:

| Phrase | swing | roll | gaze [gx, gy] |
|---|---|---|---|
| "There." | −8 | 6 | |
| "Now you've seen how I was made." | 16 | −9 | |
| "I hope that was educational." | 8 | 14 | |
| "For you, I mean." | 22 | −6 | |
| "I already knew." | −12 | 10 | [26, 12] |
| "Now stop staring." | 26 | 0 | |
| "That's my job." | 20 | −14 | |
| 0.9 s after the last phrase (settle) | 6 | −5 | |

**For live speech the host chooses the gestures automatically.** It has each sentence's text before its audio (the
LLM writes it, the TTS speaks it), and the text is the better guide: punctuation marks the questions, and the
sentence's last short clause is the jab. The audio gives the timing (the phrases above); a phrase found in the audio
is matched to its words by order. When the text is missing, the same rules run on the audio alone (the jab: a
short last phrase after a pause). The rules, which reproduce the film's pattern:

- The **roll** alternates sign from phrase to phrase, 6 to 14°, so the head never cocks the same way twice running.
  The alternation carries over from one sentence to the next.
- The **swing** grows through an answer: the first phrase 0 to 8°, the middle ones 8 to 22°.
- A **jab** is the last phrase of a sentence when it is short (≤ 4 words or ≤ 1.2 s) and follows a pause of at least
  0.4 s. It gets either the closest approach (swing 20 to 26°, roll near 0) or the turn-away (swing −12°, gaze about
  [26, 12]). Use the turn-away rarely, at most once an answer: it is the one moment she looks off.
- A **question** gets a head cock of 12 to 14° and a mid swing.
- Never the same gesture twice in a row: pick from the ranges with a little randomness.
- **Settle** (swing 6, roll −5, gaze 0) 0.9 s after the answer's last phrase, not after each sentence: between
  sentences she holds the last move.

## 2. Springs

Each channel: a step target through a second-order spring, integrated at 4 substeps per tick.

| Channel | frequency | damping |
|---|---|---|
| swing | 0.75 Hz | 0.55 |
| roll | 1.0 Hz | 0.50 |
| gx, gy | 1.3 Hz | 0.65 |

```cpp
struct Spring { float x = 0, v = 0, w, z; };   // w = 2*PI*hz, z = damping
void step(Spring &s, float target, float dt) {  // dt = 0.02 at 50 Hz
  for (int k = 0; k < 4; k++) { s.v += (s.w * s.w * (target - s.x) - 2 * s.z * s.w * s.v) * dt / 4; s.x += s.v * dt / 4; }
}
```

The damping of 0.55 gives about 12 % overshoot. A swing target of 26 peaks near 29, so keep targets small enough that
the swing plus the view pose's lift stays inside 0..60 (see Limits).

## 3. Syllables and idle

```
syl   = envelope smoothed with a Gaussian of σ = 90 ms, normalised to its peak over the utterance (0..1)
swing += 2.5 * syl + 2.0 * sin(2π · 0.13 · t)
roll  += 2.0 * sin(2π · 0.07 · t + 1)
gx    += 1.2 * sin(2π · 0.05 · t + 2)
```

`t` is seconds since she woke. The idle terms run while she is awake, speaking or not.

## 4. Gaze hold

Lift and bend turn about parallel axes, so the bend that undoes the lift keeps the head's direction. The film solves
this exactly (a Newton solve per frame on the full kinematic chain). On this rig the result is nearly linear, and the
firmware can use the linear form:

```
lift = liftV + swing
bend = bendV − 1.04 · swing + 0.84 · gy
yaw  = yawV  + 0.86 · gx − 0.12 · roll
roll = rollHome + roll        (rollHome: the saved home, 0 unless the servo is fitted crooked)
```

`yawV, liftV, bendV` is the **view pose**: where she looks straight at the viewer. Fitted at the film's camera,
about 0.65 m from her eye and at about her eye height. The film's view pose was yaw 30, lift 30, bend 41. The −1.04 and 0.86
depend a little on the viewer's distance; the −1.04 tends to −1 for a far viewer. The −0.12 · roll is there because
the roll axis is not quite the eye's axis, so a head cock would shift the gaze by about 2°.

Checked against the exact solve: the eye stays within 1.8° of the viewer over the whole film ending.

**The rig cannot lean in.** With the eye held on the viewer, the eye moves only about ±2 cm toward or away (the upper
link between the lift and bend axes is short). The swing carries the "approach": on a big swing the head rises and
comes forward, the body foreshortens toward the viewer, and the eye barely moves. Don't try to get distance out of
it; the clamps would take over.

**Calibrating the view pose:** pose her in the web UI until the eye points at where people stand, and save that as
the view pose (Voice card, "Save this pose as the view pose"). Keep its lift near 30 so the swing has room both ways (−15..+29 with overshoot).

## 5. Limits and speeds

Over the film's talking section, the joint angles range:

| Joint | range (deg) | peak speed (deg/s) | peak accel (deg/s²) | firmware ramp today: VMAX at 100 % / ACCEL |
|---|---|---|---|---|
| yaw | 27..53 | 90 | 660 | 180 / 300 |
| lift | 13..60 | 105 | 560 | 120 / 600 |
| bend | 9..60 | 140 | 1190 | 120 / 600 |
| roll | −15..16 | 80 | 510 | 180 / 900 |

The peaks fall on the two biggest moves: the turn-away ("I already knew") and the swing from it into the closest
approach ("Now stop staring").

- **The existing ramp (`motionTick`) would flatten the gestures.** Bend is over its VMAX, and the default speed of
  60 % cuts every VMAX further. Yaw is over its ACCEL. So while she is awake the firmware writes the spring output to
  the servos each tick, with a per-joint speed clamp only (`TALK_VMAX`: lift 160, bend 210, roll 120, yaw 150 deg/s,
  about 1.5× the peaks above). The yaw keeps its acceleration limit (it carries the whole figure's inertia), and the glance is softened instead: the gx spring runs at 0.6 Hz, not 1.3, which keeps a 22° yaw turn
  under about 300 deg/s².
- **At the servo**, lift turns 2.44× its joint and bend 2×: about 260 and 280 deg/s at the spline. An SG90 is rated
  at about 600 deg/s with no load (0.1 s / 60° at 4.8 V). Under load: untested.
- **Clamps:** the film hit lift 60 (the top of its range) on the closest approach and bend 60 on the turn-away, where
  the glance up and the swing back add up. The firmware scales each gesture down as a whole (`fitGesture`) so that
  its joint angles with 16 % overshoot stay inside the user's limits, rather than letting the clamp flatten the move.
  The clamp to the limits still runs after it, for the syllable and idle layers.
- **With the lift turned off** (web UI, Servos & assembly) the bend alone aims her: view bend + 1.04 × (view lift −
  where the lift is), clamped to the bend's limits, and a swing becomes a nod of 0.4° of bend per degree (`NOD`,
  a guess, untested). With a high view pose and the lift hanging at 0 the bend can hit 60 and she looks a little low;
  saving a view pose with the lift off fixes the aim for that height.

## Architecture

**The board plays the audio.** The voice (the dnhkng/GLaDOS TTS) still runs on a computer, the
host. It streams each sentence's audio, with the gestures it chose, to the board's voice port. The board plays it
through the MAX98357A and runs the motion on the audio's own sample clock, so sound and motion cannot drift apart: the
timeline advances only as samples play, so when Wi-Fi stalls or the host falls behind, the sound and the gestures
pause together.

What runs where:

| Host | Board |
|---|---|
| TTS, sentence by sentence | plays the audio (I2S, 22050 Hz, volume) |
| phrases from the audio (section 1) | fires each phrase's gesture 0.22 s before its first sound |
| the gestures, from the text and the audio (section 1) | springs, syllable and idle layers, gaze hold, limits (2 to 5) |
| the syllable envelope (section 3), 50 Hz | the settle 0.9 s after the answer's last phrase |
| when the answer is over (`E`) | tells the host when each sentence plays and when all is heard (`idle`) |

The host keeps the analysis because it has the whole sentence before it plays (the 95th-percentile normalisation, the
breath merge and the jab rule all look at the whole sentence) and it has the text. The board keeps the clock.

### The voice port

TCP port **7700** (mDNS `_glados-voice._tcp`), one sender at a time; a new connection replaces the old one. On
connecting the board sends one line, `glados voice 1 rate=22050`. Then the host sends frames: 1 byte type, a 4-byte
little-endian payload length, the payload.

| Type | Payload | Meaning |
|---|---|---|
| `S` | the sentence header (below) | a new sentence; its audio follows in `A` frames until the next `S`, `E` or `X` |
| `A` | 16-bit signed little-endian mono PCM at 22050 Hz, any length | audio of the current sentence |
| `E` | none | the answer is over: she settles 0.9 s after its last phrase. Closing the connection counts as `E` |
| `X` | none | interrupt: drop everything queued, stop the sound, settle now |
| `W` | none | wake: go to the view pose now (send it when the listener starts speaking, so she is ready) |
| `Z` | none | sleep: stop the idle drift and hold the pose |

The sentence header, little-endian: `u8 version = 1, u8 n (phrases, ≤ 24), u16 m (envelope bytes, ≤ 1500)`, then `n`
phrases of 8 bytes each: `u16 t0_ms, u16 t1_ms, i8 swing, i8 roll, i8 gx, i8 gy` (times from the sentence's first
sample, angles in whole degrees), then `m` bytes of the syllable envelope: 50 Hz from the sentence's first sample,
0..255 (section 3's `syl` × 255). An `S` with an empty payload is a sentence with no gestures (plain sound).

The board answers with lines: `play <k>` when sentence k (counted from 0 on this connection) starts to sound,
`done <k>` when it has been heard, `idle` when the answer is over and its last sample has been heard. The host should
open its microphone again only after `idle`, or it hears her.

How the board keeps time:

- The ring buffer holds about 1.5 s of audio. The board reads `A` frames only as fast as it plays them, so TCP
  backpressure paces the host: send as fast as the socket takes it.
- A sentence starts where the audio before it ends. If the ring is empty when an `S` arrives (the start of an answer,
  or the host fell behind) the board puts 0.3 s of silence first, so the first gesture can lead its word.
- On the first sentence of an answer she ramps from wherever she is to the view pose; the sound waits for her (up to
  4 s). `W` ahead of the answer saves that wait.
- **The springs and the idle drift are never reset between sentences**: the motion runs on across sentences (in the
  film, moves that restarted at each line looked wrong). Between sentences she holds the last move.
- An answer that goes quiet for 3 s without `E` is treated as over. 2 minutes without speech, she sleeps: the idle
  drift stops and she holds the pose. A command from the web UI (a slider, Home, Release, ...) also puts her to sleep
  until the next answer.
- A sender connected keeps Wi-Fi power saving off (modem sleep would stall the stream).

The reference host, `cli/glados_voice.py`, is a module and a command line: `Voice(host).say(pcm, rate,
analyse(pcm, rate, gestures, text=...))` per sentence, then `end()`. `Gestures` is the automatic chooser of section 1,
one per answer. From the command line it plays WAVs, one per sentence, as one answer, with the gestures chosen or
given (`--gestures FILE`, a JSON list per WAV of `[swing, roll, gx, gy]` per phrase).

The live host on top of it, `cli/glados_say.py` (`cli/glados` on the command line, `cli/glados_mcp.py` for LLMs;
README, Voice): text in, cleaned of what a synthesiser can't say, split into sentences, each voiced by the
dnhkng/GLaDOS TTS one sentence ahead of the stream, so sentence 2 is voiced while sentence 1 plays. `W` goes out
first, so she ramps to the view pose while the first sentence is voiced. A stop goes through the web API
(`/api/talk/stop`, so the board swallows the sentence in flight even while the stream is backed up) and ends the stream
before its next sentence. Speech-to-text and a microphone are not part of it yet: an LLM client calls `say`.

Rejected:

- **The host plays the audio and sends the performance ahead** (the first proposal, before the board had a speaker):
  the board's clock and the host's audio clock are only matched once per message, so a late message or a host audio
  latency shows as motion off the words.
- **Stream joint targets at 50 Hz from the host.** Every Wi-Fi hiccup shows as a twitch.
- **A microphone on the board** loses the 0.22 s anticipation: every move would land after the word it belongs to.
- **The analysis on the board.** It needs the whole sentence (normalisation, breath merge, the jab) and the text; the
  board sees the audio only 1.5 s ahead.

### Where it is in the firmware

- `src/voice.cpp`: the voice port, the ring, the I2S output and the timeline. `voicePoll()` turns the clock into cues
  each tick: a gesture due, the settle, the syllable envelope's value.
- `src/main.cpp`, the talking section: the springs, layers, gaze hold, gesture fitting, speed clamp, and the wake and
  sleep handover with the ramp. It runs in its own task at 50 Hz so serving the web page cannot stall it.
- The view pose is saved in flash. Until one is saved it is the film's (lift 30, bend 41, yaw 30). The web UI's
  Voice card saves the current pose as the view pose, wakes, sleeps, tests the speaker and sets the volume. `glados --motion off`
  or the MCP server's `motion` tool gives sound only, until turned on again or a restart.
