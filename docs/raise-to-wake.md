# Raise to wake (round 177)

Settings, Display & Brightness, Raise to Wake: the display comes on when the phone is taken up to be looked at.

**What iOS asks for.** Settings shows the row when CoreMotion's `CMWakeGestureManager` says the gesture is available, and
that depends on Apple's motion coprocessor alone; no question to MobileGestalt. SpringBoard starts the manager while the switch
is on and gets an event, "raised", with which it wakes the display as for the side button, only weaker: not during a call at the
ear, not in lost mode, and a page nobody looks at is dark again after a few seconds.

**What the phone has.** The sensor hub's program (Samsung's) knows the gesture by itself: number 36, "wake up motion", the one
Samsung's own Lift to wake uses, and number 27, "pick up". Both are in the list of sensors the hub reported in every boot. They are
switched on like any sensor and speak once a gesture was made, one byte.

**How it is put together**

- `xnu-overlay/bsd/dev/ssp/b2l_raise.h`, the rule: both gestures are asked for two seconds after the display went off, only while
  the switch is on, and off again when it comes on. The first counts at once. "Pick up" says nothing of what the phone was taken up
  for: the accelerometer is read for at most a second after it, and it counts only if the phone is then held to be looked at.
- `xnu-overlay/bsd/dev/b2l_shub.c`, the hub's thread. In the dark it sleeps until the hub's wire is high (`B2LWakePins.h`, gpa1-7;
  [power](power.md), "what still looked, looks no more"), a gesture awaited or not.
- `kern.b2l_raise` (`xnu-overlay/bsd/dev/b2l_home_screen.c`): SpringBoard writes the switch and one of its threads sleeps in a read
  until the phone is raised. `kern.b2l_raise_can`: is there a hub that tells it?
- `userspace/b2l-raise.h`: in SpringBoard and Settings alone (there once CoreMotion is loaded, which Settings does late: round 178), CoreMotion's manager answers with that, and in SpringBoard the one
  manager is ours. SpringBoard gets CoreMotion's own event.

**Off at first.** On an iPhone the switch is on until it is touched. Here "off" is written once, if it was never touched.

**What it costs in the dark** (by reasoning; to be measured on the phone with `power`):

- The hub's processor reads the accelerometer anyway, for the steps; a gesture is a second look at the same readings. By estimate
  well under a milliwatt.
- The phone's processors: nothing. The hub's thread sleeps in the dark whether a gesture is awaited or not, and wakes when the hub speaks.
- Every raise that was none lights the display, and wakes the processors, for some seconds. That is the real price, as on an iPhone,
  and why the switch is the owner's.

**In the log**

| Line | Meaning |
| --- | --- |
| `B2L SHUB: raise to wake: with the display off the hub looks for its "wake up motion" and "pick up"` | the switch is on, the display went off for the first time, the hub took both |
| `B2L POWER: wake pin gpa1-7: it tells by its interrupt` | the hub's wire; "looked at": there is no interrupt, the thread looks every quarter of a second as before |
| `B2L SHUB: raise to wake: "wake up motion", value 1, N ms after it was asked for: raised` | a gesture (the first twelve); "how is it held?": a pick up, the next line says the pose in thousandths of a g; "not counted": with the display on, or told within 0.4 s |
| `B2L SHUB: raise to wake: that gesture is told as soon as it is asked for` | four times in a row: not a gesture, left alone until the next boot |
| `B2L SB RAISE: the phone was raised: SpringBoard is told` | the event is SpringBoard's (the first three) |

**If it does not work.** No line of a gesture after the phone was raised with the display dark for more than two seconds: the hub's
program knows the number and never tells it (a port of a tablet of Samsung's saw that of its "pick up"); then an accelerometer read slowly
through the hub's own store is what is left. Woken by nobody: the log says by which of the two gestures.

`b2l_raise=0` in the boot arguments: no switch in Settings, nothing asked of the hub, nothing changed in SpringBoard. `1` only
"wake up motion", `2` only "pick up", `3` both (by itself). `b2l_wake_pins=0` or `b2l_shub_irq=0`: the wire is looked at.

Tests: `tests/test_raise.py` (the rule, and SpringBoard's side on a made-up runtime), `tests/test_shub.py` (the driver on a made-up
hub, scenes `raise*`).

The switch is written on the main queue, not while the library is loaded: Foundation is not ready there yet, and the string a written
preference needs calls itself for ever. That was boot 194, a SpringBoard that fell at every start. Since then a SpringBoard that finds
a start before it that never went well starts without what is ours (`userspace/b2l-safe-start.h`, `kern.b2l_home_start`,
`tests/test_safe_start.py`; `B2L SB SAFE` in the log; `b2l_sb_safe=0`).
