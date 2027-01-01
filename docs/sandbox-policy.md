# B2L registered development Sandbox policy

`b2l_sandbox.c` registers the policy name `Sandbox`, so normal XNU MAC syscall dispatch reaches a provider rather than returning ENOPOLICY for every operation. It follows the unconfined A5 development behavior, with the verified iOS 26 operation 0x43 response retained.

## Activation and startup

Patch 0016 adds the source to the B2L build. Patch 0018 places `b2l_sandbox_register()` and AMFI policy registration in `mac_policy_initmach()`, before `mac_late` and machine lockdown. The original 0028 BSD-time placement faulted on the iOS read-only policy list and is superseded. Registration occurs only when both conditions hold:

- `b2l_arm64e_compat_enabled()` is true.
- Global code-signature enforcement is disabled.

Callbacks recheck that gate. The syscall provider also requires a 64-bit process, matching the verified user ABI. Disabled gates perform no registration. The permanent built-in provider has no NOTLATE/UNLOADOK flags; an existing policy of the same name wins via the MAC framework's EEXIST result. Successful repeated initialization does not register twice.

Existing patch 0015's op 0x43 fallback is retained. Normal registered-policy dispatch takes precedence, so existing real policy errors are not converted into successful fallback results.

## Behavior

| Entry | Development result |
| --- | --- |
| Sandbox operation 2 (`sandbox_check`) | NULL operation ("is this pid sandboxed?"): writes 1 when the target's entitlements request a sandbox, else unchanged; every permission query keeps the unconfined "allowed" answer |
| Sandbox operation 4 (container path) | The caller's container recorded from launchd's spawn attributes; else its own `HOME`, if its entitlements request a sandbox and `HOME` is an absolute directory; otherwise ENOENT. Other pids always get ENOENT |
| Sandbox operations 5/6 | Issue, consume and release extensions (`b2l_sandbox_extensions.h`). A token stays good until the restart, also after a release and after the end of the program that issued it (round 143; boot 146: WebKit's GPU process and PlugInKit were told ENOENT for tokens already used once). None is kept (round 180): a token says what it is for and begins with a digest of that, keyed anew at every start, as the native provider's do. Until then each took one of 16384 places; in boot 198 Spotlight's index asked for one a file, and from then on everyone was told ENOSPC, tccd for the camera among them. What a program holds is kept until it gives it back or ends, 65536 at most |
| Sandbox operation 0x43 | Copy in two 64-bit output pointers; write 64-bit zero to each non-NULL output; return copyio error or success |
| Other Sandbox operations | Success, matching the requested unconfined A5 default |
| PRIV_WORK_INTERVAL (`1008`) | Grant through `mpo_priv_grant` |
| Other privilege grants | EPERM, allowing normal root/other-policy composition |

## Extensions (round 180)

A program that may open a file hands it to another by a token: 73 letters, until round 180, whose meaning the kernel kept in a table. It had room
for 16,384 tokens not taken yet, freed when their issuer ended. iOS 27's `fileindexerd` issues one for every file it gives to Spotlight; they are
not taken and it does not end. In boot 198 the table was full eight minutes after the start, and from then on **every** program was told ENOSPC (28):

- geod hands the big tiles of Maps to the app by a file and a token. Without the token GeoServices cannot decode the answer (-15), VectorKit has no
  `DaVinciMetadata` (its resource 29), the list of what a detailed city is made of, and asks again every five seconds: the ordinary map of a big city was
  an empty grid from near. Smaller towns, the map from farther away and the satellite's do not ask for it, and were drawn;
- tccd could not hand out contacts, photos and camera, containermanagerd the containers, assetsd and PosterBoard their files.

Now a token says itself what it is good for (kind, whether it may write, for which process, class, path), behind an HMAC-SHA-256 made with 32 random
bytes the kernel draws once a start and tells nobody. Any letter changed and it is refused. So any number can be issued, and what is kept is only what
somebody holds, until it is released or its holder ends. What an app may hand on has not changed: that is asked when it is issued. There is no boot
argument to go back: the table was the fault, and nothing else here depends on a token's length (libsystem_sandbox sets aside 16,368 bytes for one).

Build 0107 adds the operation 2 and 4 answers (`b2l_sandbox_identity.h`) as an owner-approved exception to "report, don't fabricate": MessagesBlastDoorService refuses to run unless `sandbox_check(getpid(), NULL, 0)` reports a sandbox, and ExtensionKit audio units abort in PlugInKit without a container path. Build 0108 also records the container launchd passes in the Sandbox spawn attributes, through `mpo_proc_check_launch_constraints`, and drops it at process exit (`b2l_sandbox_container.h`). A process counts as sandboxed when it has a recorded container, `com.apple.security.app-sandbox` = true, a `com.apple.private.sandbox.profile:embedded` profile, or `seatbelt-profiles`. This is identity only: nothing is confined, and BlastDoor parses untrusted message content without isolation.

No MAC privilege-check hook is installed. An existing restricting policy still wins through `priv_check_cred`; a grant does not override a MAC denial. Root's normal privilege behavior remains in XNU.

The op 0x43 pointer pair is snapshotted before output writes, including overlapping input/output locations. Copyout follows ordinary partial-write semantics: a later output fault may occur after the first zero has been written. No process names, IDs or output data are logged. Atomic first-use logging is bounded to 129 operation lines and 65 privilege lines per boot, plus initialization status.

## The fence (round 154)

Until build 147 an app the phone's owner installed could read everything the user `mobile` can: photographs, messages, contacts,
Safari's history and cookies, the other apps' folders; and open the camera's and the microphones' devices, which are 0666 because
the services that use them are not root. `b2l_fence_rules.h` (the rules, no kernel call) and `b2l_sandbox_fence.h` (the hooks)
close that. Boot-arg `b2l_fence`: 0 off, 1 everything is only written in the log, 2, without it, the fence.

- **Who is inside.** A program of `/private/var/containers/Bundle/Application`, where installd puts them, and any program under a folder
  apps write in. `b2l_amfi.c` marks its credential at the exec, so a thread or a child of it has the mark too.
- **Its own folder** is the one launchd was told for it (`SandboxContainer`, from RunningBoard), else its `HOME`, read before its own
  code runs, and only if it is a container's. It reads and writes there, except the label containermanagerd knows it by.
- **The rest of `/private/var`**: nothing is written. What iOS reads inside every app is read (global preferences, fonts, time zones,
  MobileGestalt's cache, our compiled shaders); the rest of `/private/var/mobile`, the keychain's folder, the logs, others' temporary files are not.
  A place that is on neither list is let through and written in the log.
- **What the system hands to it** by a sandbox extension (a picture picked, its group's folder, a document) opens, for reading only when
  the extension's class says read. It hands on to others only what it may touch itself.
- **Devices**: null, random, the terminal. Not the camera, the microphones, the satellites, the disks.
- **Programs**: it starts none, signals none but itself, reads no other one's memory or arguments.
- **Services that ask** (`sandbox_check`, also launchd for a service's name) hear the same about files, and that it may not change
  another program's settings; "is it sandboxed" is answered yes.

What it does not do yet, in the log for now (`B2L FENCE: an app, calls ...`, `opens ...`): the services an app calls and the drivers it
opens are not chosen; each service still decides by itself whom it answers. The network is not looked at. iOS's own programs
are outside, but for WebKit's pages (`com.apple.WebKit.WebContent`, below). And the
storage is not encrypted: all this holds while iOS runs, not for who reads the disk by a cable.

**Web pages (round 168).** They run what strangers wrote, so they are inside too, in Safari and in every app that shows one. From round 154
to 167 they were watched: in 26 starts they asked for five settings files and for nothing of the owner's; what touches files is done for
them by the services beside them (network, video, the windows). The same rules, and other apps' folders are shut also when nobody told the
page its own. A picture the owner chooses to upload comes by a sandbox extension. `b2l_fence_web=0` only watches again. In the log:
`B2L FENCE: a web page, ...`.

`tests/test_fence.py` tries the rules and every hook against a pretended kernel: both ends of a move, hard links and clones, `..`,
a file without a name, a rewritten `HOME`, extensions, a full table, no memory, and that the log names nothing personal.

## Verification

```sh
python3 tests/test_registered_sandbox.py /path/to/prepared/xnu /path/to/xnu-overlay
python3 tests/test_sandbox_identity.py
```

The first test compiles the actual provider source, actual XNU `__mac_syscall` dispatch and actual `priv_check_cred` composition under ASan/UBSan, with bounded synthetic copyio and MAC registration models. It covers all 128 operation numbers, explicit A5 defaults, op 0x43 NULL/overlapping outputs and faults, disabled/enforced gates, 32-bit rejection, real-policy precedence, dynamic-list cleanup, registration errors, privilege restriction/root composition, and concurrent atomic logging across 16 threads.

`test_sandbox_identity.py` compiles the actual identity header with kernel boundary mocks: entitled and unentitled self/other queries, permission queries, unknown pids, unreadable input, HOME parsing bounds, buffer size, non-directory and missing HOME, and reference/allocation balance.

The patch-sequence test reconstructs the pinned upstream files, applies the complete sequence, verifies upgrade/idempotence and refuses unrelated edits. Native translation-unit compilation against the existing XNU 12377 build headers/arguments also passed; this is not a full kernel build or device runtime confirmation. No Apple closed binaries are included.
