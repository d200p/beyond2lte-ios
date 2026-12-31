# Photographs that are "still being looked at"

Photos looks at every picture once: which scenes, people, animals and things are in it, whether it is one that is to be shown at all. On this
phone it never came to an end, for all of them failed (`Failed to perform SceneNet analysis`, `ESPRESSO_STATUS_ERROR_IO`, 90 of 90 in the logs).

## Why

iOS asks for a neural engine, hears that there is none, and takes the processor: that is right, and not what is wrong. An iPhone's image has
each network's plan (`.espresso.net`, `.espresso.shape`) and a program for Apple's engine (`.H17.espresso.hwx`), but for a hundred of the 429 networks
not the weights a processor would need (`.espresso.weights`, or `.espresso.weights_nonane`, "not the neural engine's", as Apple calls them). The file is
simply not there, and no answer of ours can bring it.

macOS has them: it also runs on Macs with an Intel processor. macOS 26 has the same networks as iOS 27.2.1 for all of this: their plans have the
same names, with the same identifiers in them, and the same lengths to the byte (compared by script, 31 December 2026). Twenty files, 140 MB:

| Networks | What for |
|---|---|
| SceneNet 5.13 (4 plans, one file) | scenes and things, how good a picture is, and what the small classifiers behind it are fed with |
| mrcdetector, MRC5heads, landmarksflow, shotflow, facerec (3), faceSemantics | faces, and whose they are |
| torso (3), pet (2), personsemantics, HyperDETR | people, animals, what belongs to them |
| ivs, SCL | sensitive pictures |
| ANSTKit's model, cnn_emoji_mlscaler | the camera's faces, larger emoji |

Not brought by this: reading text in pictures (the network that finds the lines, `cr_td_model_v3`, has another plan in macOS 26), searching
with one's own words (its networks, `md8`, are newer than macOS 26), and everything that is made for the camera's own processing.

## How they get to the phone

They are Apple's files. They are not in this repository, and nothing here fetches them: the owner takes them out of their own copy of macOS.

1. A list of what goes where, with the length each plan has in the phone's iOS: `scripts/weights-pack.py` says how it is written.
2. `python scripts/weights-pack.py LIST.json weights.b2lw`
3. `pwsh scripts/usb-install.ps1 -Key KEYFILE weights.b2lw`, with iOS running and the cable in. No restart.

The kernel unpacks it (`xnu-overlay/bsd/dev/b2l_weights.h`), and says `B2L WEIGHTS: done: 20 made (139 MB), 0 were there, 0 gone`. It takes only
files of weights, in the two folders of iOS's frameworks, beside a plan of the length the list names; it looks at the whole pack before it
writes; it never writes to a file of iOS's own; and a file can be read only once it is whole. What it has made it knows by a mark (`UF_NODUMP`).
`--gone` makes a pack that takes the same files away again.

## What to look at

`mediaanalysisd` in iOS's log: no more `Failed to perform SceneNet analysis`; then Photos, with the phone charging and left alone. It runs on the
processor, so it takes longer and makes more heat than on an iPhone. Not yet seen on the phone.
