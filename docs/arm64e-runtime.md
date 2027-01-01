# B2L ARM64e development runtime

This is an opt-in runtime compatibility service for the plain ARM64 B2L kernel.
It leaves `HAS_APPLE_PAC` disabled and retains the real ARM64_V8 host subtype.
It does not modify executable files or claim authenticated-pointer security.
[Build 0028](build-0028.md) separately supplies explicitly unauthenticated
AMFI development metadata, without a verified signature or fake crypto provider.

## Activation and execution

`b2l_arm64e_compat=1` is parsed at kernel TUNABLES startup. `b2l_precompiled=1`
additionally selects the [precompiled-root mode](arm64e-precompile.md). Its message uses
the lock-free early framebuffer sink because normal printf/log locks are not
yet initialized at that startup phase. Other values leave the
service disabled. Binary grading accepts versioned ARM64e ABI version 0 only
when this service is enabled. Native ARM64_ALL/V8 grading is unchanged. The
process records its actual executable ARM64e subtype; the exception wrapper
checks that process metadata and EL0 AArch64 state before invoking the decoder.
Kernel exceptions and ordinary ARM64 processes never enter the compatibility
service.

The undefined-instruction hook reads the trapped instruction through XNU's
existing fault-aware COPYIN path. The wrapper snapshots x0-x28, FP, LR, SP, PC,
and CPSR. The decoder produces a separate candidate; state is committed only
on successful emulation. Unhandled instructions and callback faults retain the
original exception path and saved state. Next PCs require an aligned, nonzero
EL0-range address. Executability is not looked up and the target is not read:
the committed PC is fetched by the CPU after ERET, and an unmapped or
non-executable target takes the ordinary EL0 instruction-fetch fault exactly as
after a native `BLR`/`RET`. Until 2026-11-09 the wrapper also took the VM map
lock twice per trap (current and next PC); sampled telemetry on the S10+ put
that at about 6 of the 9 microseconds of every successful trap. No pointer
address bits are guessed, masked, or canonicalized.

The native scalar assembly decoder computes PAC/AUT/XPAC and authenticated
branch/return candidates. C performs bounded memory callbacks and validates all
next PCs before committing. Authenticated loads use a raw base followed by the
architectural offset and load. LDAPR uses fault-recoverable aligned XNU atomic
copyin32/64 loads and a DMB ISH acquire barrier; byte/halfword reads extract the
requested scalar from its containing aligned 32-bit user word. No helper uses
x18, SIMD/FP, Apple system registers, or hardware PAC instructions.

## Pointer ABI and software PACGA

PAC/AUT/XPAC operate as identity transformations in the explicitly selected
**stripped-pointer development ABI**. They do not validate signatures. Therefore
all pointer-producing fixups must provide unsigned addresses consistently.
Shared-cache v3/v5 authenticated fixups have a B2L opt-in raw-target writeback
path. Native hardware-PAC paths are unchanged. Since these raw pointers are the
same across tasks, no per-task authenticated-cache key remapping is introduced.
The kernel supplies dyld's `ptrauth_disabled=1` apple string for opted-in ARM64e
images. This handoff does not alone establish compatibility with every dyld or
per-image chained-fixup implementation.

PACGA has three boot-selected result ABIs. `b2l_pacga_mask=1` returns
`Xn & 0xffffffff00000000` without any key; it is the only ABI the native cache
can rewrite into one instruction, and the cache forces it when the root already
carries such rewrites (see [native cache](native-cache.md)). `b2l_pacga_siphash=1`
selects SipHash-2-4. Otherwise PACGA is a software QARMA5 hash computed by the
scalar AArch64 helper, not an identity or constant result. A 128-bit key is generated lazily from XNU's
boot-seeded PRNG under an initialized mutex on the first EL0 PACGA operation.
The key is shared across processes for the lifetime of one boot; it is neither
persisted nor logged. Per-process PAC key changes are not emulated. Portable C
is retained as an independently tested reference implementation.

## Integration and verification

`0006-b2l-arm64e-compat.patch` supplies grading, the exception hook, raw cache
fixups, dyld handoff, source lists, private header export and per-object build
flags. New sources are a separate `xnu-overlay/osfmk/arm64` overlay. The core C
object requires `B2L_COMPAT_USE_ASM`; all C helpers use `-mgeneral-regs-only`.
The native wrapper, core, QARMA, four modified runtime translation units, and
two assembly helpers passed ARM64 iOS 26.5 object compilation.

