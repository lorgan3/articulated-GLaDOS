# Rubber band for an SG90 in the sphere

The servo in the sphere (the lift servo) carries the most weight. With the figure leaning all the way forward, the CAD model puts it at 46 % of an SG90's stall torque. An MG90S has the same body and more torque, so it is the easy fix. Use the band if you only have SG90s and this one buzzes, gets hot or sags when you hold the lift at the top of its range.

The band is a rubber loop inside the sphere. One end hangs on a hook that stays still, the other on a hook that turns with the sphere, so it helps lift the body. In the model it brings the servo's worst load down to 25 % of stall.

I have not built this yet. The sizes and forces below come from the model, so expect to try a few loops.

## What you need

- 1 printed `lift_band_lug_optional`, 3 walls, 15 % infill, flat hook on the bed. The other hook is already part of the +Y sphere half.
- 1 M2 x 6 screw to lock the lug.
- 1 rubber loop or O-ring, about 9 mm inside diameter with a 2.5 mm cord. That is about 36 mm around the middle of the cord. It should pull about 20 N when stretched to twice its length.
- 1 piece of Ø2 brass rod, 33 mm long, both ends filed to a small chamfer. This is a temporary lock pin and comes out again.
- A bent paper clip to pull the loop with.

Never stretch the loop past twice its own length, about 72 mm around. It is already there at lift 0.

## While building the sphere

Lift 0 is the hanging pose, with the shaft's flat facing away from the C frame. Lift 60 is the sphere turned all the way up. The step names are the ones in the [assembly guide](assembly.html).

1. **Lug onto the tail pin** (1e, before the tail pin goes into the gear). Slide the lug over the tail pin, its D on the pin's flat and the hook at the end away from the gear. Leave 4.8 mm of the pin sticking out of the lug's plain end, because that part goes into the gear. Drive the M2 x 6 onto the flat.
2. **Tail pin into the gear.** Push the pin in until the lug's plain end sits against the gear. Fit the shaft into bearing 608 A as the guide says. The hook's flat face should be level with the open rim of the +Y half.
3. **Loop onto the hooks** (before the servo goes in). Hold the shaft and turn the sphere half to lift 60, where the hooks are closest. Put the loop round the tip of the lug's hook and down into its round hole. Pull the other end to the sphere's hook with the paper clip, round its tip and into its hole. One strand runs behind the hooks and one in front.
4. **Lock pin in.** Turn the sphere back to lift 0 and hold it. Push the brass pin through the small hole in the +Y half from outside until 5 mm is left sticking out. Let go. The band now holds the sphere against the pin, just above lift 0.
5. **Close the sphere** with the servo, 608 B and the -Y half, as in 1f and 1g. Keep the pin in.
6. **Sphere onto the fork** (1h), including the boss screw. The sphere only slides on at lift 0, so the pin stays in until that screw is tight.
7. **Pull the pin out.** Do this before you power the servos.

## On a finished figure

The guide's joint screw `join_1` is hidden behind the fork until the sphere is turned past its normal range. You need the servo to get there. Angles here are servo angles, as the web page shows them.

1. On the web page, under Servos & assembly, set the lift's Max to 176 and save. Move the lift to 176 and take `join_1` out.
2. Send the lift to its assembly angle, 17. It holds that angle as long as the power stays on.
3. Take out `tab_1`, `tab_2` and `join_2`, then remove the -Y half, the servo and 608 B. Leave the pinion on the servo. Now switch the power off and don't turn the servo by hand.
4. Pull the tail pin straight out of the gear. It is a tight fit.
5. Follow steps 1 to 4 above. The gear is still on the shaft in 608 A, and the fork holds both for you.
6. Put 608 B, the servo and the -Y half back at lift 0, with `tab_1`, `tab_2` and `join_2`. Pull the lock pin out.
7. Power up, move the lift to 176, put `join_1` back and set Max back to 163.7.

The armour can stay on.

## Afterwards

The figure no longer hangs straight down without power. The band lifts it to about lift 33, which is 98 on the web page. The firmware also stops powering a servo once it has rested for 1.5 seconds, so she may rise from her home pose on her own. If she does, set the lift's *Home, at rest* to about 98.

If she still sags, try a slightly smaller or stiffer loop. If the servo now has to fight to pull her down, go the other way. Rubber loses roughly 10 to 20 % of its pull in the first weeks, and the loop rubs on the hooks, so check it for wear now and then.
