# Articulated GLaDOS

A 3D-printed GLaDOS that hangs from the ceiling, looks around and talks back.

[![Exploded view of every part](guides/v1/poster.jpg)](guides/v1/poster.png)

## What it can do

- Move on four servo joints: turn at the ceiling, lift the body, bend the neck and tilt the head.
- Speak in GLaDOS's voice through a small speaker. She moves with each phrase and her eye follows her speech.
- Take orders from a web page on the ESP32 inside the dome, over Wi-Fi. You can pose her there and calibrate the servos.
- Say anything you type, with the [command line tool](cli).
- Give an AI assistant her voice and personality, through the MCP server in the same folder.

The voice runs on a computer on the same network, which streams the sound to her. Posing her from the web page needs no computer.

## v1

### Bought parts

| Amount | Part | Notes |
|---|---|---|
| 1 | MG90S servo | For the sphere, which carries the most weight. With a fourth SG90 instead, you may need the [rubber band](guides/v1/rubber-band.md). |
| 3 | SG90 servo | Bend, roll and yaw. The servos' own horn screws are used too. |
| 3 | 608zz bearing | |
| 1 | ESP32-C3 SuperMini | |
| 1 | MAX98357A amplifier board | |
| 1 | Speaker, 4 Ω 3 W | 28 x 31 x 15 mm, mounting holes 38 mm apart. |
| 1 | USB-C breakout board | Power input, 5 V. |
| 1 | 5 V power supply | |
| 1 | 5 mm LED and its resistor | One colour. About 120 Ω for red or yellow, 33 Ω for blue or white. |
| 1 | 1000 µF 10 V capacitor | |
| 1 | Ø2 mm brass rod | Cut to 29.2 mm. A piece of 1.75 mm filament or a round toothpick might work too, but I haven't tested those. |
| 24 | M2 x 6 screw | All M2 screws are self-tapping, countersunk. |
| 2 | M2 x 8 screw | |
| 18 | M2 x 10 screw | One is optional. |
| 3 | M2 x 12 screw | One is optional. |
| 4 | M2 x 16 screw | |
| 3 | M3 x 20 screw | Countersunk, into the ceiling. Add wall plugs to suit. |
| | Wire | The LED's wires can't be thicker than 0.8 mm each. |
| | Dupont leads and heat-shrink | |

### Printed parts

Download the model files from [MakerWorld](https://makerworld.com/en/models/3903518-articulated-glados).

### Building it

1. Flash the board and set each servo to its assembly angle. See the [firmware README](firmware/README.md), which also has the [wiring diagram](firmware/wiring.svg).
2. Put her together with the [poster](guides/v1/poster.png). It shows every part, where each screw goes and the build order.
3. Set up her voice with the [command line tool](cli).

If something on the poster is unclear, there are two interactive 3D guides. The [assembly guide](guides/v1/assembly.html) goes through the build step by step, and the [cable routes](guides/v1/cable_routes.html) show where each wire runs. GitHub shows them as source code, so download them and open them in a browser. They need an internet connection.

### Future improvements

- The clips that should hold the armour in place don't work. The rails do, but the armour needs glue to stay on them.
- The lift servo in the sphere doesn't seem worth it. It's the most complicated part to assemble, it makes her sag slightly, and its movement isn't that noticeable.
