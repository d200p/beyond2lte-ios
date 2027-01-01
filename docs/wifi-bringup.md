# Exynos 9820 / BCM4375 Wi-Fi bring-up

Recovery enumerates a Broadcom endpoint at `0000:01:00.0`: vendor/device
`14e4:4475`, subsystem `14e4:4375`, PCI revision `05`. Its current kernel log
records a successful Gen1 link and a Broadcom chip ID of `0x4375`, then an
intentional power-off during DHD initialization. Cached sysfs PCI IDs alone do
not prove that the link remains up. This evidence establishes the transport
and device family, not functioning Wi-Fi under XNU.

## First XNU checkpoint

`b2l_wifi_diag=1` takes one snapshot before launchd of shared PMU, GPIO and
CMU registers. Missing, zero and unsupported values disable the probe before
mapping any register. The diagnostic profile does not select it. Lines have
the `B2L WIFI:` prefix and are retained in the existing persistent console.

This read-only mode completed on the phone in epoch 48, followed by launchd,
frame presentation and user-confirmed menu interaction. PHY isolation bypass
was zero; WLAN_REG_ON, PERST and CLKREQ were inputs with low sampled levels.
All six sampled gate words were `0x200000`, and all five QCH words were
`0x3f0002`. The preceding epoch ended during cache verification before reaching
this checkpoint. Allow at least five minutes before testing menu interaction
and returning to recovery; seeing an image alone is insufficient evidence.

The snapshot maps these four shared blocks with I/O memory attributes and
releases all mappings, including after a partial mapping failure. Mapping
lengths are 16 KiB and bases are aligned, accommodating the current 4 KiB
kernel and 16 KiB page granularity. Reads are aligned 32-bit accesses.

| Block | Base | Sampled offsets / purpose |
| --- | --- | --- |
| PMU | `0x15860000` | `0x71c`, channel-zero PHY isolation bypass bit 0 |
| PERIC0 GPIO | `0x10430000` | GPG0 CON/DAT `0x80/0x84`, WLAN_REG_ON pin 5 |
| FSYS1 GPIO | `0x13c40000` | GPF2 CON/DAT `0x20/0x24`, PERST pin 2 and CLKREQ pin 0 |
| CMU_FSYS1 | `0x13c00000` | PCIe gate words `0x2030..0x2044` and QCH words `0x3034..0x3044`, stride 4 |

Six gate words correspond to DBI, PHY SCL APB, master AXI, controller APB,
PCS APB and slave AXI. Five QCH words correspond to APB, DBI, master, PCS and
PHY. They are printed raw: automatic clock gating makes a single bit
insufficient to prove safe controller access. An all-ones PMU/GPIO register
stops decoding and releases mappings. Mapping success does not itself prove
that a register is readable; physical execution is still required.

No controller ELBI, PHY, PCS, DBI, configuration window or BAR is mapped or
read. Mode 1 writes no GPIO, clock, reset, isolation, ATU, interrupt, SysMMU or
PCI command register. No firmware is loaded and no network interface is
registered. A completed snapshot means only that this limited checkpoint ran.

## Temporary power-path checkpoint

`b2l_wifi_diag=2` first takes the same
snapshot, then accepts only the measured idle pin/isolation state and exact
clock words above. Any mismatch skips the active part without writes.

It preloads a low PERST data latch and makes that pin an output, preloads a
low WLAN_REG_ON latch and makes that pin an output, then raises WLAN_REG_ON.
After Samsung's 200 ms turn-on delay it briefly enables channel-zero PHY
isolation bypass and checks the shared-register readback. PERST stays low.
The chip is held in reset throughout the power pulse.

On success or a failed readback it attempts restoration of every owned bit:
PHY isolation, power/reset data, then the two pin function fields. Each
restoration is verified and retried at most three times. A failed restoration
is explicitly logged. Read-modify-write operations preserve all other bits;
an all-ones read is rejected before modification and as a readback result.
The complete active part normally takes about 201 ms and has no polling loop.

This mode changes only the two GPIO mux fields, their data bits and PMU PHY
isolation bit zero. It changes no clocks, regulators, PHY calibration or
controller state, reads no ELBI/DBI/config/BAR, and enables no link, DMA,
firmware or network service. Successful GPIO/register readback is not proof
that the chip booted firmware or established a PCIe link. This mode completed
on the phone in epoch 49: `power probe readback passed` and
`power probe restore verified`, followed by user-confirmed menu interaction.
The subsequent short epoch 50 contains only early boot; decode all retained
epochs to find the actual long test session.

## Controller status checkpoint

`b2l_wifi_diag=3` repeats the guarded
power probe and, only after successful power/reset/isolation readback and the
201 ms delay, reads six channel-zero ELBI registers. ELBI is mapped at
`0x13ed0000`, length 16 KiB, but remains unread if shared-state validation or
the power probe fails. Failure to map it stops before any register sampling.

| ELBI offset | Samsung driver name / purpose |
| --- | --- |
| `0x02c` | APP_LTSSM_ENABLE |
| `0x074` | ELBI_RDLH_LINKUP |
| `0x1d0` | SOFT_CORE_RESET |
| `0x288` | PCS global reset |
| `0x28c` | PHY PCS/PMA reset |
| `0x290` | MAC reset |

An all-ones value stops further controller reads. Power/isolation/pin
restoration runs after either success or a failed ELBI readback. This mode
writes no controller register and accesses no PHY, PCS, DBI, configuration
window, BAR or endpoint. No link training, IRQ, DMA, firmware or network
interface is enabled. Completion establishes only ELBI register accessibility
under the tested conditions. Mode 3 completed on the phone in epoch 51:
LTSSM enable was zero, link status `0xf15400`, and all four sampled reset
registers were one. The power restoration and interactive Home were verified.

## One Gen1 link attempt

`b2l_wifi_diag=4` follows the verified power and ELBI checkpoints. It accepts
only the observed inactive controller/reset
state and an unowned CLKREQ pad. It then uses the Exynos 9820 channel-zero
26 MHz PHY profile and DesignWare root-port link controls for one Gen1 x1
attempt. The first physical trial stopped during `phy-calibration`, before
root DBI setup or link training. PHY power-down, shared-state restoration and
interactive Home were verified. The diagnostic follow-up identified SYSREG
`0x13c11050`: baseline `0x1d02`, vendor write `0x1d0c`, readback `0x1d04`.
It also stopped before training, with verified restoration and interactive
Home. The stop line reports the number of link-status polls: zero means no
training status was sampled, so the initial `last_ELBI=0` is not a measured
link state.

Samsung's channel-zero calibration writes the same profile without verifying
its readback. The corrected trial preserves that write and accepts the exact
observed baseline/write/readback triple above as a board-specific exception.
Normal masked readback verification still applies otherwise; a different
baseline with the same discrepancy, any other missing bit or all-ones value
stops the probe. The exception is logged and does not apply to restoration
or any other register. That trial established a Gen1 x1 link on the phone,
followed by verified PHY shutdown, shared-state restoration and interactive
Home. The root DBI ID was `0xa598144d`; this is not the endpoint identity.
The physical meaning of bit 3 remains unconfirmed.

Additional I/O mappings, each 16 KiB, come from this board's device tree:

| Block | Base | Scope |
| --- | --- | --- |
| PHY | `0x13ef0000` | 48 common and 80 TRSV register words; power controls |
| PCS | `0x13ee0000` | Channel-zero reset, reference-clock and RX-idle controls |
| SYSREG_FSYS1 | `0x13c10000` | PCIe fields at `0x1044` and `0x1050` only |
| Root DBI | `0x13f00000` | Root link width/speed, auxiliary clock and PCI command controls |

The PHY data header records its pinned Samsung source hash. Independent
golden hashes in the host test check both arrays. Recovery's exposed kernel
configuration has no EXYNOS_OTP definition; this trial makes no OTP access.
CLKREQ uses the board's function 2 and pull-up 3, while the caller owns the
PERST output. Shared SYSREG and pin fields are restored with masked writes.
No CMU, ACPM DVFS or regulator setting is changed.

The sequence enables the PHY, pulses the documented resets, programs the
PHY/PCS profile, and configures the root port for one lane and target Gen1.
RX electrical-idle checking is bypassed while accessing DBI, as in Samsung's
accessor. Root bus mastering, SERR and parity responses are disabled; all
PCIe interrupts remain masked. PCI command/control writes put zero in W1C
status fields. Root vendor/device IDs are read for diagnostics, not rewritten;
an uninitialized zero root identity is allowed if control readback works.

Training has a 500 ms monotonic deadline and a second limit of 500 polls,
with 1 ms spacing. Preemption or an individual I/O access can extend observed
elapsed time. Only LTSSM states `0x0d..0x14` with negotiated speed 1 and width
1 count as success. There is one attempt, with no retry or panic on timeout.
No iATU/configuration window, endpoint BAR, SysMMU/DMA map or endpoint command
is touched; no firmware or network service is started.

On every path after initialization begins, the probe attempts to assert PERST,
disable LTSSM, mask interrupts, clear root bus mastering, request and check the
PHY power-down controls, and restore the shared pin/SYSREG and selected ELBI
fields. Then the caller restores isolation and WLAN power. Root DBI and PHY
configuration bytes are retained rather than restored to their S-Boot image;
the intended final condition is reset, isolated and powered down. Failed
quiescence is explicit and bounded, and does not suppress common restoration.
Look for all three results: `Gen1 link up`, `Gen1 quiesce verified`, and
`power probe restore verified`. Interactive Home alone does not prove a link.

## Read-only endpoint identity

`b2l_wifi_diag=5` repeats the verified
Gen1 sequence, then reads only CFG0 words at offsets `0x00`, `0x04`, `0x08`
and `0x2c` for bus 1/device 0/function 0. These contain vendor/device IDs,
command/status, PCI class/revision and subsystem IDs. This checkpoint completed
on the phone: `14e4:4475`, subsystem `14e4:4375`, PCI revision 5, class
`0x028000`, command zero, followed by verified CFG0/PHY/power cleanup and
interactive Home.

The live DT's configuration resource is `0x14ffe000`, length `0x2000`.
Samsung splits it into 4 KiB CFG0 and CFG1 halves and uses outbound viewport
1 for CFG0. Mode 5 maps a 16 KiB envelope at `0x14ffc000`, but accesses only
the four words at envelope offset `0x2000` plus the offsets above. It touches
neither the preceding memory aperture nor CFG1. Other modes do not map it.

After confirmed Gen1 x1 and RX-idle bypass, it verifies a type-1 root bridge
header and disabled root bus mastering, saves the viewport and root bus
numbers, selects outbound ATU1, and accepts only an inactive zero control
word. Unsupported/all-ones or occupied ATU state skips endpoint reads.
It temporarily sets primary/secondary/subordinate buses to 0/1/1, retaining
the latency byte, and programs only ATU1's CFG0 descriptor:

| Field | Value |
| --- | --- |
| CPU base / limit | `0x14ffe000` / `0x14ffefff` |
| PCI target | `0x01000000` (01:00.0) |
| Type / enable | `4` (CFG0) / `0x80000000` |

Descriptor words are written in full while disabled and read back exactly;
old all-ones address/limit contents are data rather than an RMW prerequisite.
All descriptor fields are checked before one enable write, followed by at
most five 9 ms enable checks. After a fixed 100 ms readiness interval, the
four reads share a 100 ms deadline, with no endpoint request retries. Before
each word, the probe checks the link, negotiated Gen1 x1, root command and
ATU enable. A single MMIO access can still fault or exceed the software
deadline; host tests do not prove hardware accessibility.

An invalid/unexpected vendor/device ID, enabled endpoint I/O/memory/master
command bits, invalid word or mismatched subsystem stops further reads.
Success requires `14e4:4475` and subsystem `14e4:4375`; the PCI revision is
logged separately and is not a backplane chip revision or firmware selection.
The probe writes no endpoint register, BAR or command, enables no interrupt,
programs no memory/inbound ATU region, and allocates no DMA map or firmware.

On exit it disables its owned ATU1 region with checked bounded retries and
restores root bus numbers and viewport. The disabled descriptor's programming
bytes are retained. Cleanup failure is explicit, contributes to the Gen1
quiescence failure result, and does not suppress the common PHY/power cleanup.
Require `endpoint identity verified`, `endpoint probe end: stage=complete
cleanup=verified`, `Gen1 quiesce verified` and `power probe restore verified`.

Boot 28 on the S10 (beyond1lte, 2026-11-12) verified mode 5: endpoint
`14e4:4475`, subsystem `14e4:4375`, PCI revision 5, class `0x28000`, with
`endpoint probe end: stage=complete cleanup=verified`, `Gen1 quiesce
verified` and `power probe restore verified`. The S10 then ran its own mode 6
(BAR0 sized and placed at `0x14000000` through outbound ATU2, window moved to
ChipCommon) on every boot up to build 61: chip ID `0x10054375`, BCM4375
revision 5, capabilities `0x58400009`, as on the S10+. On 2026-11-16 the
S10 branch took the S10+ branch's modes 6-10 below in its place (same SoC and
chip; the S10's unassigned BAR0 `0x4` is one of the two states they accept).

## Internal chip identity

`b2l_wifi_diag=6` follows the verified endpoint identity. It temporarily assigns
the first BAR0 aperture and Broadcom's
`PCI_BAR0_WIN` to read three chipcommon words: chip ID at `0x00`, capabilities
at `0x04` and the EROM pointer at `0xfc`. This completed on the phone:
chip ID `0x10054375` (BCM4375, revision 5, package 0, AI interconnect 1),
capabilities `0x58400009`, EROM pointer `0x18111000`, all cleanup verified and
interactive Home. The EROM pointer was not followed in this mode.
There are no chip register writes, RAM mappings, core resets, firmware loads,
interrupts or DMA clients in this checkpoint.

Recovery's cached BAR0 is a 64 KiB, non-prefetchable 64-bit aperture at
`0x14400000`; the separate 4 MiB RAM aperture is not used. Mode 6 maps a
16 KiB envelope at `0x14400000`, but programs outbound ATU0 for only the first
4 KiB, with CPU and PCI base `0x14400000` and limit `0x14400fff`. ATU0 must
initially have zero control. Other active or invalid ATU0 state skips the
probe. Mode 5 still programs no memory translation or endpoint register.

The probe saves endpoint command, BAR0 low/high and vendor window. It accepts
only I/O/memory/master command bits zero, high BAR0 zero, and low BAR0 either
`4` (unassigned 64-bit memory) or `0x14400004` (the measured recovery address).
It does not write a sizing pattern or access BAR2. With memory decoding still
off it programs/checks BAR0 and PCI configuration offset `0x80` to
`0x18000000`, the pinned Broadcom enumeration base. It then enables endpoint
memory decoding only, preserving other command bits and writing zero to
status W1C bits. Endpoint and root bus mastering remain disabled.

