# GLaDOS firmware (ESP32-C3)

Drives the four SG90s straight from the C3's PWM pins and serves a web UI to pose the figure, set each servo's
limits and home position, and put each servo at its assembly angle. Every page works from the first boot; there is no
setup to finish first. She speaks through a MAX98357A amp and a small speaker, and moves while she speaks.

![Wiring](wiring.svg)

## Build and flash

PlatformIO, Arduino core 3.x (the pioarduino platform, pinned in `platformio.ini`):

```
cd firmware
pio run -t upload       # build and flash over the C3's USB
pio device monitor      # log at 115200: the network it joined, or the access point it opened
```

Over Wi-Fi, after a first flash over USB: `pio run -e ota -t upload` flashes `glados.local` (ArduinoOTA, UDP 3232; the
speech in progress stops). If it reports "Host Not Found", add `--upload-port <the board's IP>`. There is no password,
like the access point: anyone on the network can flash it. For a flash over USB, don't let the laptop's USB feed the
servos: switch the 5 V supply off and pull the C3's 5V lead (it back-feeds the servo rail), plug in the USB, flash, then
put the lead back and switch the 5 V on.

Generated files, none edited by hand:
- `include/joints_gen.h` (the joint ranges, start pose and servo map) and `web/glados_wire.js` (the wireframe the UI
  draws) come from the CAD model, which is not in this repository.
- `include/web_ui_gz.h`: `embed_web.py` builds it from `web/` before every `pio run` (gitignored).

The UI lives in `web/index.html`. Open that file straight in a browser to try it without a board: `web/mock.js`
stands in for the board's API there and is left out of the firmware build.

## Wi-Fi

- At boot it tries the saved network for 15 s. Joined: the UI is at `http://glados.local/` or the IP the router gave it.
- No saved network, or it can't join: it opens an open access point `GLaDOS-XXXX` (XXXX from the chip ID). Joining
  it pops up the captive portal on phones and laptops; otherwise browse to `http://192.168.4.1/`. The full UI works
  here too, so a figure with no home network can still be posed and calibrated.
- Settings tab: scan, pick a network, enter the password, Save and restart. Forget network returns it to the access
  point.
- Transmit power is 8.5 dBm, not the full 20: at full power the SuperMini's chip antenna loses the router's replies
  and joining fails (serial log: `AUTH_EXPIRE`, `4WAY_HANDSHAKE_TIMEOUT`).
- Wi-Fi power saving is off for 10 minutes after boot and after every request (an open UI tab polls, so it stays
  awake while the page is open), then back on. The first request after a quiet spell answers a few hundred ms late;
  the rest are immediate.
- If the saved network drops out for a minute after boot, the access point opens as well, so the figure stays
  reachable. The Settings tab can close it again once the network is back.

The SuperMini's blue LED (GPIO 8) shows the state, most urgent first:

| Blue LED | State |
|---|---|
| blinking (about 1.5 per second) | joining the saved network (at boot, or after it dropped out) |
| fast flicker | a servo is moving |
| steady on | Wi-Fi awake: a request in the last 10 minutes, or just booted |
| off | Wi-Fi power saving |

The red LED next to it is the power indicator, wired to 3.3 V; only desoldering it (or its resistor) turns it off.

The access point has no password, so anyone nearby can join it and move the servos while it is
open.

## The UI

Every angle in the UI is the servo's own, 0 to 180°, as in the assembly guide. The API, the command line tool and the
MCP server use joint degrees (servo = assembly angle + ratio × (joint − start), `servo_per_deg` in `include/joints_gen.h`). Bend and yaw
turn against their servo: a larger servo angle is a smaller joint angle.