Focused tests compile the actual shipped wrapper/core/QARMA sources under
ASan/UBSan with mock fault, execute-protection, entropy and lock boundaries.
They verify opt-in rejection, process/EL restrictions, failure without register
mutation, FP/LR/SP/CPSR preservation, branch validation, one-time random-key
initialization, stable PACGA output and acquire-load width/alignment behavior.
A separate harness compiles the actual grading and process-classification
functions to verify the ABI/version gate and unchanged host identity.

## Explicit remaining requirements

The B2L pager assembles a 16 KiB logical slide page from four separately
faulted 4 KiB source pages in wired scratch memory. It validates the original
chain offsets, applies the raw v3/v5 rebases there and copies only the requested
4 KiB slice into the destination UPL. Backing files stay unchanged. Busy pages,
object locks and paging references are released between source faults. Each
fault attempt gets a fresh fault-info snapshot because shadow traversal can
adjust its offsets. Partial logical pages and malformed chains fail closed.
The scope is enabled B2L compatibility with 4 KiB VM / 16 KiB slide pages only.
Actual-source ASan/UBSan tests cover noncontiguous physical pages, all slices,
malformed chains, flags, transactional faults and VM-reference cleanup, with a
negative control that reproduces the earlier mutable-fault-info bug.

This slide-page support does not implement 16 KiB code-signature validation on
a 4 KiB kernel. The existing CodeDirectory admission guard remains unchanged;
simply relaxing it would risk hashing beyond a physical page. That is a
separate signed-execution integration requirement.

The unavailable-AMFI guards remain in place. Build 0028 provides unsigned
rootfs XML entitlement/platform metadata; signed-executable context adjustment
and DER/CoreEntitlements remain unsupported. Other unimplemented ARM instruction extensions,
userspace ABI expectations, page-size assumptions, dyld per-image fixups,
code-signing formats and unavailable device/framework services remain possible
subsequent blockers. Passing host/native compilation does not establish that
launchd or SpringBoard runs on the device. Trap emulation also carries per-trap
exception/copyin/VM lookup overhead; it is not a native-speed execution claim.

## Reproducible checks

Run on an AArch64 Mac with Xcode command-line tools, LLVM tools, Python 3 and
QEMU installed:

```sh
bash scripts/test-arm64e.sh /path/to/prepared/xnu
python3 tests/test_userdata_patch_sequence.py /path/to/pinned/xnu
```

The test runner writes generated fixtures and binaries only into a temporary
directory. The code and all committed fixtures are project source, public
algorithm parameters or synthetic data; no Apple binary or device key is included.

## PoC scope and later cache

Build 0016 includes this resident kernel service and enables its boot argument.
This is a proof of concept, not complete iOS compatibility. Every unsupported
instruction currently enters the exception path; the assembly handlers and
QARMA avoid depending on native PAC, but do not remove exception overhead.
Build 0016 had no background daemon, on-disk executable rewriting or translation
cache. The later [persistent observed-instruction cache](native-cache.md) and
the host [offline precompiler](arm64e-precompile.md) now rewrite convertible
sites on disk; PACGA, LDRA and unknown instructions still trap.
First device evidence should distinguish architecture admission, actual EL0
execution and subsequent failures. A successful build alone proves none of
those runtime stages.

## Round 157: JavaScript's conversion without a trap

FJCVTZS turns a double into an integer as JavaScript wants it. It is of
ARMv8.3, these cores do not have it, and since build 0143 the kernel makes it,
at an exception each. `js=` in `B2L LIVE` counts them: 905 000 a second for
half a minute of one page in boot 167, whose process used 33 s of processor in
those 30 s. WebKit had no JIT then, so every page's scripts were interpreted and
met it often.

`scripts/fix-jcvt.py` gives each of the 1130 places in JavaScriptCore and
WebCore a jump to 23 words of ARMv8.0 with the same result and the same flags,
in zeros at the end of the same mappings. FCVTZS to 64 bits is right modulo
2^32 for everything under 2^63; what is larger goes to the kernel as before.
62 places in other libraries stay as they are. It is written into the cache on
the phone, in the system volume, and can be undone; the kernel does not change. On
the phone since 25 December 2026; iOS starts with it (boot 168).

`tests/test_fix_jcvt.py`: the words against the assembler, 60 112 numbers
against the definition, a made-up cache, each word left out once.