The three reads share a 100 ms deadline. Before each, the probe verifies
the memory route, CFG0 prerequisites, Gen1 x1, root command, endpoint command,
BAR0 and vendor window. A bad chip ID or all-ones word stops further reads.
Success requires chip ID `0x4375`; revision/package/interconnect fields are
decoded using Broadcom's `CID_*` masks. The EROM pointer is logged but never
followed. Neither the PCI revision nor the internal chip revision alone
selects the board's NVRAM variant.

Cleanup first disables endpoint memory decoding with checked bounded retries.
Only after that succeeds does it restore the saved window and BAR0 words.
It disables its owned ATU0 and returns viewport selection to CFG0, then mode 5
performs its normal CFG0/bus/viewport cleanup. If link prerequisites fail, no
further endpoint request is issued. Inaccessible or failed restoration is
explicit, contributes to the overall quiescence failure result, and still
permits PERST assertion and common PHY/power shutdown. Descriptor contents
remain programmed while disabled. A successful chip read and successful
cleanup are separate results.

## Bounded EROM capture

`b2l_wifi_diag=7` repeats the verified chipcommon reads and accepts only the
measured ID `0x10054375` and EROM pointer
`0x18111000`. With memory decoding off it switches `PCI_BAR0_WIN` to that
page, verifies it, and re-enables memory decoding only. It uses the same first
4 KiB BAR0 translation, with no additional CPU mapping or descriptor target.
This checkpoint completed on the phone: 133 contiguous words, exact completion
count and terminator, followed by all cleanup checks and interactive Home.
The full console had dropped records elsewhere; the EROM words themselves
were complete and passed host structural validation.

The raw capture has a 100 ms deadline and a limit of 896 aligned words, ending
before EROM control offset `0xe00`. Before every read it checks the memory
route, CFG0/link/root command, endpoint command, BAR0 and current window.
All-ones data or a failed guard stops the capture. The exact `0x0000000f`
terminator is recognized only at an entry boundary: untagged high address,
size and high-size extension words are consumed as data, even if they equal
the terminator. The capture never follows any address descriptor or reads
the EROM control registers.

Each line records the ROM offset and raw word. `EROM capture complete` means
that a terminator was captured within the bounds, not that the component
table has been validated. Host analysis must verify every offset/count and
decode the captured table before using core IDs, revisions or addresses.
Missing data, a deadline, a bound stop or malformed entries must not become
an invented core map. Normal BAR0/window/ATU/PHY/power cleanup still runs, and
its result is independent of capture completion. No core is reset, no chip
register is written, and no RAM, DMA or firmware is used.

Host decoding identified 20 components. Selected validated backplane targets:

| Component | Revision | Register base | First master wrapper |
| --- | --- | --- | --- |
| Chipcommon | 64 | `0x18000000` | `0x18100000` |
| ARM Cortex-R4 | 15 | `0x18002000` | `0x18102000` |
| PCIe2 | 64 | `0x18003000` | `0x18103000` |
| D11 MAC, instance 0 | 82 | `0x18001000` | `0x18101000` |
| D11 MAC, instance 1 | 82 | `0x18004000` | `0x18104000` |

These are chip backplane addresses, not host physical MMIO addresses. R4 slave
port 1 describes apertures at `0x0`/`0x150000` and `0x170000`/`0x190000`
(base/size). Aperture descriptors alone do not establish enabled RAM capacity.

The host-only decoder checks raw offsets/count, identity pairs, master-port
order, slave-port coverage, wrapper count/order/size, 64-bit extensions and
range overflow. It makes no device access:

```sh
rtk proxy python3 scripts/decode-b2l-erom.py /private/path/epoch-console.txt
```

## Read-only core state

`b2l_wifi_diag=8` repeats the capture and
requires 133 words plus eight exact measured CIA/CIB/register-base/wrapper
witnesses for the two fixed targets. This is an additional guard for the
already validated targets, not a replacement for the host table decoder.
Any changed witness/count skips all following component access. This checkpoint
completed on the phone with interactive Home and all cleanup checks verified.

The probe switches the existing BAR0 window, with memory decoding off during
each switch, to PCIe2 wrapper `0x18103000` and R4 wrapper `0x18102000`. It reads
only IOCTRL `0x408`, IOSTATUS `0x500` and RESETCTRL `0x800` in each. A 100 ms
deadline and the existing BAR/link/configuration guards apply to every word.
It never writes a wrapper register, resets a core or changes its clock.

Broadcom's `ai_iscoreup` requires IOCTRL CLOCK_EN set and FGC clear (low two
bits equal 1), with RESETCTRL bit zero clear. Only when R4 satisfies those
checks does the probe select R4 register page `0x18002000` and read capabilities
at `0x04`. Otherwise it logs a skipped capability read. CPUHALT is reported
from IOCTRL bit 5 and is never modified. A successful state snapshot does not
mean the core is ready for firmware or that RAM banks have been sized.
All existing BAR/window/ATU/PHY/power cleanup still runs on success or error.

The measured PCIe2 wrapper has IOCTRL `0x1`, IOSTATUS `0x0`, RESETCTRL `0x0`.
R4 has IOCTRL `0x21`, IOSTATUS `0x0`, RESETCTRL `0x0`: its clock is enabled,
reset is released, and CPUHALT is set. R4 capabilities read `0x351585`.
The low two nibbles declare 5 TCM-A and 8 TCM-B banks, sized in the following
checkpoint. Bank count alone does not establish memory capacity or power state.

## TCM bank inventory

`b2l_wifi_diag=9` repeats all preceding
checks and additionally requires the exact measured capabilities `0x351585`
and an active R4 with CPUHALT set. It never forces that state. Changed EROM,
capabilities, clock/reset or CPUHALT prerequisites skip all selector access.
This checkpoint completed on the phone: all 13 bank records, verified selector
restoration, all parent cleanup checks and user-confirmed interactive Home.
The retained trial log reaches 238 seconds; a five-minute stability interval
was not established by this capture.

Following Broadcom's `si_tcm_size`, the inventory selects each of the 13 banks
through R4 BANKIDX `0x40` and reads BANKINFO `0x44`. The original selector must
be within those 13 banks. Each write is guarded and read back; every access
uses the existing link/BAR/window guards and a 100 ms inventory deadline.
Size is `(BANKINFO[6:0] + 1)` times 1 KiB when bit 9 is set, otherwise 8 KiB.
The result measures the capacity reported by BANKINFO, not bank power state.

BANKIDX is the only chip register written. The probe saves its original value
before modification and restores it on success or failure, with at most three
attempts within a separate 100 ms cleanup budget. If access disappears it
reports failed restoration and still attempts normal parent power cleanup.
It never writes BANKPDA, core clocks/resets, RAM, firmware, DMA or IRQ registers.
All existing BAR/window/ATU/PHY/power cleanup remains active.

The original selector was zero. Banks 0 through 3 and 5 through 12 each report
128 KiB; bank 4 reports 64 KiB. Total reported capacity is **1,638,400 bytes**
(`0x190000`), matching the original Android DHD report at base `0x170000`.
This establishes reported capacity, without testing RAM contents or power state.

## Firmware copy with R4 halted

The userspace loader now selects `b2l_wifi_diag=10`. A private BOOT attachment
provides the original 1,297,036-byte `bcmdhd_sta.bin_b1`. Public CI artifacts
contain no firmware. The loader copies the optional attachment into its owned
arena before the device tree and boot arguments; `top_of_kernel_data` keeps it
out of the free-page allocator. `/chosen/b2l,wifi-firmware` describes that range.
The [BOOT packaging contract](packaging.md) defines the explicit descriptor.

XNU requires the exact length, page-aligned range wholly inside reserved boot
data and pinned SHA-256 before it maps any Wi-Fi registers. It repeats mode 9
and requires every measured BANKINFO word, the exact `0x190000` total, verified
selector restoration, and the preceding EROM/core prerequisites. The physical
outcome of this firmware-copy checkpoint is pending.

The copy uses only the existing first 4 KiB BAR0 route and switches its window
over `[0x170000, 0x2aca8c)`. Before each page it checks R4 CLOCK_EN, FGC, RESET
and CPUHALT through the measured wrapper. A single five-second deadline covers
the transfer. Each bounded 64-byte burst has link/configuration/BAR/window
guards before writes and before readback; every written word must compare
equal to the authenticated source. It checks R4 halt again after the final
readback. A guard, deadline or comparison failure stops further RAM writes.

No CPUHALT release, core reset, reset vector at address zero, NVRAM, RAM-size
token, DMA or IRQ setup is performed. The copied RAM is volatile and is not
restored to its old contents; all normal BAR/window/ATU/PHY/power cleanup still
runs. Copy/readback completion and cleanup are separate results. This step
does not execute firmware or provide networking.

## S10 (beyond1lte): firmware and attachment

The S10's own vendor partition (G973FXXUHHXJ1, read from TWRP with
`mount -o ro,noload`, nothing written) holds the same station firmware the
S10+ branch pins: `bcmdhd_sta.bin_b1`, 1,297,036 bytes, SHA-256
`1676f46c...3c54ad`, so mode 10 needs no S10 variant. The files and the
phone's Wi-Fi address stay in a private folder outside the repository.

`scripts/attach-wifi-firmware.py` turns a CI BOOT image into a private one:
it writes `B2LWIFI1`, the six address octets and the `B2LFW001` descriptor
at trailer + 288, appends the firmware after the Mach-O and checks the
result with `package-boot.py`'s verifier (build 61's image grew from
27,985,800 to 29,282,836 bytes, inside the 32 MiB flash image). The S10's
loader now selects `b2l_wifi_diag=10`; a CI image without the attachment
skips all Wi-Fi MMIO.

NVRAM is not chosen yet. The S10 has two B1 candidates, Semco
`nvram.txt_CS01_semco_b1` (the S10+'s pick) and Murata
`nvram.txt_1rh_es43_b1`; the recovery driver reads the module from the
chip's OTP only when the interface comes up, and its boot log says
"Couldn't find the nvram tag". Firmware execution (the next checkpoint)
needs that answer.

Mode 10 on the S10 (boot 68, build 67): the whole image went to TCM at
`0x170000` and read back verified with the R4 halted, and every cleanup step
verified.

## S10: firmware boot (mode 11)

The S10's loader now selects `b2l_wifi_diag=11`, which boots the copied
firmware the way the Samsung kernel's `bcmdhd_101_16` does (LineageOS
`android_kernel_samsung_exynos9820` at `a412cfaf`: `dhd_pcie.c`
`dhdpcie_bus_write_vars`, `dhdpcie_wrt_rnd`, `dhdpcie_bus_download_state`,
`dhdpcie_readshared`, `dhdpcie_readconsole`; `aiutils.c` `_ai_core_reset`;
`bcmpcie.h` `pciedev_shared_t`; `hnd_cons.h`). The 4375 is not a
multi-backplane chip (`siutils.h` `MULTIBP_CAP`), so no power requests are
needed, and the R4 has one master wrapper (`0x18102000`), so its slave
wrapper (`0x18109000`, EROM `+0x6c`) is not a second reset target (`ai_scan`
fills `wrapba2` from slave wrappers only for cores without master wrappers).

The NVRAM travels in the private attachment after the firmware (`B2LFW002`,
[packaging](packaging.md)); XNU checks its layout and logs its entry count,
`boardtype` and `boardrev`. Because a wedged link could cost the rest of the
boot's results, mode 11 starts a kernel thread that sleeps 360 s, after the
Metal test window, and then runs modes 1 to 10 unchanged. After the verified
download:

1. the NVRAM at `0x300000 - 4 - size`, the token
   `(~(size/4) << 16) | (size/4)` at `0x2ffffc`, the seed record
   `{0xfeedc0de, 128}` 8 bytes below the NVRAM and 128 random bytes below
   that, every word read back, with the R4 checked halted first;
2. backplane address 0: all ones means a secured vector and stops; otherwise
   the image's first word is written there and read back;
3. a 6 s pause, so these lines reach the disk before anything runs;
4. `_ai_core_reset(0, 0)` on `0x18102000`: resetstatus (`+0x804`) idle, reset
   asserted, ioctrl `FGC|CLOCK_EN`, reset released, ioctrl `CLOCK_EN`;
5. up to 100 polls 20 ms apart of `0x2ffffc` until it holds neither the token
   nor zero: the address of `pciedev_shared_t`;
6. one second for the start-up messages, then only reads: the first eight
   shared words (flags, trap, assert expression/file/line, console, msgtrace,
   firmware ID), up to 4 KiB of console text before its write index, one log
   line per firmware line, the assert strings, and the 20 trap words;
7. `_ai_core_reset(CPUHALT, CPUHALT)` and the halted check, then the usual
   cleanup and power-off.

Bus mastering stays off on both sides, so the firmware cannot DMA; no ring,
mailbox, doorbell or IRQ is set up and nothing is sent to it. Any failure
before step 4 leaves the R4 halted; after it, the halt always runs on its own
100 ms budget, and a failed halt is reported as a cleanup failure before the
power-off. `tests/test_wifi_gen1.py` runs the sequence against a model R4 that
publishes a shared area, a console and a trap record, and against a firmware
that never answers, a lost vector write, a secured vector and a stuck
resetstatus.

The first S10 image with mode 11 attaches `nvram.txt_CS01_semco_b1`. The
console's first lines should name the firmware and may show whether that
board file suits this module.

Result (boot 70, build 68): the NVRAM checked (324 entries, `boardtype`
0x088f, `boardrev` 0x1300), the token `0xf6ca0935`, seed and vector read back
(address 0 held `0xb83ef000`), and 16 polls (about 0.3 s) after the release
the shared area appeared at `0x24f8bc`: flags `0x30040007` (shared version
7), no trap or assert, console at `0x2d53a4`, firmware ID `0x1b4772fd`. The
console's 19 lines:
`RTE (SDIO-PCIE-MSGBUF) 18.41.117 (B1 Network/rsdb) on BCM4375 r5 @
37.4/160.0/400.0MHz`, the PCIe message-buffer driver, both radios attached
(wl0 5 GHz, wl1 2.4 GHz), TCAM and reclaim, and `ThreadX v5.6 initialized`;
no complaint about the NVRAM. The R4 halted again and every cleanup step
verified. Next is the host side of the message-buffer protocol (rings, DMA,
interrupts), which this checkpoint never set up.

## Recovery evidence

With one rooted beyond2lte in TWRP, collect cached PCI IDs, resources, driver
bindings, platform status and the exported WLAN_REG_ON GPIO:

```sh
rtk proxy python3 scripts/probe-b2l-wifi.py --output /existing/private/parent/new-capture
```

Use `--serial` to select a particular recovery if multiple devices are
connected. Output directories are exclusive and mode 0700; files are 0600.
The collector does not mount filesystems, read MAC addresses or saved networks,
read live PCI configuration space, change GPIOs, or invoke `pcie_sysfs` tests.
An absent PCI endpoint may mean the link is off. Recovery's `devmem` executable
cannot provide a baseline here because this recovery has no `/dev/mem`; no
device node was created to bypass that limitation.

