# Dictation, and what iOS does without a neural engine

Round 177. Read in the programs and files of iOS 27.2.1 and in the phone's logs of boots 190 and 191. The pieces of this
round: two properties in `uefi/XnuLoader/DeviceTree.c` and `keyboard_dictation_off` in `userspace/b2l-gpu.c`.

## Is there a neural engine? The phone says no

- MobileGestalt's `HasAppleNeuralEngine` is yes when `AppleNeuralEngineSubtype` is a number above 0, and that is the property
  `ane-type` anywhere in the device tree. This tree has none, so the answer is no, and it is the truth. No other answer of ours (the model
  name, the kernel's drivers) is asked for this. `tests/device_tree_test.c` keeps `ane-type` out.
- Over forty libraries of iOS ask it, and choose the processor or the GPU by themselves: CoreML, Espresso, Vision, MediaAnalysis. In
  the logs: `Failed to create ANE context, fall back to MPS context`, `Failed to create MPS context, fall back to CPU context`.
- To say that there is one would be false, and worse: programs would then wait for a driver that is not there.

## Dictation

What decides, in the order iOS asks:

1. `dictation` (`/product`): the switch in Settings > General > Keyboard.
2. `offline-dictation` (`/product`), MobileGestalt's `OfflineDictationCapability`. `assistantd` recognizes speech on the phone only with it
   (`_AFIsDictationRequestEligibleForOnDeviceDictation`), and `corespeechd` opens its service for it only then; the log said
   `Doesn't support ASR on Device`. The neural engine is not part of this question. (It is part of another: Siri on the device and the
   newer `SpeechTranscriber`, which want an engine of type H13 or later and stay off.)
3. The language: `/System/Library/UnifiedAssetFramework/Gestalt/com.apple.dictation.ondevice.plist` has it_IT for all devices.
4. The model, `com.apple.siri.asr.assistant.it_IT`: not in the system, `mobileassetd` downloads it from Apple. That way works on the phone
   (it has fetched other models). What is inside for this phone's name was not seen: nothing was downloaded for this study.
5. The recognizer (`EmbeddedAcousticRecognition`): a network given as a program (`.mil`) with the processor among its places runs
   on the processor with BNNS (`MilShouldUseBnnsFallback`, `CreateBNNSFallbackEngine`) when the device is a small one, and "small" is what it
   calls an engine type below 32, none included; or when the neural engine's program cannot be made. A network that comes
   only compiled for the engine cannot.

1 and 2 were ours: this port did not say them, because nobody had tried. They are said now. A third thing was ours: at every start
`b2l-gpu.c` turned dictation off, also after somebody had turned it on (boot 35's keyboard went round in circles over it). It now
writes "off" only where nothing is written. The keyboard's notices stay limited to one in two seconds (`b2l-kbd.c`).

Not done: dictation by Apple's servers. It wants Siri's registration of a genuine device, which this port does not touch.

How to try it: Settings > General > Keyboard > Enable Dictation, and Italian under Dictation Languages if it is offered (this port wrote
en_US there when the list was empty), the phone on Wi-Fi and charging, a while for the model (a big
download). Then the microphone on the keyboard. In iOS's log, of `assistantd`: `Dictation: force offline speech recognition` with the
language is the good way, `offline speech recognition not available` means that the model is not there. If the model comes and does not
run, the recognizer's own lines say which network. The line `keyboard: dictation is on, as it was left` is ours, at the next start.

To watch: with the two answers iOS may fetch a speech model by itself, on Wi-Fi, before anybody turns dictation on; and boot 35's round of
the keyboard (heat, a slow keyboard) if the limit on its notices were not enough. Off: the same switch in Settings. The properties do nothing by themselves but show the switch and let `corespeechd` listen.
MobileGestalt keeps its answers in a file; the new ones are read when that file is set aside
(`xnu-overlay/bsd/kern/b2l_persona_seed.c`, a new name of the backup).

## Photos: "still looking at the library"

`mediaanalysisd` fails on every picture (90 of 90 in the logs) with `Failed to perform SceneNet analysis`, `ESPRESSO_STATUS_ERROR_IO`:
the file of weights is not there. In the system's image, of 521 networks 240 come without weights for a processor or a
GPU (counted by the files' names; `what-remains.md` counted fewer kinds of name, 145 of 433): 52 have the network's plan and a program for
the A18 Pro's engine (`.H17.espresso.hwx`), 81 only such a program, the rest other mixtures. Among the 52
is SceneNet 5.13, on which scenes, people and safety stand; its small classifiers have their weights and nothing to feed them.
Reading text in pictures fails for the same reason (6 of 17 networks).

- iOS has the general fallback, and takes it: it asks for the processor, and the weights are missing.
- No truthful answer brings them. They are part of the system's image and not of an asset that `mobileassetd` could fetch: there is no
  asset set for them in `/System/Library/UnifiedAssetFramework/AssetSets`. Every device iOS 27 runs on has a neural engine, so Apple
  has no reason to put them in an iPhone's image.
- The weights inside a `.hwx` are packed for that engine. To unpack them would be a study of its own, with no certain end.
- What could be looked at: whether the image of another Apple device with the same iOS version has the same network with its weights (the
  simulator's, a Mac's). They would be Apple's files, to be taken by the owner from their own copy; the port could not carry them.

Until then the work is tried again and fails each time the phone charges and is left alone.