- **Pose**: a wireframe of the figure that follows the joints as the board reports them (drag to turn the view,
  double-click to reset), one slider per joint (within that joint's saved limits), speed, the eye's brightness, Home (every
  joint to its saved home position) and Release all.
- **Voice** (on the Pose tab): volume, *Save this pose as the view pose*, *Wake* (go to the view pose and idle),
  *Sleep*, *Test the speaker* (0.8 s of 440 Hz; only while no sender is connected) and *Stop speaking*. She moves
  while she speaks; only `glados --motion off` or the MCP server's `motion` tool stops that (sound only), until
  turned on again or a restart.
- **The eye** follows the voice, with motion on or off: a low steady glow asleep (about 12 % of the slider's level),
  a slow deep breath while awake and quiet (16 % to full, every 4 s), and her syllables while she speaks. The slider sets the full
  brightness; while it moves, and 2.5 s after, the eye shows exactly that level.
- **Servos & assembly**: each servo has a small wireframe of its joint, seen down the joint's axis. The body it
  turns against is grey, the parts it moves are blue, the grey arc is its min..max range, the blue spoke its current
  angle and the open dot its home.
  - *All servos to assembly angle*: puts every servo at its start-pose command (lift 17, bend 170, roll 90, yaw 90)
    at once, ignoring the limits. That's the "Set:" angle the assembly guide gives before fitting a horn, pinion or
    gear.
  - *Min / Max*: the servo's limits. They default to the design ranges (lift 17..163.7, bend 10..170,
    roll 45..135, yaw 0..180) and can be set anywhere in 0..180. The UI warns outside the design range: check the joint by hand for collisions first. *Go to*
    next to each box moves the joint to the angle in it, within the saved limits.
  - *Home, at rest*: where Home and a restart leave the joint, within its limits. It defaults to the
    hanging start pose (lift 17, bend 170, roll 90, yaw 90). Use it to
    straighten a servo that was fitted a little crooked: while she talks her head tilts round the roll's home. The yaw,
    lift and bend then come from the view pose, so save that again after changing theirs. The assembly angle does not
    follow it.
  - *Use this servo* (lift only): off leaves the lift out. It gets no pulses and ignores every command, its card
    collapses and its slider goes. While she talks the bend alone aims her eye and a swing becomes a small nod.
    The firmware takes the lift to be where it was when turned off, so press Home first.
  - *Release all*: stops the pulses so the servos can be turned by hand.
  - Limits, home, the lift's on/off, speed and eye brightness are saved in flash and survive a reflash.
- **Settings**: Wi-Fi (above), and how to get and use the command line tool and the MCP server (Voice, below).

## Motion

On power-up every servo ramps from the last pose she held still in to its home position. Moves are ramped:
speed-limited with a set acceleration per joint, the yaw gentlest because it turns the whole figure. The Speed slider scales the top speeds. Between the home position and the view pose (waking to talk,
and Home) every joint is held to 30 deg/s whatever the slider says (`TRANSIT_VMAX` in `src/main.cpp`). Once a joint has stood still 1.5 s while she is asleep its pulses stop (an SG90 hunts and buzzes round a
steady command; every joint holds without power), so the UI shows it released until the next move.

## Voice

Speech arrives on TCP port 7700 (mDNS `_glados-voice._tcp`) as 16-bit mono PCM at 22050 Hz, sentence by sentence,
each with the gestures the host chose for it. The protocol is under "The voice port" below.

The host side lives in `cli/`, with its own venv (Python 3.12, for onnxruntime).
Once: `sh cli/setup.sh` makes `cli/.venv` and downloads her voice, the dnhkng/GLaDOS TTS, into
`cli/tts/` (127 MB, not in git; `--from DIR` copies it from a folder that has it). It needs [uv](https://docs.astral.sh/uv/).

Text to speech on the figure, one command (`$GLADOS_HOST` or `--host`, default `glados.local`):

```
cli/glados "Oh. It's you."                  # voice each sentence, stream it, wait until she's done
echo "Did you miss me?" | cli/glados -
cli/glados "Testing." --dry-run --wav out/voice   # no board: print the gestures, keep the WAVs
cli/glados --stop | --wake | --sleep | --status | --volume 60 | --motion off
```

For LLMs, `cli/glados_mcp.py` is an MCP server (stdio) with the tools `say`, `move`, `stop`, `wake`, `sleep`,
`status`, `volume` and `motion`. Its instructions are `cli/PERSONALITY.md`: her character and the rules that make an
answer speakable and fit the gesture chooser (short sentences, a short jab last, no markdown). The same text is its
`glados` prompt, for an LLM that only takes a system prompt. To add it to
Claude Code: `claude mcp add glados -- <repo>/cli/.venv/bin/python <repo>/cli/glados_mcp.py`.
It keeps the TTS loaded: a cold `glados` call takes 1 to 6 s before the first sound, the server about 0.1 s per
sentence.

The lower level, `glados_voice.py`, plays WAV files you made yourself (one per sentence):

```
cli/.venv/bin/python cli/glados_voice.py hello.wav --host glados.local
cli/.venv/bin/python cli/glados_voice.py a.wav b.wav --text "First." --text "Second one?" --dry-run
```

On the first sentence of an answer she ramps to the view pose (the sound waits for her), then the gestures run on
the audio's clock. 2 minutes after the last speech she stops her idle drift and holds the pose; any pose command from
the UI also stops it until the next answer.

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
0..255 (255 = the sentence's loudest syllable). An `S` with an empty payload is a sentence with no gestures (plain sound).

The board answers with lines: `play <k>` when sentence k (counted from 0 on this connection) starts to sound,
`done <k>` when it has been heard, `idle` when the answer is over and its last sample has been heard. The host should
open its microphone again only after `idle`, or it hears her.

The board reads `A` frames only as fast as it plays them (it holds about 1.5 s), so send as fast as the socket takes it.
An answer that goes quiet for 3 s without `E` counts as over. `cli/glados_voice.py` is the reference sender.

## HTTP API

Form-encoded POSTs; each returns the full state as JSON (`GET /api/state`).

| Route | Fields |
|---|---|
| `POST /api/move` | `j` (lift, bend, roll, yaw), `a` joint degrees |
| `POST /api/home` | every joint to its home |
| `POST /api/assembly` | `j` joint or `all` |
| `POST /api/release` | `j` joint or `all` |
| `POST /api/config` | `j`, any of `min`, `max`, `home` (joint degrees); `enabled` 0/1 (lift only) |
| `POST /api/config/reset` | `j` joint or `all`: limits and home; leaves `enabled` alone |
| `POST /api/speed` | `v` 5..100 % (`save=0`: don't save it) |
| `POST /api/eye` | `v` 0..255 (full brightness; the eye's mood scales it), `save=1` to keep it |
| `GET /api/wifi/scan` | |
| `POST /api/wifi` | `ssid`, `pass` (restarts) |
| `POST /api/wifi/forget` | (restarts) |
| `POST /api/wifi/ap` | `on` 0/1 |
| `POST /api/talk/config` | `motion` 0/1 (move while she speaks; never saved, on at boot), `volume` 0..100 (`save=0`: don't save it) |
| `POST /api/talk/view` | none: the pose now becomes the view pose; or `lift`, `bend`, `yaw` |
| `POST /api/talk/wake` | go to the view pose and idle |
| `POST /api/talk/sleep` | stop moving to speech, hold the pose |
| `POST /api/talk/stop` | interrupt the speech |
| `POST /api/talk/test` | the speaker test tone (refused while a sender is connected) |

## Wiring

| From | To |
|---|---|
| C3 GPIO 5 | lift servo signal (orange), through the bundle |
| C3 GPIO 6 | bend servo signal, through the bundle |
| C3 GPIO 7 | roll servo signal, through the bundle |
| C3 GPIO 10 | yaw servo signal, a dupont lead |
| C3 GPIO 4 | series resistor → bundle's LED anode wire → eye LED anode |
| C3 GPIO 0 | MAX98357A LRC |
| C3 GPIO 1 | MAX98357A BCLK |
| C3 GPIO 3 | MAX98357A DIN |
| MAX98357A Vin, GND | the 5 V supply's + and − (not the C3's 3V3) |
| MAX98357A +, − | the speaker (4 Ω, 3 W), on the amp's screw terminal |
| MAX98357A GAIN, SD | not connected: 9 dB gain, on, (L+R)/2 mono |
| C3 5V | the 5 V supply (the C3's own regulator makes its 3.3 V) |
| C3 GND | common ground |
| 5 V supply + | every servo's red wire (the three joint servos through the bundle's V+) |
| 5 V supply − | every servo's brown wire, the LED's cathode, the C3's GND |
| 1000 µF 10 V electrolytic | across 5 V and GND at the splice beside the deck, near where the servo leads leave |

- Signals are 3.3 V straight from the C3; SG90s accept that. No level shifter, no PCA9685.
- Power the servos and the amp from the 5 V board, not from the C3's 5V pin or its USB port: four stalled SG90s draw
  about 2.6 A and the amp up to 0.8 A at full volume into 4 Ω. Use a 5 V supply rated 4 A or more. With the C3 plugged into a computer and the 5 V board on at the same time,
  the SuperMini's 5V pin back-feeds the USB port on boards without a diode: unplug one of them.
- LED resistor: R = (3.3 V − Vf) / 0.010 A: about 120 Ω for a red or yellow LED, about 33 Ω for a blue or white one.
- The amp: the common purple MAX98357A breakout. Its SD pin has a 1 MΩ pull-up to Vin on the board (the "105"
  resistor), so left open the amp is on and plays (L+R)/2; the firmware sends the same sample to both slots. A board
  without that resistor stays silent with SD open: tie SD to Vin through 1 MΩ. GAIN open is 9 dB;
  the volume is set in software. With no I2S clock (2 s after the last sound) the amp shuts itself down: no hiss.
  Keep its Vin and GND leads short and on the 5 V and GND splice, beside the 1000 µF capacitor.
- Pins avoided: 2, 8, 9 (strapping; 8 is the SuperMini's onboard LED), 18 / 19 (USB), 20 / 21 (UART0, where the
  boot ROM prints and would twitch a servo). With the amp on 0, 1 and 3, no pin is left outside those.
  Pins are in `include/pins.h`.
- The diagram follows the common ESP32-C3 SuperMini pinout (USB up: left 5V, GND, 3V3, 4, 3, 2, 1, 0; right 5, 6, 7, 8,
  9, 10, 20, 21). Check your board's silkscreen; on another C3 board use the same GPIO numbers wherever they are.
