# Installing an .ipa on the phone

Round 153, `userspace/ipa27`. In build 147 on the phone (boot 164); no app was installed with it yet: touching an `.ipa` in Files froze
Files, which was the data volume's driver (round 154). The question never came in builds 147 and 148: Files' folder was looked for by its
group's name, which is in a file that only root may read, and SpringBoard is not root (round 155: found by what is in it).

## For who uses it

1. Get the `.ipa` into **Files**: download it in Safari, or move it to *On My iPhone* or its *Downloads*.
2. Nothing has to be touched: within a few seconds SpringBoard asks **«Vuoi installare …?»** with the app's version, identifier and size. *Annulla* leaves the file alone; it is
   not asked about again until it is renamed or replaced.
3. After **Installa** it says how it went. The app is on the Home Screen or in the App Library and is deleted as any other.

Any app of any developer, whatever signature it has, expired or none. No list, no PC, no account. Two kinds are refused, and the
reason is said:

- **still encrypted by the App Store** (`cryptid` in the program): only Apple gives the keys, to an activated iPhone;
- **the App Store's with that protection taken away** (`SC_Info`, `iTunesMetadata.plist`, or the App Store's certificate in the
  signature): the installer does not take copies of that kind.

### From the PC

```
pwsh scripts/usb-install.ps1 -Key KEYFILE app.ipa other.ipa "C:\Downloads\*.ipa"
```

Round 172, for the owner of a phone whose image has a key ([the phone from the PC](usb-bringup.md#round-158-the-phone-from-the-pc)). The
file goes over the USB cable, with a sum over all of it, and is installed at once: the key is the answer that the phone asks for otherwise, so no
window is shown on it, and the PC says how it went. The same apps are taken and the same two kinds refused. A file that is
no `.ipa` is put in Files' Downloads. It works from a minute after the Home Screen on; the phone may be locked.

**What such an app can reach.** Since round 154 the kernel keeps it to its own folder and to what iOS hands to it
([the fence](sandbox-policy.md#the-fence-round-154)). It is not Apple's sandbox, and the question still says so: install what you trust.

## How it works

| Step | Where | What |
| --- | --- | --- |
| Waiting | SpringBoard | Two `dispatch` sources on the folders of Files: nothing runs while no file changes. It starts a minute after the Home Screen. Files' folders are the `File Provider Storage` of iOS's groups and its `Downloads`; while there is none, which Files makes when it is first opened, they are looked for again every half minute |
| Looking | `ipa_zip.h`, `ipa_macho.h` | The archive is read where it lies (`mmap`). A name or a link that leaves the app's folder, a wrong sum, an entry with a password: refused |
| Asking | `ipa_install.m` | A window of its own on the phone's screen, never the car's, and not over the lock screen |
| Signing | `ipa_macho.h` | Every program inside first, then the app: an ad hoc CodeDirectory (0x20400, SHA-256), `CodeResources`, entitlements in XML and DER. A fat program keeps its arm64 part |
| Installing | iOS | `+[IXAppInstallCoordinator installApplication:consumeSource:options:completion:]`, the road of the Finder's service. Containers, icon and deletion are iOS's own |

**`installd`** takes an ad hoc signature only where signatures are not enforced, and believes that only of Apple's internal builds.
Here it is true (`cs_enforcement_disable=1`), so the library, inserted in `installd` too, answers that one question
(`codeSigningEnforcementIsDisabled`). No file of iOS is changed, and iOS's other checks are left as they are: resources against
their hashes, the minimum version, and at each start of an app Apple's list of prohibited ones.

**Entitlements** go through a list: the app's identifier and team, its keychain and app groups, the two about memory. Anything
else, `com.apple.private.*` first, is left out, because this kernel would honour it.

**The kernel** treated every program of the data volume as the system's (`b2l_amfi.c`), which was right while only Apple's own were
there. Now the place decides: an app in `/var/containers/Bundle/Application` keeps its identity and entitlements but is not a
platform program; a program in `/var/mobile`, elsewhere in `/var/containers` or in `/var/tmp`, where apps can write, has neither.

## If something goes wrong

- "Il file è incompleto": it begins as an `.ipa` and has no end. In builds up to 160 a download in Safari could lose its last bytes on the
  phone itself ([why](apfs-data-volume.md#round-172-a-clone-waits-for-the-last-writes)): download it again, or send it from the PC.
- `b2l_ipa=0` publishes no library: neither SpringBoard nor `installd` has it.
- A file is written down before anything is done with it, so SpringBoard never meets the same one twice; if it ends while the
  installer itself starts, the next start is without it.
- `installd` starting again and again loses the library until the next boot, as the other daemons do.
- `ipa:` in the unified log (`dev.b2l.ipa`) and on the console says what it did, without the names of files or apps: `ipa: 122 groups, 4 folders of Files
  watched`, `ipa: a file to look at`, `ipa: refused: ...`, `ipa: iOS's installation: ...`.

## Not known yet

- Programs of other developers are plain arm64, the libraries of this port arm64e. dyld's public source loads the latter in the former
  when pointer authentication is off (`load_arm64e_keysOff`), and iOS's own STExtractionService, plain arm64, runs here. Whether a
  game that draws with Metal does is to be seen.
- Push notifications, purchases, iCloud and whatever asks Apple for an activated iPhone do not work.

## Tests

`tests/test_ipa_sign.py` (every hash made again), `tests/test_ipa_zip.py` (868 harmed archives), `tests/test_ipa_install.py` (a whole
app with a framework, an extension, languages and a link, judged by `codesign --verify --deep --strict` on a Mac; what the kernel left there for the
PC), `tests/test_usb_install.py` (the script for the PC against a pretended phone, on Windows),
`tests/test-lifecycle.py` (whose a program is).