## Round 180: a method's address of zero

`servicesintelligenced` (boot 198) and `audioaccessoryd` (26 December) ended with a jump to zero inside `objc_msgSend`: the method's name had been found in
the class's table and the address beside it was zero. The Objective-C runtime writes the two with one STP and reads them with one LDP, with no lock, and
counts on a pair of 16 bytes being seen whole. Apple's processors promise it, as every one with FEAT_LSE2 (ARMv8.4) does; these cores are ARMv8.2 and
promise 8 bytes at a time. Two of the 161 crash reports kept are that, in programs with nothing in common: any program can meet it, seldom.

`scripts/fix-objc-cache.py` changes one word in each of the four searches of the 36 copies of `objc_msgSend` in iOS's cache (144 words): a name found beside
an address of zero goes the way of a name that is not there, which takes the runtime's lock. `cache_getImp` asked that already. It is written on
the phone as `fix-jcvt.py`'s words are, and can be undone; the kernel does not change. `tests/test_fix_objc_cache.py`: the search before and after,
instruction by instruction, with either half of the pair missing.

## Round 157: WebKit's JIT

Tested on the computer only. Build 151 had it and did not get past its first
minute: `handle_msr_trap` is declared `noreturn` in XNU, so the compiler threw
away the way back the patch had added, and each cache instruction was served and
then raised as undefined. backboardd ended three times and iOS restarted (boots
171 to 173). The patch takes the word away, and such a mistake now stops the
build in every file of XNU a patch touches (`tests/test_noreturn.py`): clang
does say it, but the kernel is compiled with `-w`.

**Why it did not work.** In boot 110, the last one with a JIT, 27 of 28 web
processes fell on an ordinary ARMv8.0 instruction, right in memory and fetched
as what was there before. After writing code iOS only invalidates the
instruction cache: Apple's cores see their own data cache from the instruction
side. These do not, so the data cache has to be cleaned first, and nothing in
iOS does it. The 28th fell on an authenticated branch to address 0, probably for
the same reason; that is not proven.

**What the kernel does** (`osfmk/arm64/b2l_jit.c`, patch 0106). No file of iOS
changes. With `SCTLR_EL1.UCI` clear on every processor, the cache instructions
of EL0 trap. For `ic ivau` the kernel:

1. in the JIT memory of an arm64e process, replaces ARMv8.3 instructions with
   what these cores have, by the rules of the offline precompiler;
2. cleans the data cache, waits, invalidates the instruction cache, waits.

iOS has one such loop. It is recognised by its instructions and served whole, up
to 256 KB at a time; any other code gets one line per trap. `dc cvau`, `cvac`,
`cvap` and `civac` of EL0, which the graphics tests use, are made as written.

Words are changed through the kernel's own mapping, with the page's object held
and one compare-and-swap each, and only in a mapping made with `MAP_JIT` whose
page belongs to nobody else. Elsewhere the code is made ready and not changed,
and what these cores lack traps as before.

**FJCVTZS in JIT code** becomes a branch to the 23 words of `fix-jcvt.py`. They
are in 1 MB which the kernel adds before WebKit's pool: readable and executable,
never writable from EL0. There is place for 10 752 conversions in a process, never
used twice, as a thread may still be in one. With no place left, or too far for
a branch, the instruction stays and the kernel makes it, as for numbers of 2^63
and more.

**Memory.** The pool is 512 MB of addresses; only pages with code in them cost
memory, and they count towards the process's limit as any other.

**Limits.** Code which nobody declares ready is not seen, as on any ARM. PACGA
and the authenticated loads the precompiler leaves stay with the kernel. Data
inside the pool equal to an ARMv8.3 instruction would be changed too; none is
known.

**Boot arguments.** `b2l_wk_jit=0`: WebKit without a JIT, as from round 114 to
156. `b2l_jit` adds 1 for the caches, 2 for the plain instructions, 4 for the
conversions; without it, 7. `b2l_jit=0`: the processors as they were, and no JIT
unless `b2l_wk_jit=1` asks for it.

**In the log.** `B2L JIT`, beside `B2L LIVE` and only when something changed.
"times old code" are instructions run again because a core had fetched old ones:
with this at work they should stay where they are.

`tests/test_webkit_jit.py`: the service whole on a made-up kernel whose cores
see only what was made ready, with the loop itself running; 41 versions broken on
purpose; the conversion's words against `fix-jcvt.py`; the two assembler routines.