Original Wi-Fi station firmware, CLM and nine candidate NVRAM files have been
extracted privately from the verified original vendor backup. They are not
repository or CI inputs. The live original recovery driver resolved the module
through its OTP board-information path and selected `bcmdhd_sta.bin_b1` with
`nvram.txt_CS01_semco_b1`.

Using temporary copies of those exact verified files in recovery, the original
Linux driver successfully opened its interface, completed the ARM shared-memory
handshake and loaded CLM. Firmware reported version `18.41.117`, build date
2022-07-19, FWID `01-1b4772fd`. No scan, AP association or DHCP was requested.
This validates the firmware pairing under Linux. Firmware execution, transport
and networking under XNU remain unimplemented.

## Following checkpoints

1. Validate bounded XNU firmware staging/download and full readback with
   R4 held halted, preserving the validated TCM-inventory BOOT as rollback.
2. Bring up firmware execution and the shared command/ring protocol with an
   appropriate DMA/SysMMU and interrupt design.
3. Establish scanning, authentication, packet transport and DHCP, then adapt
   the HakiOS network and Apple80211 interfaces to this iOS release.

Linux can initialize this hardware, but its driver is not a loadable XNU
driver. The S20 Ultra reference uses Exynos 990; its MMIO/HVC/PHY/DMA settings
cannot be copied to Exynos 9820. HakiOS's chip driver is Qualcomm/ath11k;
only its network and iOS integration are candidates for reuse here.

## Validation

`rtk proxy python3 tests/test_wifi_diagnostics.py` runs the actual diagnostic
control flow under ASan/UBSan, with an MMIO allowlist, unsupported boot modes,
mapping failures at every position, reverse cleanup, pin decoding, an invalid
register and unchanged simulated memory in mode 1. Mode 2 tests preserve
unrelated pin/PMU bits, drop every write in turn, reject all-ones readback,
exercise unexpected baseline states and bound persistent restoration failure.
Mode 3 additionally checks the exact ELBI read allowlist and requires asserted
reset, power/bypass readback and the delay before every controller read. It
tests all-ones controller words, rejected power/clock state and failed mapping
with cleanup, and permits no controller writes. Recovery tests exercise wrong-device
and ambiguous-device rejection, PCI parsing, private output and no overwrite.
These host checks cannot prove hardware register accessibility or Wi-Fi support.

`rtk proxy python3 tests/test_wifi_gen1.py` runs the actual mode-4 control flow
with strict MMIO, power/reset and DBI RX-idle prerequisites. It checks the
source PHY table hashes, Gen1 success, timeout, preemption/deadline behavior,
unexpected speed, invalid DBI data, inactive-state rejection, every mapping
failure and a dropped write at every position. Permanent LTSSM/PHY cleanup
failures remain explicit while common power restoration is still attempted.
The measured SYSREG readback is replayed with the exact vendor write, including
dropped writes throughout that path and rejection of a different baseline,
another missing bit and invalid readback.
The mode-4 backend rejects bus-master/IRQ enabling, W1C status acknowledgement,
CMU writes, and all ATU/endpoint/config/BAR access. Mode 5 additionally verifies
the exact ATU1 CFG0 mapping and four ordered reads, checks readiness and the
deadline, and exercises all ten mapping failures and every dropped write.
It rejects wrong/all-ones identities, endpoint mastering, link loss, root
command/speed changes, a non-bridge header, occupied/unsupported ATU state and
failed enable. Permanent ATU-disable failure remains explicit while common
power restoration still runs. Prior viewport selection and root bus numbers
are restored, including a previously selected inbound viewport. No endpoint
writes, memory/inbound region programming or BAR access is permitted.

Mode 6 tests the exact first-page memory translation, three ordered chip reads,
64-bit BAR0/window setup, W1C-safe memory-only command and restoration. It
exercises all eleven mapping failures, every dropped write, wrong/all-ones
chip words, deadline expiry, unexpected BAR/window state, occupied ATU0 and
failed enable. Permanent command/window/ATU0 cleanup failures and link loss
remain explicit while common power restoration still runs. The backend rejects
endpoint bus mastering, BAR2/RAM access and every chip-register write.

Mode 7 tests the measured EROM window, ordered ROM offsets below `0xe00`,
the 896-word and deadline bounds, and terminators inside 64-bit address/size
extension data. It covers invalid data, changed chip/pointer prerequisites,
loss of link, missing/final-bound terminators, every dropped write in the new
path, and failed final window/command cleanup with common power restoration.

`rtk proxy python3 tests/test_wifi_erom.py` independently tests host decoding
with synthetic 32/64-bit descriptors, extension words equal to terminators,
duplicate core instances, zero-based memory, malformed/missing captures,
port/wrapper mismatches and overflowing ranges.

Mode 8 additionally tests all eight target witnesses and the exact count,
fixed wrapper read scope, gated/forced-clock/reset R4 capability rejection,
invalid state/capability words, deadline/link loss, every dropped write in the
new path, and failed final cleanup. The backend permits no component writes.

Mode 9 permits only BANKIDX writes on the measured halted R4. Tests cover
all 13 banks, both size-unit encodings, changed capability/EROM witnesses,
running/gated/reset R4, invalid original selector/BANKINFO, deadlines before
and after a selector write, link loss, every lost write, and failed selector
restoration with bounded retries and continued parent power restoration.

Mode 10 tests a complete synthetic image in a backplane RAM model, exact
address bounds, halt checks per page, altered raw bank profile, staging bounds
and authentication failures, lost data/window writes at boundary positions,
readback corruption, clock/reset/halt changes, deadline/link loss, and failed
final cleanup. SHA authentication is mocked in the MMIO fixture; the actual
SHA primitive has separate known-answer cache tests. No vendor image is in CI.
The real EFI BOOT reader also runs against synthetic devices to check explicit
attachment presence, partition bounds, read/allocation failures and cleanup.

## Source references

Samsung/LineageOS is pinned to
`a412cfaf86b980ce35cae96a35f678c8ea551575`:

- [beyond2lte configuration](https://github.com/LineageOS/android_kernel_samsung_exynos9820/blob/a412cfaf86b980ce35cae96a35f678c8ea551575/arch/arm64/configs/exynos9820-beyond2lte_defconfig)
- [PCIe host driver and sequencing](https://github.com/LineageOS/android_kernel_samsung_exynos9820/blob/a412cfaf86b980ce35cae96a35f678c8ea551575/drivers/pci/dwc/pcie-exynos-host-v0.c)
- [PCIe register offsets](https://github.com/LineageOS/android_kernel_samsung_exynos9820/blob/a412cfaf86b980ce35cae96a35f678c8ea551575/drivers/pci/dwc/pcie-exynos-host-v0.h)
- [Exynos 9820 PHY calibration](https://github.com/LineageOS/android_kernel_samsung_exynos9820/blob/a412cfaf86b980ce35cae96a35f678c8ea551575/drivers/pci/dwc/pci-exynos9820_cal.c)
- [DesignWare root-port link setup](https://github.com/LineageOS/android_kernel_samsung_exynos9820/blob/a412cfaf86b980ce35cae96a35f678c8ea551575/drivers/pci/dwc/pcie-designware.c)
- [DesignWare root configuration semantics](https://github.com/LineageOS/android_kernel_samsung_exynos9820/blob/a412cfaf86b980ce35cae96a35f678c8ea551575/drivers/pci/dwc/pcie-designware-host.c)
- [GPIO bank offsets](https://github.com/LineageOS/android_kernel_samsung_exynos9820/blob/a412cfaf86b980ce35cae96a35f678c8ea551575/drivers/pinctrl/samsung/pinctrl-exynos-arm64.c)
- [Broadcom BAR0 window definitions](https://github.com/LineageOS/android_kernel_samsung_exynos9820/blob/a412cfaf86b980ce35cae96a35f678c8ea551575/drivers/net/wireless/broadcom/bcmdhd_101_16/include/pcicfg.h)
- [Broadcom enumeration base](https://github.com/LineageOS/android_kernel_samsung_exynos9820/blob/a412cfaf86b980ce35cae96a35f678c8ea551575/drivers/net/wireless/broadcom/bcmdhd_101_16/include/hndsoc.h)
- [Chipcommon layout and identity masks](https://github.com/LineageOS/android_kernel_samsung_exynos9820/blob/a412cfaf86b980ce35cae96a35f678c8ea551575/drivers/net/wireless/broadcom/bcmdhd_101_16/include/sbchipc.h)
- [Broadcom chip attachment and identity decoding](https://github.com/LineageOS/android_kernel_samsung_exynos9820/blob/a412cfaf86b980ce35cae96a35f678c8ea551575/drivers/net/wireless/broadcom/bcmdhd_101_16/siutils.c)
- [Broadcom PCIe chip-ID reader](https://github.com/LineageOS/android_kernel_samsung_exynos9820/blob/a412cfaf86b980ce35cae96a35f678c8ea551575/drivers/net/wireless/broadcom/bcmdhd_101_16/dhd_pcie.c)
- [AI EROM format and control-register boundary](https://github.com/LineageOS/android_kernel_samsung_exynos9820/blob/a412cfaf86b980ce35cae96a35f678c8ea551575/drivers/net/wireless/broadcom/bcmdhd_101_16/include/aidmp.h)
- [Broadcom AI EROM scan](https://github.com/LineageOS/android_kernel_samsung_exynos9820/blob/a412cfaf86b980ce35cae96a35f678c8ea551575/drivers/net/wireless/broadcom/bcmdhd_101_16/aiutils.c)
- [ARM R4 register layout](https://github.com/LineageOS/android_kernel_samsung_exynos9820/blob/a412cfaf86b980ce35cae96a35f678c8ea551575/drivers/net/wireless/broadcom/bcmdhd_101_16/include/sbhndarm.h)
- [TCM bank inventory algorithm](https://github.com/LineageOS/android_kernel_samsung_exynos9820/blob/a412cfaf86b980ce35cae96a35f678c8ea551575/drivers/net/wireless/broadcom/bcmdhd_101_16/siutils.c)
- [R4 bank fields and offsets](https://github.com/LineageOS/android_kernel_samsung_exynos9820/blob/a412cfaf86b980ce35cae96a35f678c8ea551575/drivers/net/wireless/broadcom/bcmdhd_101_16/include/siutils.h)
- [Module OTP parsing and firmware/NVRAM naming](https://github.com/LineageOS/android_kernel_samsung_exynos9820/blob/a412cfaf86b980ce35cae96a35f678c8ea551575/drivers/net/wireless/broadcom/bcmdhd_101_16/dhd_custom_cis.c)
- [Clock register bases, offsets and fields](https://github.com/LineageOS/android_kernel_samsung_exynos9820/blob/a412cfaf86b980ce35cae96a35f678c8ea551575/drivers/soc/samsung/cal-if/exynos9820/cmucal-sfr.c)
- [WLAN power and PCIe channel setup](https://github.com/LineageOS/android_kernel_samsung_exynos9820/blob/a412cfaf86b980ce35cae96a35f678c8ea551575/drivers/net/wireless/broadcom/bcmdhd_101_16/dhd_custom_exynos.c)

Reusable integration references:

- [HakiOS XNU packet interface](https://github.com/oosexgang/hakios-xnu-kernel/blob/63fc2b4633bac3af8e57dadab9f5a8d4cb940438/drivers/net/hakios.net.c)
- [HakiOS Wi-Fi service](https://github.com/oosexgang/hakios-xnu-kernel/blob/63fc2b4633bac3af8e57dadab9f5a8d4cb940438/drivers/wifi/hakios.wlan.cpp)
- [BCM4375 on Exynos 990 bring-up report](https://github.com/Bentlybro/z3s-mainline-linux/blob/main/docs/WIFI_BRINGUP.md)

## S10: the firmware's host-side layout (mode 12)

`b2l_wifi_diag=12` repeats mode 11 and, once the shared area is up, reads
(nothing is written) what Linux DHD reads in `dhdpcie_readshared` before it
sets up a ring: all 32 words of `pciedev_shared_t` with its flags decoded
(boot 70: `0x30040007` = IPC revision 7, `d2h_sync_xorcsum`, `hostrdy`,
`no_oob_dw`; no `dma_index`, so the ring indices live in dongle memory and
need no host DMA), the mailbox data words, `ring_info_t` (ring memory, the
four index arrays, the flow-ring and completion-ring counts), the five
common rings' `ring_mem_t` (id, type, item count and size, base) and their
read/write indices. Then the firmware runs 2 s more on its own, and the
console is read again from where the first read stopped.

The next step after this one is the host side itself: rings in host
memory, bus mastering and the doorbells (mode 13, below; interrupts stay
off there too).

Result (boot 72, build 70): flags `0x30040007` (IPC revision 7,
`d2h_sync_xorcsum`, `hostrdy`, `no_oob_dw`; indices in dongle memory),
225 lfrags, 511 host rx buffers, mailbox data at `0x2f400c`/`0x2f4010`,
`ring_info` at `0x2f3b40` (ring memory `0x2f3b8c`, index arrays
`0x2f3e8c`/`0x2f3f38`/`0x2f3fe4`/`0x2f3ff8`, 40 flow rings, 43 submission
and 5 completion rings), `flags2` `0x40801001`. All five common
`ring_mem_t` are zero and every index is 0: the firmware leaves the rings
to the host and waits; it printed nothing more in the 2 s after.

What the host side (mode 13) has to respect, from Samsung's own device tree
(`pcie0@13ED0000`) and `pcie-exynos-host-v0.c` (LineageOS
`android_kernel_samsung_exynos9820` at `a412cfaf`): `use-sysmmu = "false"`
(the chip's DMA addresses are physical; SysMMU `0x13070000` is left in
bypass), `use-cache-coherency = "false"` (rings and buffers uncached, or
cleaned/invalidated around each use), `use-msi = "false"` (the legacy
interrupt, SPI 0xfd, or polling); `use-ia` only drives a PHY CDR-reset
sequencer. Bus mastering is still off on both sides, so until mode 13 the
chip cannot reach host memory at all. (Round 171: the tree on the phone itself,
read in its recovery, says `true` for the SysMMU and for cache coherency. Stock
has both on; here the SysMMU stays in bypass and the CPU cleans the buffers,
which is right either way, only slower.)

Boot 73 (build 71) ran mode 12 again with the same result. The shared area
was at `0x24f8bc` again, while the console (`0x2e9768`) and `ring_info`
(`0x2e0dd4`, ring memory `0x2e0e20`) were elsewhere than in boot 72: the
firmware lays out its heap from the host's random seed. Mode 13 therefore
reads every address from the shared area of that boot.

## S10: the host side of the rings (mode 13)

`b2l_wifi_diag=13` repeats mode 12 and then does the host half of DHD's
start for this firmware, in the order `dhd_prot_init` and
`dhd_bus_hostready` use (`dhd_msgbuf.c`, `dhd_pcie.c`, `bcmmsgbuf.h`,
`bcmpcie.h`, `pcie_core.h` in `bcmdhd_101_16` at `a412cfaf`). It goes ahead
only for flags with IPC revision 7, `hostrdy` and `d2h_sync_xorcsum`, and
without `dma_index`, `2byte_indices`, `idma`, `ifrm` or `dar`; otherwise it
logs the flags and stops.

1. Host memory: 96 KiB from `kmem_alloc_contig`, below 4 GiB, zeroed,
   `KMA_PERMANENT` (never freed, so a late DMA can only land in it). It is
   used only if every page is physically contiguous and the extent lies in
   owned RAM (`b2l_ram_contains_range`), as for `b2l_ufs_transport.c`. The
   device tree says no cache coherency, so the CPU cleans the extent before
   any doorbell and cleans and invalidates it before reading what the chip
   wrote.
2. The five common rings at their IPC 7 sizes: control submission 64×40,
   rx post 512×32, control completion 64×24, tx completion 1024×24, rx
   completion 512×40. For each, `ring_mem_t` max items, item size and base
   are written in dongle RAM and read back, and every read/write index is
   set to 0 (4-byte indices in dongle memory).
3. The D2H scratch buffer (address, then length 8) and `host_cap` =
   `0x801407`: version 7, `HOSTCAP_H2D_ENABLE_HOSTRDY`,
   `HOSTCAP_DS_NO_OOB_DW` and `HOSTCAP_UR_FW_NO_TRAP`. It leaves out
   `EXTENDED_TRAP_DATA`, which would need a trap buffer.
4. Bus mastering, root port first (the bridge forwards upstream requests),
   then the endpoint. Memory decoding stays on and the status bits are
   written as zero. The guards of every later access expect it on, so it
   cannot be lost silently. If only the root port takes it, it is switched
   off again at once.
5. Hostready: `0x12345678` to DB1 (`PCIH2D_DB1`, PCIe2 core `0x18003000` +
   `0x144`). The firmware does not set `PCIE_SHARED_DAR`, so DHD uses these
   registers and not the DAR copies. Then 200 ms, the state and the console.
6. Two ioctl-response buffers (8 KiB) and four event buffers (2 KiB) posted
   on the control submission ring the way `dhd_prot_rxbufpost_ctrl` does:
   message type `0x0b`/`0x0d`, epoch from sequence number 254 modulo 253, a
   request id, length and address. Then write index 6 and DB0 (`+0x140`)
   with `0xff000006` (`DHD_WRPTR_UPDATE_H2D_DB_MAGIC`).
7. For 2 s, every 200 ms, the step logs what changed: the firmware's read
   index of the control submissions, the completion write indices,
   `PCIMailBoxInt` (`+0xc30` for core rev 64) and the D2H mailbox data.
   Then it logs every completion with its xorcsum check (all words XOR to
   zero), the scratch words and any buffer the chip wrote, and reads the
   console once more.

No ioctl is sent and no interrupt is unmasked. When the R4 is halted again,
bus mastering goes off on the endpoint and then on the root port, before
the usual power-off. A read index of 6 means the chip read the phone's
memory, and a completion means it wrote there.

`tests/test_wifi_gen1.py` models phone memory as the CPU sees it and as the
chip sees it, with only the cache calls copying between the two. Its
firmware checks everything above at each doorbell, takes the buffers and
writes one completion with a valid xorcsum plus an event. The faults cover
no memory, a page hole, memory outside owned RAM, no `hostrdy` flag, a
firmware that never takes the buffers, and an endpoint that will not
master.

Result (boot 74, build 72): mode 13 worked as written. Host memory was at
pa `0x84740000`, and the rings, indices, scratch and `host_cap` were
written and read back. Bus mastering came on, and the hostready doorbell
was rung (nothing changed in 200 ms). Then the six buffers were posted and
DB0 rung, and within 200 ms the firmware's read index of the control
submissions was 6 of 6: the chip read them from phone memory. It wrote no
completion, no mailbox status and no scratch, which is expected with
nothing asked. Its console printed nothing new. Bus mastering went off
again, and every cleanup was verified.

## S10: one ioctl (mode 14)

`b2l_wifi_diag=14` repeats mode 13. Once the firmware has taken the six
buffers, it sends one ioctl the way `dhd_fillup_ioct_reqst` does:
`MSG_TYPE_IOCTLPTR_REQ` (`0x09`) for `WLC_GET_MAGIC` (command 0), request id
`DHD_IOCTL_REQ_PKTID` (`0xfffe`), transaction id 1, 4 bytes in and 4 out,
with its input in phone memory. Then write index 7, DB0 `0xff000007` and
2 s of polling. The firmware should answer on the control completion ring
with `MSG_TYPE_IOCTLPTR_REQ_ACK` (`0x0a`), then `MSG_TYPE_IOCTL_CMPLT`
(`0x0c`, response length 4, transaction id 1), and write `0x14e46c77`
(`WLC_IOCTL_MAGIC`) in the first ioctl-response buffer. That would be the
chip writing phone memory, the second half of the message-buffer path.
Every completion is logged with its xorcsum check. The test's firmware
checks the request at the doorbell and answers as above. Its faults are
buffers never taken (no ioctl is sent) and an ioctl never answered.

Result (boot 75, build 73): mode 14 worked. The firmware took the ioctl
(read index 7 of 7) and wrote two control completions with valid xorcsums:
`MSG_TYPE_IOCTLPTR_REQ_ACK` (request `0xfffe`, status 0) and
`MSG_TYPE_IOCTL_CMPLT` (request id 2, so the second posted buffer; status
0, response length 4, transaction 1). It also wrote `0x14e46c77`, the WLC
magic, in that buffer. Both items carry the D2H phase bit (`flags 0x80`),
and `PCIMailBoxInt` read `0x1`. The message-buffer path now works both
ways: the chip reads requests from phone memory and writes answers there.

## S10: the first iovars (mode 15)

`b2l_wifi_diag=15` repeats mode 14 and, if the ioctl was answered, asks
what `dhd_sync_with_dongle` asks first. One request goes at a time, as DHD
sends them:

1. It gives the control completion read index back
   (`dhd_prot_upd_read_idx`) and posts two more 8 KiB ioctl-response
   buffers (request ids 7 and 8).
2. It sends `WLC_GET_VAR` (262) for `"ver"` (256 bytes in and out, the name
   as the input) and logs the version string from the completion's buffer.
3. Only if that one was answered, it sends `WLC_GET_VAR` for
   `"cur_etheraddr"` (32 bytes). The address is not logged. It is compared
   with the NVRAM's `macaddr=` and only the verdict (matches or differs) is
   written. For the same reason the buffer dump stops at the first six
   buffers.

The test's firmware checks both requests and answers each with an ack, a
completion and the value. Its faults are the ioctl never answered (no
iovar is sent) and `"ver"` never answered (`"cur_etheraddr"` is not sent).
The test also checks that the MAC never reaches the log.

Result (boot 76, build 74): mode 15 worked. With the completion read index
given back (2) and two more buffers posted, `"ver"` came back with status 0
and 256 bytes: `wl0: Jul 19 2022 10:52:21 version 18.41.117 (B1
Network/rsdb) FWID 01-1b4772fd`. `"cur_etheraddr"` came back with status 0
and 32 bytes, and the address differs from the NVRAM's `macaddr`; neither
address was logged. Each answer used the buffer whose request id the
completion names (2 for the magic, then 8 and 7).

## S10: the attachment's MAC (mode 16)

`b2l_wifi_diag=16` repeats mode 15. If the chip's `cur_etheraddr` is not
the address in the private attachment (`/chosen` `mac-address-wifi0`, which
the loader publishes), it does what Samsung's DHD does with its own copy.
It gives back the completion read index, posts two more 4 KiB
ioctl-response buffers, sends `WLC_SET_VAR` (263) `"cur_etheraddr"` with the
attachment's six bytes after the name (20 bytes), and reads
`"cur_etheraddr"` back. Only verdicts are logged: set (status), and read
back (now the attachment's, or still not). The iovar code is now one
generic `WLC_GET_VAR`/`WLC_SET_VAR` sender. The tests cover the set and its
read-back, a set never answered, a chip that keeps its own address, no
`/chosen` address, an address already right, and no address ever in the log.

Result (boot 77, build 75): mode 16 had nothing to do. The chip's
`cur_etheraddr` already was the attachment's address (so the chip has the
right MAC, and what differs is the NVRAM's default `macaddr`), and no set
was sent.

## S10: the radio up (mode 17)

`b2l_wifi_diag=17` repeats mode 16 and then does what `dhd_preinit_ioctls`
ends with:

1. It posts two more 2 KiB ioctl-response buffers (request ids 11 and 12;
   ids 1 and 2 are not posted again, because the firmware may still hold
   one of them).
2. It sends `WLC_UP` (ioctl 2, a zero int, the plain ioctl form without an
   iovar name) and then `WLC_GET_VAR "isup"`.
3. It polls 2 s more. The firmware's `MSG_TYPE_WL_EVENT` completions are
   logged with only the event type and status from `wl_event_msg_t`, as
   the packet starts with addresses.

No scan or join is asked for. From mode 15 on, the dump of the posted
buffers is off, since an answer can hold the MAC and an event packet starts
with addresses. The test's firmware is now generic: it checks whatever was
posted since its read index, answers in the newest posted buffer (as the
real chip did), and sends one event, whose packet carries an address, after
`WLC_UP`. The mode-17 cases are after a MAC set, with the MAC already right,
and with `WLC_UP` unanswered, and the test checks that no address reaches
the log.

Result (boot 78, build 76): `WLC_UP` answered with status 0, and the
firmware sent one event, type 54 (`WLC_E_IF`, its interface made), 79
bytes. `"isup"` is not an iovar of this firmware: status -23
(`BCME_UNSUPPORTED`), and the buffer holds the name back. The radio is up.

## S10: one passive scan (mode 18)

`b2l_wifi_diag=18` repeats mode 17 and, when `WLC_UP` was answered with
status 0, runs one scan that only listens:

1. It posts ioctl-response buffers 9 to 12 again (consumed by now, or never
   posted) and gives the firmware back the event buffers it has used (the
   interface event's), as `MSG_TYPE_EVENT_BUF_POST`.
2. It reads `"scan_ver"` (which `wl_scan_params` layout the firmware wants;
   logged for the next step, version 1 is sent here), then reads
   `"event_msgs"` and sets it again with `WLC_E_ESCAN_RESULT` (69).
3. It sets `"escan"`: version 1, `WL_SCAN_ACTION_START`, any SSID, the
   broadcast BSSID, any BSS type, the passive scan type (no probe request
   is sent, so nothing is transmitted), the firmware's own channel list,
   110 ms per channel.
4. For up to 8 s it reads every `MSG_TYPE_WL_EVENT` and posts its buffer
   again, as DHD refills event buffers, until the escan's final status.

The log has only counts, channel numbers, bands and signal levels: results,
networks (counted once by address, which is never logged), RSSI range, and
the channels heard. Never a network's name or address. The rings are never
wrapped: once the control submission ring reaches 60 items or the
completion ring 56, no more buffers are posted, and the count of those not
posted is logged. The test's firmware answers `scan_ver` as unsupported,
checks the event mask and every escan field, and sends five results (one
network twice, on 2.4 and 5 GHz) and the final event through the event
buffers it holds, newest first. The cases are with the MAC set and already
right, the escan refused, and a scan that never finishes; the test checks
that no name or address reaches the log.

Result (boot 79, build 77): everything before the scan worked, and the
escan was refused with status -37 (`BCME_VERSION`). `"scan_ver"` answered
version 1, length 6, `scan_ver_major` 2: this firmware wants
`wl_escan_params_v2_t` (`ESCAN_REQ_VERSION_V2`, then `wl_scan_params_v2_t`,
which has its own version 2 and length 76 first and a 32-bit `scan_type`).
`ESCAN_RESULT` was already on in `"event_msgs"`. Mode 18 now sends the
layout `"scan_ver"` asks for, version 2 when its major is 2 (version 1 when
it is not given). The test's firmware answers `scan_ver` as the chip did and
checks every field of both layouts. A new case, `scan_ver` unsupported,
covers version 1.

Result (boot 80, build 78): the version-2 escan was taken as a layout and
refused with status -26 (`BCME_EPERM`), which DHD treats as "scan not
permitted at this time". The firmware's console said nothing about it,
because the last console read used a deadline set before the ring set-up
had started, long expired, and came back "unreadable".

Added after it: the last console read gets a deadline of its own. Addresses
in console lines (`xx:xx:xx:xx:xx:xx`, as `bcm_ether_ntoa` prints them)
are masked, since from here on the console can name networks. Before the
scan, mode 18 reads `"clmver"` (the firmware's CLM regulatory data, which a
scan needs), `"country"` and `"mpc"`, all read only. For them it posts
ioctl-response buffers 7 and 8 again as well. An escan refused with
`BCME_EPERM` is sent once more 1 s later. The test's firmware answers the
three reads, prints a console line with an address after each escan (the
log must show it masked), and has two more cases: `BCME_EPERM` once, then
results, and `BCME_EPERM` twice.

Result (boot 81, build 79): `"clmver"` answered "API: 20.0, Data:
Generic.Min" (the firmware's minimal built-in data, compiled 2022-07-19)
and `"country"` "#n" (the null country), with `"mpc"` 1. The escan was
refused with `BCME_EPERM` twice. Without the board's CLM data the firmware
enables no channel, so this is what DHD's `dhd_apply_default_clm` exists for.

## S10: the board's CLM blob (mode 19)

`b2l_wifi_diag=19` loads the board's CLM (regulatory) blob, as DHD does,
after the MAC and before `WLC_UP`, then runs mode 17 and mode 18:

1. The blob (`bcmdhd_clm.blob` of the same vendor image, 29 464 bytes)
   follows the NVRAM in the private attachment. Its descriptor is
   B2LFW003: B2LFW002's fields, then the blob's size in words in the last
   two bytes. `scripts/package-boot.py` checks it and
   `scripts/attach-wifi-firmware.py --clm` adds it. Only this blob is
   accepted (size and SHA-256 pinned, like the firmware). XNU finds it by
   that size and hash at the end of the attachment, and the NVRAM is what
   lies before it. The loader and device tree are unchanged, except for the
   larger attachment bound.
2. `WLC_SET_VAR "clmload"` in chunks of 1400 bytes (`dhd_download_blob`).
   Each chunk is a `wl_dload_data_t`: the flag `DLOAD_HANDLER_VER << 12`,
   with `DL_BEGIN` on the first chunk and `DL_END` on the last;
   `DL_TYPE_CLM`; the chunk's length; crc 0. The bytes follow, padded to 8.
   That is 22 ioctls, each waited for only until its completion.
3. `"clmload_status"`, `"clmver"` and `"country"`. If the country is still
   "#n", it is set to "XZ" rev 11, the universal code Samsung's DHD uses
   when it knows no other (`dhd_custom_sec.c`). This is a setting:
   nothing is transmitted.

The control rings now wrap. Every completion is counted from the start, and
an item's slot is its count modulo the 64-item ring. The ioctl-response and
event buffers the firmware holds are tracked, so none is posted twice. The
mode-18 ring limits are gone. Host memory is 256 KiB, so one chunk's input
fits. The test's firmware takes the chunks and checks every byte against
its synthetic blob. It answers "Generic.Min" and "#n" until the blob is
loaded, and refuses an escan with `BCME_EPERM` until the country is set, as
the chip did. Its cases are with the MAC set and already right, with no
blob in the attachment, and with a chunk unanswered; the first two take both
rings round.

### Boot 82 (build 80): the first networks heard

The 22 `clmload` chunks were all answered with status 0, and
`clmload_status` was 0. `clmver` now gives the board's data
(`9.9.5_BY1LSI`, from the vendor image). The country was not "#n" any
more: with the CLM loaded the firmware took the NVRAM's `ccode=GB`, rev 0,
Samsung's default for the European board. On Android the framework then sets
the country of the network the phone is in. `WLC_UP` gave status 0. The
passive escan v2 was accepted (status 0) and finished after about 2.9 s with
3 results: 2 networks, one on channel 1 at -67/-68 dBm and one on channel 58
(5 GHz) at -74 dBm. Nothing was transmitted. The log has only the channel
and level of each network, never a name or an address.

Mode 19 now sets the country to "IT" after the CLM, with rev -1. That rev
lets the firmware take the CLM's default revision for Italy, as DHD's
`wldev_set_country` does when its table has no entry. The country is then
read back. "XZ" rev 11 remains the answer when "IT" is refused while the
country is still "#n". Before the second setting and the read-back, the
ioctl-response buffers 11 and 12 are posted again. The test's firmware now
answers "GB" rev 0 once the CLM is loaded and accepts "IT" as rev 4. A new
case, fault 20, has a CLM that leaves "#n" and refuses "IT", so "XZ" rev 11
is set.

### Boot 83 (build 81): the country Italy, and mode 20

"IT" with rev -1 was accepted, and read back as IT rev 0. The passive scan
then heard 2 networks, both on channel 2 at -91/-93 dBm, and nothing on
5 GHz. At boot 82, with GB, it had heard channel 1 at -67/-68 dBm and
channel 58 at -74 dBm. One scan cannot tell whether that is the country, the
phone's position or a missed beacon (110 ms a channel catches about one).

Mode 20 (build 82) is mode 19 and two more things, still listening only.
First, before the escan, `WLC_GET_VALID_CHANNELS` (ioctl 217) gives the
channels the firmware allows for the country. Second, after the first pass,
the same escan runs again 1 s later, and networks are counted once over
both passes. The test's firmware answers 13 channels on 2.4 GHz and 8 on
5 GHz and replays its results, so the second pass finds nothing new.

### Boot 84 (build 82): mode 20

With the country IT the firmware allows 37 channels: 13 on 2.4 GHz and 24 on
5 GHz (36-64, 100-140, 149-165). The country limits nothing here. Both
passes heard the same 2 networks as boot 82 with GB: channel 1 at -70/-72
dBm and channel 58. The second pass found nothing new. So boot 83's 2 weak
networks on channel 2 were chance or the phone's position, not the country.

## S10: capabilities and the first transmission (mode 21)

Mode 21 is mode 20 and two more steps. Before the escan, it reads the
firmware's capability words (`cap`) and `sup_wpa`. These say whether the
firmware has its own WPA supplicant (`idsup`), which can take a passphrase
and do the 4-way handshake itself; that decides how the join will be done.
After the two passive passes it runs one active escan, the radio's first
transmission. The firmware sends probe requests where the CLM allows them for
the country (IT) and listens elsewhere, so hidden networks answer too.
Networks are counted once over the three passes, and of each the log notes
only whether it has a name, never the name or the address. The test's
firmware lists `idsup`, answers `sup_wpa` 1, checks that the third escan is
the active one, and replays its results.

### Boot 90 (build 85): the first transmission

The active escan was accepted and finished (status 0). It found one network
the passive passes had not heard, so the three passes heard 4 networks in
all: 3 on 2.4 GHz and 1 on 5 GHz, all with a name, from -93 to -64 dBm.
`sup_wpa` is not supported (`BCME_UNSUPPORTED`, -23), so this firmware has no
WPA supplicant of its own: a join needs one on the host, as UniXNU's iPadOS
port runs `wpa_supplicant` beside the stock `wifid`. `cap` answered
`BCME_BUFTOOSHORT` (-14) in 512 bytes, and is now asked in 2048.

### Boot 91 (build 85, a plain restart)

The same as boot 90: the country IT with 37 channels, the active pass
accepted, 4 networks over the three passes, all with a name.

## S10: the receive path, nothing sent (mode 22)

A join with a host supplicant needs the firmware's association events, the
security settings as they stand, and somewhere for received frames to land.
Mode 22 runs after mode 21's three passes and transmits nothing:

- `event_msgs` is read. SET_SSID, JOIN, AUTH, DEAUTH, DEAUTH_IND, ASSOC,
  REASSOC, DISASSOC, DISASSOC_IND, LINK and PSK_SUP are switched on, and the
  mask is read back.
- `wsec` and `wpa_auth` are read as they are.
- 32 receive buffers of 2 KiB go on the H2D rx post ring (ring 1, item
  `host_rxbuf_post_t`, as `dhd_prot_rxbuf_post`). Their request ids start
  at 0x100, apart from the control buffers' 1 to 12. The log says how many
  the firmware takes within a second, and how many rx completions it wrote:
  none are expected before a join.

The test's firmware checks every item and buffer and takes all 32, or 16 in
a second run.

The next step is the join itself. It needs the network's name and password
in a private file next to the firmware, which the user writes; neither is
ever in the repository or the log.

## S10: joining the network the private record names (mode 23)

The firmware has no supplicant of its own, so the WPA2 4-way handshake runs
in the kernel, as `wpa_supplicant` runs it beside brcmfmac. The network's
name and passphrase come in a private record after the CLM blob (B2LFW004,
128 bytes: `B2LJOIN1`, the two lengths, the name, the passphrase, and 16
bytes of the SHA-256 of the rest). `attach-wifi-firmware.py --join FILE`
writes the record from a two-line file the user keeps next to the firmware.
`/chosen` still carries only the attachment's range, so no process reads
the record; the kernel copies what it needs and wipes its copies.

Mode 23 runs after mode 22 and does this:

1. It finds the network in mode 21's passes by comparing names in memory and
   keeps the strongest one. It reads that network's RSN element and joins
   only a WPA2-PSK network with CCMP that does not require PMF.
2. It derives the PMK with PBKDF2-HMAC-SHA1 (4096 rounds), or takes 64 hex
   digits as they are.
3. It sets `WLC_SET_INFRA` 1, `WLC_SET_AUTH` 0, `wsec` AES, `wpa_auth`
   WPA2-PSK, `mfp` 0 and `wpaie` (our RSN element), then sends
   `WLC_SET_SSID` with the name, the network's address and its channel.
4. On link up it creates flow ring 2 (tid 7).
5. Message 1 gets message 2: a random SNonce, the PTK from the 802.11 PRF,
   and a MIC with the KCK. Message 3's MIC proves the password right. Its
   key data is unwrapped with the KEK (RFC 3394) to get the group key, and
   message 4 follows.
6. It sets the pairwise key (CCMP) and the group key with `wsec_key`.
7. A broadcast DHCP discover goes out, and an offer back shows that data
   flows both ways.
8. `WLC_DISASSOC` with reason 3, and the link goes down.

The log shows verdicts, status codes, counts, the channel and the level.
It never shows the name, the passphrase, an address, a nonce or a key.

The primitives (`b2l_wifi_crypto.h`) are written for this port.
`test_wifi_crypto.py` checks them against Python's hashlib and hmac, the
FIPS 197 vectors and RFC 3394. The gen1 model plays a WPA2 access point: it
checks message 2's MIC and the keys set, wraps the group key in message 3,
and answers the DHCP discover. It runs four cases: a wrong MIC in message
3, no record, a record whose digest fails, and a successful join.

### Boot 93 (build 87): stopped at "cap"

The join record was verified, but mode 21's "cap", asked in 2048 bytes, got
no completion at all, so modes 21 to 23 stopped there. DHD never sends more
than `MSGBUF_IOCTL_MAX_RQSTLEN` (1536) bytes of input in an ioctl request;
the answer may be longer. The request's input length is now capped at 1536,
and the gen1 model checks the cap.

### Boot 94 (build 88): the network was not heard

`cap` answered in 1536 bytes, and modes 21 and 22 passed. The firmware took
all 32 receive buffers in 100 ms. The three passes heard 6 networks:

- 5 on 2.4 GHz and 1 on 5 GHz;
- 4 with a name and 2 hidden;
- RSSI from -91 to -69 dBm.

The network the private record names was not among them, so there was no
join. If no network matches after the three passes, mode 23 now runs a
fourth escan. It is active and directed, with the record's name in the
probe requests, which is how DHD scans for a network it was told to join.
An access point that hides its name answers it. The name is cleared from
the parameters once the request is sent, and only "answered" or "did not
answer" is logged. The gen1 model adds two cases. In one, a hidden network
answers only the directed escan and the join completes. In the other, it
never answers and there is no join.

### Boot 95 (build 89): nothing answered the directed escan

The directed escan got no results at all. The user says the network is dual
band, the phone was not far from the router, and the name in the record is
right. The strongest network heard was -69 dBm.

Mode 23 now logs, for each new network, how its name compares with the
record's. These are verdicts only:

- same length;
- equal ignoring case;
- equal ignoring case and spaces at the ends;
- a similar start.

It also logs whether the record's name has bytes outside ASCII or a space at
either end. Mode 21 reads the module's OTP (`cisdump`, the way Samsung's DHD
chooses an NVRAM) and logs its board type and revision. The NVRAM attached
is semco CS01 (`0x088f`/`0x1300`). Murata 1RH es43 (`0x0891`/`0x1101`) is the
other B1 NVRAM in the vendor image. The two differ only in RF calibration
(PA parameters, RSSI deltas, per-rate power), 119 keys in all.

### Boot 96 (build 90): the name differs in letter case

Two networks were heard with a name equal to the record's only when letter
case is ignored: channel 6 at -67 dBm and channel 50 at -68 dBm, the user's
router on both bands. An exact match is still preferred, but a name that is
equal ignoring case is now taken too. The network's own spelling is then
used for `WLC_SET_SSID` and as the PBKDF2 salt of the PMK, and the log says
so without giving either name. The gen1 model joins a network whose name the
record spells in capitals. `cisdump` answered -23 (unsupported).

### Boot 97 (build 91): associated, then no frame received

Taken by its own spelling (the name equal ignoring case), the network
associated:

- `SET_SSID` and `AUTH` succeeded, and so did `ASSOC`, `JOIN` and `LINK` up.
- Flow ring 2 was created.
- -64 dBm on channel 6.

About 2 s later the access point deauthenticated us with reason 15, "4-way
handshake timeout". Message 1 never reached the host. The receive
completion ring's write index stayed at 0, and the firmware had taken all
32 receive buffers before the join.

From boot 98 the join logs, every 500 ms for 6 s:

- the three completion write indices;
- how many receive buffers the firmware has taken;
- how many receive completions were read.

It also logs the first six receive completions: type, id, status, length,
offset, flags, and only the EtherType of the frame.

### Boot 98 (build 92): the firmware drops what it receives

The rings while associated, every 500 ms: the receive completion ring's
write index stayed at 0, with all 32 receive buffers taken. The firmware's
console printed `EL: 30 6c50` three times, one second apart, which is
likely the access point's three copies of message 1 being dropped before
the host. The access point then gave up (reason 15).

### Mode 24: the S9's settings (Linux brcmfmac's)

Scion's Galaxy S9 receives through Linux brcmfmac on a BCM4361. Our receive
items match brcmfmac's (item sizes 40/32/24/24/40, the receive post and
completion layouts). Two things differ, and mode 24 does them brcmfmac's way:

- **`host_cap`** is not written. Mode 13 still writes DHD's `0x801407`:
  version 7, `HOSTCAP_H2D_ENABLE_HOSTRDY`, `HOSTCAP_DS_NO_OOB_DW` and
  `HOSTCAP_UR_FW_NO_TRAP`.
- **Receive buffers:** 255 of 2048 bytes, from 0x40000 in 1 MiB of host
  memory (256 KiB before).

Mode 24 also asks `rxbufpost_sz` and logs the answer, as DHD does before
posting. The gen1 model runs the whole join in mode 24.

### Boot 99 (build 93): mode 24, still nothing received

The firmware answered `rxbufpost_sz` with 1670 bytes, and took all 255
receive buffers of 2048 bytes within 100 ms. The join reported the link up
after 500 ms. For the next 2 s the receive completion ring's write index
stayed at 0 and no receive completion came; the access point then left with
reason 15 (the four-way handshake timed out). So brcmfmac's `host_cap` and
buffer sizes were not the cause.

### Mode 24 from build 94: receive buffers posted before any ioctl

DHD (`dhd_prot_init`) and brcmfmac post the receive buffers right after the
control buffers, before the first ioctl and long before `WLC_UP`. Boots 97
to 99 posted them after the scans. From build 94, mode 24 posts them right
after the six control buffers; the join's wait for the firmware to take
them is unchanged. Modes up to 23 still post them before the join.

### Boot 100 (build 94): early receive buffers, still nothing

With the receive buffers posted before any ioctl, the result was the same.
The firmware took all 255 buffers, and the link was up after 500 ms. The
receive completion ring's write index stayed at 0 for 2 s, and the network
left with reason 15. The order was not the cause.

### Round 101: the firmware's counters after the join

In mode 24, after the join, the host asks for `counters` (2048 bytes). That
is `wl_cnt_info_t`: a version and a length, then xtlvs of an id, a length
and 32-bit counts. The log gives each xtlv's id and length and its first 64
counts, as numbers only. They say whether the radio heard the network's
frames and where they were dropped. The gen1 model answers with a version 30
record and checks the lines.

### Boot 101 (build 95): the counters after the join

The firmware answered `counters` with version 30 and 1,804 bytes of data:
xtlvs 0x1, 0x101, 0x100 (the WLC counters, 832 bytes), 0x900 and 0x1000.

In 0x100, read with wl_cnt_wlc_t's layout:

| Counter | Value |
|---|---|
| txctl | 31 |
| txframe | 0 |
| rxframe | 4 |
| rxbyte | 452 |
| rxctl | 55 |
| rxnobuf | 0 |
| rxundec | 4 |

So the radio heard four data frames, all of them undecryptable. EAPOL
message 1 is never protected, so these four are likely protected frames
(the network's group traffic), and message 1 was not received at all.
`sup_wpa` is unsupported (-23), so the firmware has no supplicant that
could have taken it.

From round 102 the same counters are also read before the join, for the
difference.

### Boot 102 (build 96): message 1 reaches the chip

The counters are reset during the join (wlc `reset` went from 8 to 11), so
the "before" snapshot is not a baseline. After the join: rxframe 4 and
rxbyte 452, that is 4 frames of 113 bytes. 113 bytes is an Ethernet header
(14) plus EAPOL message 1 (4 + 95). rxmulti is 0, so all four were unicast
to us. They are the network's four copies of message 1, and the firmware
counted them undecryptable (`rxundec` 4) and never completed them on the
receive ring. The console shows `SPLITRX_MODE: 4` and RSDB: wl0 is
5 GHz only, wl1 is 2.4 GHz only.

### Round 103: 5 GHz, and the firmware's own messages

- `b2l_wifi_band=5` (the loader's default for now) prefers the record's
  network on 5 GHz. That joins on wl0 rather than wl1. Scion's S9 has one
  core. `b2l_wifi_band=2` prefers 2.4 GHz; without it, the stronger signal
  wins, as before.
- Before the join, mode 24 sets `msglevel` to 0x5101 (error, association,
  802.1X port, security), so the firmware may say in its console why it
  drops message 1. A firmware that does not print them answers with an
  error, and nothing else changes.

The gen1 model runs mode 24 again with `b2l_wifi_band=5` and joins its
5 GHz network.

### Boot 103 (build 97): 5 GHz, and the reason

The join on 5 GHz (channel 50, wl0) went the same way: link up, nothing on
the receive completion ring, and reason 15 after 2.1 s. So the core is not
the cause. `msglevel` answered -14 (buffer too short) to 8 bytes.

The counters gave the reason:

| Counter | Value |
|---|---|
| rxframe | 4 |
| rxbyte | 452 |
| rxerror | 4 |
| rxnobuf | 4 |

So the four copies of message 1 arrived, and were dropped for want of a
receive buffer, with all 255 of ours taken. Ours were posted with
`data_buf_len` 2048. The firmware's `rxbufpost_sz` is 1670. DHD
(`dhd_sync_with_dongle`) asks `rxbufpost_sz` first and then posts its
receive buffers with exactly that length.

### Round 104: receive buffers as DHD posts them

In mode 24 the receive buffers are posted after `rxbufpost_sz` is
answered, with that length (256 to 2048; otherwise 2048). Reposts after
each frame use the same length. The buffers stay 2048 bytes apart in host
memory. Rounds 100 to 103 posted them early, before any ioctl, and this is
dropped. `msglevel` is tried again with 16 bytes. The loader still prefers
5 GHz, so the only difference from boot 103 is the buffers' length. The
gen1 model answers 1670 and checks the length of every post and repost.

### Boot 104 (build 98): the length was not it

With 1670-byte receive buffers posted after `rxbufpost_sz`, the firmware
again took all 255. After the join rxnobuf was 24 (4 before), rxerror 24
and rxundec 7, and no receive completion came. So the firmware takes the
buffers but its receive path stalls, as when a packet the dongle received
can never be handed to the host. `msglevel` answered -37 and is dropped.

The host's receive post items match brcmfmac's (`brcmf_msgbuf_rxbuf_data_post`):
type 0x11, the request id, epoch and flags 0 in brcmfmac (ours number the
epoch, which the firmware does not check on the control ring), no metadata,
the length and the address. The device has only ever been seen writing
below 0x20000 of host memory (rings, ioctl responses, events). The receive
buffers were always at 0x30000 or 0x40000 and up.

### Round 105: the firmware's own account

After the join and its counters, mode 24 asks `dump` for `pktpool`, `pcie`,
`pciedev` and `rxlfrag` (2048 bytes each). Each answer is logged as text,
24 lines at most. A line with an address (two hex digits on each side of a
colon) or with the network's name, compared ignoring case, is held back and
only counted. A name the firmware does not know answers with an error.

### Boot 105 (build 99): no dumps

The firmware answered `dump` with -23 (unsupported) for `pktpool`, `pcie`,
`pciedev` and `rxlfrag`: the production build has no dumps. The join went
as before: rxframe 4, rxnobuf 24, reason 15.

### Round 106, a test: does the device write above 0x20000?

Every structure the device has been seen writing lies below host offset
0x20000:

- the completion rings, 0x5000 to 0x11000;
- the ioctl responses, from 0x12000;
- the event buffers, 0x16000.

What it only reads can be higher (the CLM chunk at 0x20000, the flow ring
at 0x28000). The receive buffers were always above: 0x30000 in modes 22
and 23, 0x40000 in mode 24.

In mode 24 the four event buffers now sit at 0x40000 and the receive
buffers at 0x50000.

- If the scan's and the join's events still come, the device writes up
  there, and the receive stall has another cause.
- If they stop (no scan results, no link event), writes above 0x20000 are
  what fails.

### Boot 106 (build 100): the device writes above 0x20000

With the event buffers at 0x40000, every event came as before: the three
scans' results, the association events, the link. So the device writes
high host memory, and that is not why the receive buffers stay empty.

### Round 107: unencrypted 802.1X frames

The counters' clearest case is boot 102 on 2.4 GHz: rxframe 4, rxbyte 452
(4 x 113 = Ethernet 14 + EAPOL 99, message 1), rxnobuf 0, rxundec 4. The
firmware received message 1 and dropped it as undecryptable. A Broadcom
firmware with security on drops frames that arrive unencrypted
(`wsec_restrict`) unless 802.1X frames may pass before the port is
authorised (`eap_restrict`).

Mode 24 now reads both before the join and, where the firmware knows them,
sets `wsec_restrict` to 0 and `eap_restrict` to 1. A firmware without them
answers unsupported, and nothing else changes. The gen1 model starts at 1
and 0 and checks both are set before `WLC_SET_SSID`.

### Boot 107 (build 101): both set, nothing changed

The firmware knew both settings: `wsec_restrict` was 1 and `eap_restrict`
was 0, and it accepted 0 and 1 (status 0 each). The join on 5 GHz went as
before. Link up and flow ring 2 created, then 255 of 255 receive buffers
taken, no rx completion, and the network left with reason 15 (4-way
handshake timeout). The counters after the join were again rxframe 4,
rxbyte 452, rxundec 4. rxnobuf (24) and rxerror (24) already stood there
before the join.

rxbyte counts Ethernet framing (4 x 113 = 14 + 99). So the four copies of
message 1 were counted after the 802.11 header had become an Ethernet one,
which is how a frame is passed up to the bus layer. Either the frames reach
the PCIe side and are lost there, or rxundec drops them after all (it may
also count group-key broadcasts sent before the 4-way handshake). The
counters alone can't tell these apart.

### Round 108: does message 1 reach host memory?

Mode 24 goes back to the firmware's own `wsec_restrict` and `eap_restrict`,
as DHD and brcmfmac do. Before posting, it fills each 2 KiB receive buffer
with 0xa5. Before and after the join, the host then checks:

- how many receive buffers the device wrote into. For the first four, it
  logs the first and last byte changed, how many bytes differ, and the
  offset of an EAPOL type (0x888e) if one is there;
- how many rx completion ring items are not zero, and the first one's
  index and type.

Only counts and offsets are logged, never the bytes. The gen1 model sees
0 before the join and, after it, 2 buffers (messages 1 and 3) with the
type at byte 12 and 2 completion items of type 0x12.

- Buffers written but no completion: the frames cross the bus, and only
  the completion goes missing (the completion ring or its index).
- Nothing written: the frames stop inside the device.

### Boot 108 (build 102): message 1 is in host memory, with no completion

Before the join no receive buffer had been written. After it, the device
had written 4 of the 255: buffers 0 to 3. In each, bytes 12 to 200 were
written (124 of them differ from the fill), with the EAPOL type at byte
94. The rx completion ring stayed all zero, and the join ended as before
(reason 15 after 2.1 s).

So the radio receives the network's four copies of message 1, and the
device DMAs each one into a host buffer. Only the completion that would
hand it to the host never comes. Either the firmware drops the frame
after the DMA and quietly reuses the buffer (rxundec 4 would be these
frames), or its PCIe side fails to post the completion. In this split
receive mode (`SPLITRX_MODE: 4`) the data reaches the host before the
firmware decides, so the buffers alone can't tell these apart.

### Round 109: the handshake reads message 1 from the buffers

During the join, mode 24 searches the receive buffers at each look, once
the flow ring is up. It looks for an EAPOL-Key frame: the type 0x888e,
then version 1 or 2, type 3, and a body of at least 95 bytes that fits.
One found goes to the 4-way handshake as if a completion had brought it,
and its buffer is filled with 0xa5 again. A buffer that a completion did
bring is also refilled, before it is posted again, so it is never read
twice.

The first two frames found are described:
- where the type is, and whether an LLC/SNAP header comes before it (an
  802.11 frame) or not (an Ethernet one);
- the key descriptor, the key info and the body length;
- the byte runs the device wrote;
- the bytes from the first written one up to 44 before the type (the
  receive status). No 802.11 header can start before that, so these hold
  no address.

The nonce and every other byte of the frame stay out of the log. A count
of the frames read this way follows the join's summary. After the DHCP
discover, the buffers are scanned once more.

What it shows:
- Whether message 2 leaves: the transmit completions, and whether the
  network sends message 3 (also read from the buffers if needed).
- If the handshake completes and the keys are in, whether the DHCP offer
  comes with a completion, only in a buffer, or not at all.

The gen1 model gains a device that writes frames in boot 108's shape
(status at 12 to 40, type at byte 94) with no completion. The handshake
completes from the buffers alone, the keys go in, and the offer is found
written in buffer 2 without a completion.

### Boot 109 (build 103): the link carries data both ways

The join on 5 GHz completed:

- Flow ring 2 came up. Message 1 was read from receive buffer 0 (then a
  retry from buffer 1), and message 2 was sent each time.
- Message 3 came. Its MIC verified, so the password is right. It carried
  a 16-byte group key with key id 2. Message 4 was sent.
- Three transmit completions, none not ok. The whole handshake took
  100 ms.
- The pairwise (CCMP) and group keys were set, status 0 each.
- From then on, receive completions came the normal way: two frames of
  EtherType 0x8899 from the network, then the DHCP offer (IPv4, 590
  bytes). "DHCP offers 1: the link carries data both ways."
- The station then left with `WLC_DISASSOC`, as mode 23 always does.

So before the keys were in, the firmware DMA'd EAPOL frames into host
buffers and never completed them. Once the keys were in, data frames came
with completions. The counters agree: rxundec 2 for the two copies of
message 1, and rxframe 3 for the three frames that came with completions.
In every completion the data offset is 82. The receive status that the
buffers hold at bytes 12 to 16 is the frame's length (0x71 = 113 for
message 1).

Mode 24 now joins a WPA2-PSK network, completes the 4-way handshake,
installs both keys, and exchanges DHCP. What is left is for iOS: keep the
link instead of leaving, and give it a network interface.

### Round 110: en0, the link for iOS (mode 25)

The loader now sets `b2l_wifi_diag=25`. Mode 25 joins as mode 24 does
(message 1 read from the buffers if need be, then both keys). It skips the
DHCP test and does not leave. Instead it hands the link to iOS.

- **en0** (`bsd/net/b2l_net.c`): a network interface made with the
  kernel's interface KPI, the way `bsd/net/if_fake.c` makes its `feth`. It
  uses the stock Ethernet framing and demultiplexing. The stack's output
  only copies each frame into a queue of 64, and received frames go up
  with `ifnet_input`. The link state reaches configd as `KEV_DL_LINK_ON`
  and `KEV_DL_LINK_OFF` and through the media status (`IFM_ACTIVE`).
- **Registry entries** (`iokit/Kernel/arm/B2LNetRegistry.cpp`): an
  `IOEthernetController` under the platform, with the radio's address as
  `IOMACAddress`. Below it is an `IOEthernetInterface` with `BSD Name`
  en0, `IOInterfaceUnit` 0, prefix "en", type 6, built in and primary.
  SystemConfiguration lists interfaces from objects of the class
  `IONetworkInterface`. configd's InterfaceNamer takes one that already
  has a unit as named, and configd gives it a network service (DHCP).
  This kernel has no IONetworkingFamily, so the classes are ours, named
  as the family names its own.
- **The service** (`wifi_service` in `b2l_wifi_diag.c`): the join's
  thread keeps serving the rings for as long as the network keeps the
  station.
  - Every received frame except EAPOL goes up to en0.
  - Frames queued on en0 go out on flow ring 2, from 64 transmit buffers
    of 2 KiB at 0xd0000, with at most 63 in flight.
  - A group key message is checked (MIC, a replay counter above the
    last, key data unwrapped with the KEK) and answered, and its key is
    set.
  - `allmulti` is set, so multicast passes (IPv6, mDNS).
  - The rings are looked at every 2 ms while frames move, and every
    10 ms after 100 quiet looks. Only the completion rings, and the
    buffers they name, are made coherent each time, not the whole MiB.
- **The log, every 60 s**: the rings' counts, and en0's counts from
  `b2l_net_report`: frames and bytes each way, how many ARP, IPv4, IPv6,
  DHCP and DNS frames and TCP connections, and how many IPv4 and IPv6
  addresses en0 has. Never an address or a name.

en0 is shown to iOS as **wired Ethernet** for now. As a Wi-Fi interface
(an `IO80211Controller`, `IO80211InterfaceRole`), wifid and
IO80211.framework would expect the Apple80211 ioctls, which this kernel
does not answer yet, and IPConfiguration might wait for an SSID. Settings'
Wi-Fi page (wifid, the ADT's `wlan` node, the ioctls) is a later step.

Also later: roaming to another access point, rejoining after the network
lets go, pairwise rekeying (a new 4-way handshake while the link is
served), and power save.

Adapted from Scion's `drivers/net/hakios.net.c` and
`drivers/wifi/hakios.wlan.cpp` (github.com/Scion-Project/scion-kernel,
APSL-2.0), written for the same XNU (12377). Their S9 port joined, got
DHCP from configd on en0, and loaded web pages this way.

In the gen1 model, mode 25 attaches en0 after the keys and sets
`allmulti`. The model's en0 sends an ARP request, which the model sees on
flow ring 2 from the new buffers. The network sends a frame that reaches
en0, then renews its group key (key id 2), and the host answers and sets
it. Then the network lets go, and en0's link goes down.

## Round 111: mode 26, the radio given to iOS's Wi-Fi

The loader now sets `b2l_wifi_diag=26`. Mode 26 does mode 25's start
(firmware, CLM, the three scan passes, the receive path) and then gives
the radio to iOS's Wi-Fi: wifid, the Settings page, the status bar.

- **en0 is a Wi-Fi interface from the start**
  (`b2l_net_attach_wireless`): subfamily Wi-Fi, media `IFM_IEEE80211`,
  link down until a network is joined.
- **Its registry entries are a Wi-Fi radio's**
  (`B2LNetRegistry.cpp`): an `IO80211Controller` named `AppleWLANDriver`,
  with `WiFiHardwareHealthy` (iOS 26's wifid waits for both before it
  powers the radio), under the device tree's root `wlan` node when it
  is a service (else the platform). The interface below it has
  `IO80211InterfaceRole` = `Infrastructure`, which is how wifid finds
  its device.
- **The `wlan` node**: the loader adds it to the device tree
  (`compatible` `samsung,brcm-wlan`), with the radio's address as
  `local-mac-address`, where MobileGestalt reads it first.
- **Apple80211**: wifid's `SIOCGA80211`/`SIOCSA80211` on en0 go to
  `bsd/net/b2l_hakios_apple80211.c`. That file answers them from the
  station boundary (`b2l_hakios_sta.h`) and posts IO80211's kernel
  events (class 6). It asks the boundary's own thread
  (`b2l_hakios_sta.c`) for power, scans, joins and leaves. It keeps a
  standing network, rejoined at power-on, and falls back to it after a
  failed join.
- **The kernel event for a finished join carries 464 bytes**, more
  than one mbuf holds. Patch 0072 lets `kev_post_msg` take up to a
  cluster (`MCLBYTES`).
- **The station side** (`bsd/net/b2l_wifi_sta.c`) is this port's own
  code. It passes each request to the driver's thread through a
  one-slot mailbox and sleeps until the request is done.
- **The driver's thread** (`wifi_sta_radio` in `b2l_wifi_diag.c`) does
  one request at a time:
  - **A scan**: one active escan pass, or a directed one when a name is
    given. Every result goes into iOS's list: address, name, channel,
    signal, beacon interval, capability and information elements.
  - **A join**: the network iOS names becomes a join record in memory,
    in the private record's layout. An active pass runs, and a directed
    pass if the network was not heard. Then mode 23's join (WPA2-PSK,
    the 4-way handshake on the host) and mode 25's service follow.
  - **What ends the service**: anything iOS asks while a network is
    joined (a leave, another network, power off), or the network
    letting go. A scan asked while joined was answered from the last
    list; it is a real one now, within limits (`b2l_wifi_air.h`,
    [location](location.md)). Asked while the link is ending, it is made
    as an ordinary scan as soon as the firmware has left the network.
  - **After every link** the driver sends `WLC_DISASSOC` if still
    associated. It then deletes flow ring 2
    (`MSG_TYPE_FLOW_RING_DELETE`, completion `0x06`), so the next join
    can make it again. The receive post ring keeps its position across
    joins.
  - **The answers**:

    | Outcome | Answer |
    | --- | --- |
    | Network not heard | `ENOENT` |
    | No message 3 after ours, or a bad MIC (wrong passphrase) | `EAUTH` |
    | Other failed handshake | `ETIMEDOUT` |
    | Protection not built (open, SAE, PMF required) | `EOPNOTSUPP` |

  - **When the network lets go**, iOS is told the link was lost. The
    private record's network is asked for again, five times a boot at
    most.
- **The private record** (B2LFW004) stays in the private image. Its
  network is the standing one, asked for first. It is never logged.

Not built yet:
- open networks, WPA3/SAE, PMF-required networks;
- the `bssid` wifid names: the strongest access point with that name is
  taken;
- powering the radio off for real: power off leaves the network and
  keeps the firmware running;
- roaming, pairwise rekeying, power save.

Logged: counts, verdicts and status codes only. The station side never
logs a network's name or address, a passphrase or a key. The Apple80211
bridge logs request types and process names, never their contents.

Taken from malthiscode/ios-b1lte at 0dfd340, without changes but the
include paths:

| Here | There | Licence |
| --- | --- | --- |
| `bsd/net/b2l_hakios_sta.h` | `drivers/wifi/hakios.sta.h` | APSL-2.0 |
| `bsd/net/b2l_hakios_sta.c` | `drivers/wifi/b2l_hakios_sta.c` | APSL-2.0 |
| `bsd/net/b2l_hakios_apple80211.c` | `drivers/wifi/b2l_hakios_apple80211.c` | APSL-2.0 |

ios-b1lte ported them from HakiOS
(github.com/oosexgang/hakios-xnu-kernel, `drivers/`, APSL 2.0). These
files also follow their work:
- the registry layout and `WiFiHardwareHealthy` (their
  `B2LHakiosWLAN.cpp`);
- the `wlan` node (their XnuLoader);
- the event size (their B1L-0204).

Their `B2LWifi.cpp` is not used: their own NOTICE says it may derive
from GPL code.

In the gen1 model, mode 26 runs this sequence:
1. A scan for iOS: 4 networks reach its list.
2. A join, served until iOS asks for a leave, after the group key is
   renewed. Then `WLC_DISASSOC`, and flow ring 2 is deleted.
3. The leave.
4. A join of a network nobody answers for: an active pass, then a
   directed one, then `ENOENT`.
5. The first network again: flow ring 2 is made again and a new
   handshake runs. It is served until the network lets go, and the
   flow ring is deleted again.

No name or passphrase appears in the log.

### Boot 110 (build 104, mode 25), read in round 111

- **The link:** it came up at once. The 4-way handshake was right (MIC
  verified, group key id 2), the CCMP and group keys were set, and
  allmulti was on.
- **en0:** it was attached and its registry entries were published. It
  stayed up for at least 60 s, and 141 frames came in (ARP 3, IPv4 18,
  IPv6 50, other 70).
- **What failed:** iOS sent nothing. There were 0 frames out, no DHCP
  and no address, and no user client was asked of en0's entry.
- **Why it matters:** the radio and en0 work in both directions, but
  configd never took en0 as a service. Either it never listed en0, or
  it made no service for it.
- **Round 111 diagnostics:**
  - B2LPlatformExpert's IONetworkStack logs when configd's interface
    namer opens or closes it (seconds since boot), and whether it asks
    to name an interface.
  - In mode 26, wifid's Apple80211 requests are logged by type, which
    shows whether wifid found en0.

### Boot 111 (build 105, mode 26) and round 112

**What boot 111 did**

- **wifid used the radio through Apple80211.** It asked for the card's
  capabilities, power, channels and state. It scanned through iOS: 4
  scans asked by iOS, 4 to 7 networks each.
- **Joins worked at the radio:**
  - the private record's network was joined right after start;
  - later, iOS itself asked for a join, with a key, and it worked too;
  - the 4-way handshake was right both times and the link came up.
- **iOS sent nothing.** There were 0 frames out and no DHCP. Settings
  showed the network with a spinning wheel. After 193 s wifid asked for
  a leave.

**Why: configd never made a network service for en0**

- **What the phone's files show** (read in TWRP, read-only):
  - `NetworkInterfaces.plist` lists en0 as IEEE80211, so configd's
    namer saw and named it;
  - `preferences.plist` has no set and no network service, so there is
    no DHCP.
- **How configd decides** (`Plugins/PreferencesMonitor/prefsmon.c`,
  `storeCallback`):
  - on iOS it calls `establishNewPreferences` once, when the namer
    first reports the registry quiet;
  - here that is at about 20 s, when the namer opens IONetworkStack;
  - `establishNewPreferences` makes a service for each interface that
    exists at that moment;
  - with no interface it saves nothing, and it does not try again for
    interfaces that come later.
- **What happened on this phone:** en0 came at about 90 s, with the
  radio, so it never got a service.

**The fix (round 112)**

- `b2l_wifi_diag_start`, in mode 26, makes en0 before launchd, with its
  link down. This is the same moment ios-b1lte has its en0.
- configd then finds en0 when the registry is quiet and makes its Wi-Fi
  service, with DHCP. It saves the service in `preferences.plist`, so
  later boots keep it.
- Until the radio is up (60 s plus the firmware's boot), the station
  side is absent: wifid's scans get EBUSY and are tried again.
- The radio thread asks for en0 again and gets the same interface.

**The RTC**

- Boot 111 read a year of 2019 from the S2MPS19 clock, so the calendar
  was left at 0. The PMIC's clock has not been set since its supply was
  lost.
- Setting it from the network time iOS gets is a later step.

### Boot 112 (build 106) and round 113

**configd's service: fixed**

- en0 was made before launchd, and configd's namer opened IONetworkStack
  at 26 s.
- `preferences.plist` (read in TWRP afterwards) now has a set and one
  network service: en0, AirPort, IPv4 DHCP, IPv6 Automatic. It is saved,
  so later boots keep it.

**The freeze**

- iOS asked for a join at 145 s.
- The panel slept at 170 s, during the join, and the memory clock went
  to 421 MHz.
- The panel woke at 179 s, and the memory clock went back to 2093 MHz
  just as the chip was answering the last ioctls of the join (keys, then
  allmulti). The log stops there, with no more ticks, and the phone
  needed a forced reset.
- In boot 111 the memory clock never changed while a link was being
  made, and nothing stopped.
- The suspect is a change of the memory clock while the chip writes into
  memory over PCIe.

**Round 113**

- `b2l_wifi_diag`'s deferred run raises the memory clock to its display
  rate before the firmware download.
- From then on `b2l_wifi_dma_live` keeps `B2LMali::displayMemory` from
  lowering it while the panel sleeps. This costs more power in standby.
  `b2l_mif_wifi=1` restores the old behaviour.
- If the freeze comes back with the clock left alone, the panel wake
  itself is the next suspect.

### Boot 113 (build 107) and round 114

**The memory clock was not the cause**

- The panel slept from 79 s and the memory stayed at 2093 MHz, as round
  113 meant it to. The phone still stopped, at 181 s, with the panel off.
- What boots 112 and 113 share: configd has a network service for en0,
  and the phone stops about a second after en0's link comes up (180 s in
  boot 113). Boot 111 had a link but no service, and did not stop.

**The cause: SHA-1 through a NULL table**

- With a service, configd starts IPv6 on en0. `SIOCLL_CGASTART` makes the
  link-local address in `bsd/netinet6/in6_cga.c`, with SHA-1.
- `SHA1Init` reads `g_crypto_funcs`, which stays NULL in this kernel
  because there is no corecrypto kext. The result is a kernel data abort.
  Build 137 had already met the same call at boot, for the platform UUID.
- malthiscode/ios-b1lte had the same stop and traced it step by step
  (its builds 0196 to 0202: only with the link event, not with IPv6
  refused, last ioctl `SIOCLL_CGASTART`, gone with a SHA-1). Here it is
  read from the source and from the matching moment, not yet observed:
  a panic left no log.

**Round 114**

- `libkern/crypto/b2l_sha1.c` and patch 0073: SHA-1 for the legacy calls
  while no corecrypto is registered, as patch 0003 does for MD5.
- Patch 0073 also guards `gLoadedKextSummaries`, NULL here too. Trap
  telemetry walks it, and ios-b1lte's next panic was there (0205).
- en0 gets `bpfattach` and the BPF taps. iOS's DHCP client sends and
  receives through BPF, so without them there was no IPv4 address to get.
- Received frames are copied into one mbuf with a cluster, so the
  Ethernet header and its payload are always in one piece.
- WebKit's processes got no JIT (patch 0073): the code it writes did not
  run, as boot 110 showed. Since round 157 it has one again, and
  `b2l_wk_jit=0` takes it away (docs/arm64e-runtime.md, "WebKit's JIT").
- The clock starts no earlier than the build's commit. The PMIC's says
  2019, and in 1970 every TLS certificate looks not yet valid.
- **A panic saves its own log.** The panicking CPU writes the rest of the
  console to the log region (polled UFS, no locks), then the panic's
  message and stack, and restarts into recovery.
  `b2l_panic_recovery=0` keeps it halted.
- Round 113's fixed memory clock stays for this round, so that one thing
  changes at a time. It costs standby power; it is to be undone
  (`b2l_mif_wifi=1`) once the link holds. (Undone in round 147, and the
  argument is gone: `docs/power.md`.)
- Scan results carry the channel flags the scan asked with, from
  malthiscode/ios-b1lte 71ec7719 (12 December, iOS 27). CoreWiFi's
  auto-join drops a result whose channel is not exactly one it asked for,
  so iOS would not join the last network again by itself. Not yet seen
  in our logs; a tap joins without that filter.

### Boot 114 (build 108) and round 115

**What works**

- No freeze: 14 minutes, three times through screen off and on, with a
  link and IPv6. Round 114's SHA-1 was the missing piece.
- DHCP gave en0 an IPv4 address, 30 DNS answers came in, and TCP
  connections opened and carried data.

**What did not: nothing goes out after the first seconds**

- At the first report, 60 s after the link came up, 67 frames had been
  sent and 63 still waited for their transmit completion. The numbers
  never moved again. en0 dropped 2683 frames while the queue was full.
- Frames were on the air all the same: at least 30 DNS questions were
  answered, with 7 completions written in all.
- Reception went on (712 frames), so iOS showed a connected network. The
  network ended a link it heard nothing from, with reason 4 (inactivity),
  after 378 s. The screen being off was a coincidence.

**The cause, as far as it can be read**

- Round 98 changed two things at once: 255 receive buffers instead of 32,
  and `host_cap` left at 0 as Linux brcmfmac leaves it on the S9.
- malthiscode/ios-b1lte runs the same firmware (flags 0x30040007, flags2
  0x40801001). Its receive path opened with 256 buffers alone
  (its build 172), with DHD's `host_cap` 0x801407, and it gets both the
  EAPOL frames' receive completions and the transmit completions.
- Ours got neither: the EAPOL frames had to be read from the buffers
  (round 109), and data frames stay without a completion. `host_cap` is
  the one difference that touches both. To be confirmed on the phone.

**What followed the loss**

- The next join waited 2 s after `WLC_SET_SSID`, as every ioctl does.
  Meanwhile the network gave up on message 2 (reason 15), and iOS was
  told that the passphrase was wrong.
- The firmware was also trying to join again by itself.
- Later scans heard 3 to 5 networks or none by turns, then none at all.
  A firmware short of packets would look like that; not proven.

**Round 115 (mode 26 only)**

- DHD's `host_cap` (`b2l_wifi_hostcap=0` leaves it out again).
- Best effort (tid 0) instead of voice (tid 7) for every frame, and the
  radio's power saving off (`WLC_SET_PM` 0), both as ios-b1lte has them.
- Completion items are read only once whole (epoch and XOR).
- A slot is tied to its own completion. If none comes for 500 ms and the
  firmware has taken every frame, the slots are used again. If it takes
  nothing for 10 s the link is given up and joined again.
- Settings are waited for only until their answer: a join took 35 s.
  Scan results are read every 20 ms instead of after 2 s.
- Up to three tries a join, the second and third on every channel.
  `WLC_DISASSOC` also when the network let us go.
- "Wrong passphrase" only when no message 3 comes in the half second
  after message 2, and never for a passphrase that joined this boot.
- Three scans in a row that hear nothing: the packet pools and counters
  go to the log once, and the radio is taken down and up.
- To look at in the log: `mode 26: no transmit completion`, `completed`
  and `given up on` in the 60 s lines, `three scans in a row`.

### Boot 115 (build 109) and round 116

- host_cap was the cause of boot 114's stopped sending: at 360 s, 33671
  frames received, 9830 sent, none in flight, none given up on.
- The first link ended after 46 s with reason 15 (handshake timeout). Just
  before it the firmware reported event 9: it had moved by itself to another
  access point of the same network. The new one's message 1 came from another
  address, was counted as "other EAPOL" and not answered. iOS joined again at
  once and the second link held.
- **Round 116:** `roam_off` 1 with the join's security settings. The firmware
  no longer moves on its own; a lost link is joined again by iOS.

### Boot 116 (build 110) and round 117

- `roam_off` 1 was taken (status 0); the link held.
- A YouTube video brought about 766 MB in two minutes with no error, but
  29,907 of the phone's frames, TCP acknowledgements mostly, were dropped
  because en0's output queue (64) was full. Round 117: 256.

**Round 128: the wait before the run**

- The run began 60 s after `b2l_wifi_diag_start` (second 78 of boots 127
  and 128). It was 360 s when Wi-Fi was a test that had to keep clear of
  the Metal tests at start; those are gone. It is 30 s now, the least the
  kernel takes (`b2l_wifi_defer`).
- What the run must still keep clear of is the memory clock: the GPU driver
  asks for its rate at second 20, has the answer at 22 and its table at 28,
  and nothing after. The run begins at second 48.
- Seen while measuring, and not changed: from the run's start to the
  moment iOS has the radio there are 68 s, almost all of them waits left
  from the modes that looked at each step: 6 s before the firmware is let
  run ("so these lines reach the disk") and 2 s after each of about 27
  commands (`wifi_host_poll`), whether or not the chip has answered. A round
  of its own.

**Round 135: the bring-up without its waits, and no network of the kernel's own**

- The 68 s of round 128's note are gone in mode 26: a command is waited for
  until its answer from mode 15 on (`wifi_quick_base`), the 6 s before the
  firmware runs and the 2 s after its layout are left out, and of the four
  bring-up scans the first, passive one stays. Against the model of the chip
  the radio is iOS's 8.6 s after the run begins, 64 s the old way
  (`b2l_wifi_slow=1`). The posts and mode 14's one ioctl keep their 2 s.
- A bring-up scan the firmware refuses, or one that does not finish, no
  longer ends the run in mode 26: the radio is given to iOS without it.
- `b2l_wifi_home=1` makes the private record's network the kernel's own
  again (asked for at the start and after every loss, rounds 111 to 134).
  Without it the station side starts with no standing network and asks for
  nothing; the record stays in the image, unused.
- A join asked by iOS first scans the channels the network was last heard
  on (`b2l_wifi_sta_heard_on`, four at most), by name, 100 ms each.
- Times (ms since the kernel started) on: the deferred run's start, the
  firmware's, the radio given to iOS, each scan answered, each join asked
  and ended. en0's report has two more lines for each link
  (`b2l_net_kinds.h`), the first after 15 s of a link.

### Round 136: en0's queue, and why frames wait

Boot 139 dropped 23,086 of the phone's own frames, 18,212 of them in one
minute while 565 MB came in: the stack offered about 930 frames a second and
the radio's thread took about 630. The queue is 1024 frames now (256 before),
a drop is counted by its cause (the link down, the queue full, the frame's
size or its copy) with the most that ever waited, and the thread says with
each report how many passes it made, the longest of them, the most frames it
sent in one, and how often frames were left waiting for the chip's fill or
for a slot still out. Not changed: the answers to the apple80211 requests
wifid has refused (country code, rate, PHY mode, noise, MCS, power save):
they need new questions to the firmware and the link works without them.

### Round 136, second part: the display off

The service loop looked at the rings every 2 ms while frames moved and
every 10 ms when none did: a hundred wake-ups a second with the phone lying
there dark. With the display off and nothing moving for 100 ms it now looks
every 50 ms (`b2l_wifi_dark_ms`: 0 to 10 leaves it as it was, 200 at most);
the first frame in either direction brings the 2 ms back. A frame that
arrives in the dark waits 50 ms at most.

The radio's own power saving stays off (`WLC_SET_PM` 0, since round 115; until round 148, at the end of this page).
With it on the firmware asks the host, through the device-to-host mailbox,
to let the bus go to deep sleep and waits for the host's answer; this
driver polls the rings and does not read that mailbox, which fits the drops
with the display off that round 115 ended by turning the saving off. It
needs the mailbox's request and acknowledgement first: a piece of work of
its own.

### Round 144: a served link that lasts, and what it costs

Found by reading, checked against the model of the chip (tests/test_wifi_gen1.py);
none of it seen on the phone yet.

- **Event buffers.** The firmware has four to put its events in. An event
  read by a command's wait (WLC_UP brings one) did not go back when the next
  thing was a scan: each radio restart after three silent scans lost one,
  and with none left the firmware has nowhere to put a scan's results or a
  link's end, until the phone starts again. Every scan gives them back first.
- **A look at an idle link** read the control ring's read index and two
  mailbox words nobody used, one of them in another 4 KiB window, made 48 KiB
  of rings coherent and wrote an index that had not changed: 329 register
  reads and 43 writes, 100 to 500 times a second. Now the three write indices
  and the new items only: 31 and 4. A pass's frames share one doorbell (each
  had its own, two window moves apart). `b2l_wifi_light=0`: as before.
- **The display off**: a frame for a group (broadcast, multicast) keeps the
  loop quick for five looks, not a hundred. With one a second the loop runs
  about 1500 times a minute in the model, 7000 before; boots 142 to 146
  showed 8000 to 10000 for a phone nobody used. A frame of the phone's or for
  it still gives the hundred. The 60 s account says how many passes came
  50 ms apart. `b2l_wifi_dark_ms=0` takes the whole of it away.
- **The pairwise key renewed by the network** on a served link (some routers,
  once an hour or so). Message 1 overwrote the key in use although nothing in
  it proves who sent it, and the new key never went into the firmware: the
  link was dead until the network let go. The new key is made beside the old
  one, message 3 proves it, and it goes in when message 4 is out; the
  phone's frames wait for that. A key in use is never set again, and a
  replay counter that does not grow is ignored.
- **A failed access to the rings** ends the radio's thread and with it Wi-Fi
  until the phone starts again (not seen in any log so far). The station side
  is told now and refuses at once what iOS asks; before, each scan waited
  20 s and each join 60 s for a thread that was gone. Bringing the chip up a
  second time is not done.

### The bars (round 144)

iOS knew the signal of the moment the network was joined and no other: wifid asks a handful of times at the start and then
waits for an event, APPLE80211_M_RSSI_CHANGED (39), that never came. So the bars stood still wherever the phone went, and
symptomsd complained that it was never told.

The radio's thread asks the chip now (WLC_GET_RSSI, and with it WLC_GET_PHY_NOISE and WLC_GET_RATE): every 10 s while nothing
moves, every 25 s while something does, every 200 s with the display off and the chip awake (rounds before 175: 30 s, and never in the dark). iOS is told
when the signal has moved by 3 dB or 25 s have gone by, with the frames sent and heard since (`b2l_wifi_signal.h` has the record, `b2l_wifi_signal_pace.h` the pace).
What is not known stays out. The noise (request 17) and the speed (8) are answered from the same look.
`b2l_wifi_signal=0`: never asked. In the kernel's log: "apple80211: the signal is …", 60 lines a start at most.

The same reading gives the interface a quality (`ifnet_set_link_quality`): 100 from -72 dBm up, 50 from -82, 20 below, with 3 dB more
asked to go back up, and "off" when the link ends. Until round 144 it was never given, and `dasd`, which decides when work in the
background may use the network, counted the Wi-Fi as no network: in boot 147 one background download of 600 went through. The step
under 20 is never given: XNU takes it as the order to close the interface's connections. `b2l_wifi_lqm=0`: never told.
In the log: "B2L NET: en0's quality for iOS's scheduler".

**Round 175, why symptomsd thought the network dead.** It wants a word about the quality within a minute of asking for them, and then one every five minutes at the least;
without it takes the source for dead ("LQM Asystole"), leaves it and asks again, and now and then, when the end of the first comes in after the beginning of the second,
stays without any. The kernel said nothing at all in the dark. Now it does, only when the chip is awake for something else: a day of a display that goes
on and off leaves no gap over 240 s. The record also has each antenna's own signal ("phy_rssi_ant", asked for no more once refused), and
two questions of wifid are answered: which kinds of network the radio has and which it is on now (14, PHY_MODE), and by how many streams at once (353, NSS).

Not seen on the phone yet. If iOS drops a good network now and did not before, this is the first thing to turn off.

### Round 148: the country, told

wifid found out by the position that the phone is in Italy and set the radio to
it (`COUNTRY_CODE`, 51); refused, it tried again nine times every two minutes for
as long as the phone was on (boot 156). Our radio is set to `IT` when it starts.
Now what its firmware answered is what iOS reads, and setting that same country
is done. Another country is refused as before: changing the firmware's rules
while it serves a network has not been tried.

### Round 148: the radio sleeps between beacons, in the dark

There are two sleeps. The **radio's** (`WLC_SET_PM` 2, what Android uses): the receiver goes off between two beacons, the network
keeps what comes meanwhile, and the first frame wakes it for a moment. The **chip's**: the firmware asks the host to agree
(a message of the control completion ring, type 0x24 with data 2; this firmware does not use the mailbox in memory), and after the
host's 0x23 its memory cannot be looked at any more without waking it.

Only the first is used, and only where a tenth of a second more does no harm: the display off, no car's screen drawn in the last five
minutes, 20 frames a second at most for ten seconds. The display, 100 frames a second, a scan or the end of the link by iOS's wish
make it listen again. The second is never agreed to: this driver looks at the chip's memory twenty times a second even in the dark.
Its requests are counted in the minute's line ("the whole chip asked N times to sleep deeper").

Round 115 had turned the saving off because links ended with the display off, among six causes put right together: which one it was is
not known. So a link that ends while the radio may sleep, or within five seconds of it, is counted; after two it listens until the
phone starts again. `b2l_wifi_doze=0`: always.

Round 171: with the display on too. Every phone does it; here the radio listened as long as the display was lit, whoever only read.
Now it may sleep once nobody has touched the phone for ten seconds and no more than 20 frames a second pass. A touch wakes it at the next pass of the loop,
some milliseconds later. Never while something is linked by Bluetooth, nor for five minutes after a picture was encoded
(a car's screen). The whole chip's sleep stays for the dark. `b2l_wifi_doze=1`: only in the dark, as before.

### Round 149: "what is known already" costs no radio time

Before each step of joining by itself, iOS asks for a scan of type 3, which means "cached results will do" (apple80211_var.h). This
driver made a real scan of 24 channels for each, 2.6 s: 295 of 295 in boot 157, 11 of 11 in the car. A round of joining away from
home took about 7 s, 5.2 of them these. Now they are answered from the list the firmware's last scan left, with only the channels
asked for, when a scan has ended since the radio came on and either fewer channels were named than the radio has or that scan ended
at most 20 s ago (`b2l_wifi_scan_known`). The network joined counts as heard now. And a scan that hears nobody is repeated on every
channel at most three times a boot, not for the first 24 scans.

To read: "iOS asked for what is known already: N networks, without the radio". Tests: `tests/test_wifi_scan_plan.py`,
`tests/test_wifi_scan_results.py`.

### Round 151: the signal's channel

Since round 144 iOS is told of the signal while the phone is joined (event 39: 17 times in boot 160), and the bars follow it. The
channel and its band were missing, so iOS wrote "Channel: 0, Unknown" beside a good figure. They are filled in from the joined
network's own channel (`b2l_wifi_signal.h`, +0x244 and +0x248; `tests/test_wifi_signal.py`).

### Round 171: networks without a key, and a radio that sleeps deeper

- **An open network** (a hotel's, a bar's) can be joined: no cipher, no key management, no handshake. A network asked for with a key is never
  joined through a stranger's open one of the same name, nor the other way round. `tests/test_wifi_open.py`.
- **In the dark** the radio hears one in three of the beacons that announce something for everybody (`b2l_wifi_skip=0`: each), and has the
  access point keep what is for the phone for ten of them. After ten minutes the chip is asked how it slept: `the chip's own account`.
- **WLAN_HOST_WAKE** (GPA0-7) tells of a message; the thread no longer looks 20 times a second (`b2l_wake_pins=0`).
- **ARP.** A router's "who has this address?" woke the phone for half a second each time. While the phone sleeps the chip answers with the
  address it was given (`arpoe`, `arp_ol`, `arp_hostip`); the filter that let the question through is left out meanwhile. `b2l_wifi_arp=0`:
  as before. The same for IPv6 (`ndoe`) is not done: a router asks by the phone's own address first, which wakes it and is answered.
- **Manners** of the stock driver, once a link: a word every 30 s so that no access point forgets the phone, twelve tries at the edge of the
  reach, frames in a row unless Bluetooth has a link (`b2l_wifi_manners=0`). `lpc`, `txbf` and `vht_features` are only read and said.
- `awdl0` is there and says that it is down, so that iOS need not look for it every two seconds (`b2l_awdl=0`).

### Round 174: a car switched off is no fault, and fewer looks at the chip

- **Scans.** A link that ended within ten seconds of a scan counted against it, twice and there were no more scans in that boot. A network that says
  it goes (reasons 3 and 8) does not count, a scan is blamed once, and eight scans which the link stood clear a loss before them.
- **The radio's sleep**: a link on which it slept for two hours and that then ends was carried out of reach; no longer counted.
- **Each access** proved the whole PCIe link again. While a link is served one proof holds for a millisecond: a pass with frames both ways reads 36
  registers and not 318, a look at a link where nothing moves 18 and not 31 (in `tests/test_wifi_gen1.py`). `b2l_wifi_light=0`: as before.
- **en0's queue** holds the stack's own packets: 8 KB for 1.55 MB, and a copy less for each frame. Only the bytes that moved are made coherent.
- **A repeated group key** is answered and not set again (the group-key case of CVE-2017-13080).

### Round 179: what iOS is told of `awdl0` and of an open network

- **`awdl0`** answers request 12 (what the card can do: nothing). Without it CoreWiFi never took the interface, and AirPlay's server went on asking for
  it every two seconds ([power](power.md)). `tests/test_awdl.py`, `b2l_awdl=0`.
- **Request 2**, how the network joined is protected, said WPA2 of every network. Of one whose beacon says that it has no key it says so now
  (`b2l_wifi_signal_protection`, `tests/test_wifi_signal.py`).
- Refused still, a few times at each start and never in a loop: figures of Apple's own firmware (the summary of the link's quality, the MCS in use, the
  beacon's own record), the addresses for its offloads, the state of the display, the roaming thresholds. iOS goes on without each.
- **Hidden networks.** A scan of iOS's can name up to ten networks to be asked for by name; only the first goes to the radio. In the logs so far iOS
  named none beyond the first.
