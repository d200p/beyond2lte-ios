/* SPDX-License-Identifier: BSD-2-Clause
 * First Wi-Fi bring-up checkpoint for beyond2lte / Exynos 9820.
 *
 * b2l_wifi_diag=1 samples shared PMU, GPIO and CMU registers once, read only.
 * b2l_wifi_diag=2 additionally pulses WLAN power with PERST held low, tests
 * PHY isolation bypass readback, then restores the owned bits.
 * b2l_wifi_diag=3 additionally reads six controller ELBI status/reset words
 * during that pulse. It writes no controller register, trains no link and
 * accesses no PHY/PCS/DBI/config/BAR, firmware or network registration.
 * b2l_wifi_diag=4 initializes the channel-zero PHY/root port for one bounded
 * Gen1 x1 link attempt, then asserts reset and powers the PHY down. No ATU,
 * endpoint configuration/BAR, DMA mapping, IRQ enabling or firmware loading.
 * b2l_wifi_diag=5 additionally reads four endpoint configuration words through
 * a temporary outbound CFG0 region, then disables it. No endpoint writes.
 * b2l_wifi_diag=6 additionally sets a temporary BAR0/window and memory-only
 * endpoint command for three chipcommon reads. Never enables bus mastering,
 * maps dongle RAM, writes chip registers or loads firmware.
 * b2l_wifi_diag=7 also captures the measured AI EROM page, without following
 * its address descriptors or reading its control registers.
 * b2l_wifi_diag=8 checks measured EROM witnesses, reads fixed R4/PCIe wrapper
 * state, and reads R4 capabilities only when the vendor core-up test passes.
 * b2l_wifi_diag=9 also inventories TCM banks on the measured halted R4,
 * temporarily changing only BANKIDX and restoring its original value.
 * b2l_wifi_diag=10 writes the pinned private firmware to measured TCM and
 * reads every word back while R4 stays halted. No firmware execution.
 * b2l_wifi_diag=11 (S10 port) also boots that firmware the way Linux DHD
 * does: NVRAM, its length token and a random seed at the top of RAM, the
 * reset vector, then the R4 released for about 3 s while only reads follow
 * (the shared area, console text, trap/assert records), then halted again.
 * Bus mastering, DMA rings, mailboxes and IRQs stay off; nothing is sent to
 * the firmware. It runs in a kernel thread 360 s after start, after the
 * Metal test window, so a wedge here cannot cost that boot's other results.
 * b2l_wifi_diag=12 (S10 port) also reads, while the firmware runs, the whole
 * shared area, its ring_info, the five common rings and their indices and
 * the mailbox words, lets it run 2 s more and reads its console again.
 * b2l_wifi_diag=13 (S10 port) also does the host half of DHD's start
 * (dhd_prot_init, dhd_bus_hostready): the five common rings in phone memory
 * below 4 GiB, the scratch word and host_cap in the shared area, bus
 * mastering on the root port and the endpoint, the hostready doorbell, then
 * two ioctl-response and four event buffers on the control submission ring
 * and its doorbell, and 2 s of polling what the firmware did with them. No
 * ioctl is sent and no interrupt is enabled. The memory is never freed, so a
 * late DMA can only land in it; bus mastering is off again once the R4 is
 * halted, before the power-off.
 * b2l_wifi_diag=14 (S10 port) also sends one ioctl, WLC_GET_MAGIC, once the
 * buffers are taken, and polls 2 s for its completions and its answer.
 * b2l_wifi_diag=15 (S10 port) also asks, one at a time, for the "ver" and
 * "cur_etheraddr" iovars (the MAC is compared, never logged).
 * b2l_wifi_diag=16 (S10 port) also gives the chip the attachment's MAC
 * (/chosen mac-address-wifi0) when its own differs, and reads it back.
 * b2l_wifi_diag=17 (S10 port) also brings the radio up (WLC_UP), reads
 * "isup" and logs the first firmware events (types only); no scan or join.
 * b2l_wifi_diag=18 (S10 port) also runs one passive scan (escan, listening
 * only: no probe request is sent) and logs how many networks it heard, on
 * which channels and how strongly; never a name or an address.
 * b2l_wifi_diag=19 (S10 port) first loads the board's CLM (regulatory) blob
 * from the private attachment, as DHD does before the radio comes up.
 * b2l_wifi_diag=25 (S10 port, round 110) joins as mode 24 does, then keeps
 * the link and serves it as en0 for iOS (bsd/net/b2l_net.c), until the
 * network lets go; see wifi_service.
 * b2l_wifi_diag=26 (S10 port, round 111) gives the radio to iOS's Wi-Fi
 * (wifid, Settings): en0 is a Wi-Fi interface from the start and the radio
 * scans, joins and leaves as Apple80211 asks; see wifi_sta_radio.
 * A powered PHY alone does not establish that DBI/ELBI accesses are safe.
 * All addresses/offsets are sourced in docs/wifi-bringup.md.
 */
#include <arm64/b2l_early.h>
#include <arm64/b2l_wifi_phy_data.h>
#include <arm/caches_internal.h>
#include <kern/clock.h>
#include <kern/misc_protos.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <pexpert/device_tree.h>
#include <pexpert/arm64/boot.h>
#include <pexpert/arm64/b2l_ram.h>
#include <libsa/string.h>
#include <vm/pmap.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>
#include <arm64/b2l_wifi_crypto.h>
#include <arm64/b2l_wifi_chanspec.h>
#include <arm64/b2l_wifi_cell.h>
#include <arm64/b2l_wifi_signal_pace.h>
#include <arm64/b2l_wifi_doze.h>
#include <arm64/b2l_wifi_beacons.h>
#include <arm64/b2l_wifi_link_rest.h>
#include <arm64/b2l_wifi_sleep.h>
#include "../../bsd/net/b2l_wifi_air.h"
extern void thread_set_thread_name(thread_t, const char *);

#define wlog(...) b2l_early_trace("B2L WIFI: " __VA_ARGS__)
#define WIFI_FIRMWARE_BYTES 1297036u
/* S10 port, mode 11: the DHD-processed NVRAM follows the firmware in the same
 * private attachment (uefi/XnuLoader/BootMetadata.h, B2LFW002). */
#define WIFI_NVRAM_MAX_BYTES 32768u
#define WIFI_RAM_BASE 0x170000u
#define WIFI_RAM_END 0x300000u
#define WIFI_R4_WRAPPER 0x18102000u
#define WIFI_DEFER_S 360u
/* S10 port, mode 13: the PCIe2 core (EROM: core 0x83c rev 64, slave port 0),
 * its doorbells (pcie_core.h PCIH2D_MailBox, PCIH2D_DB1; the firmware does
 * not set PCIE_SHARED_DAR, so not the DAR copies) and PCIMailBoxInt (rev 64). */
#define WIFI_PCIE_CORE 0x18003000u
#define WIFI_H2D_DB0 0x140u
#define WIFI_H2D_DB1 0x144u
#define WIFI_MAILBOX_INT 0xc30u
#define WIFI_HOST_BYTES 0x40000u        /* mode 19: 256 KiB (one clmload chunk's input above 128 KiB) */
/* Boot 98, mode 24: the S9's settings (Scion's port runs Linux brcmfmac, whose
 * receive path works on the BCM4361): 255 receive buffers of 2 KiB from
 * 0x40000 in 1 MiB of host memory, and host_cap left as the firmware has it.
 * Boots 97 and 98 associated and the firmware never handed over a frame. */
#define WIFI_HOST_BYTES_24 0x100000u
#define WIFI_HOST_RXBUF_24 0x50000u     /* round 106: above the event buffers (0x40000 in rounds 98-105) */
/*
 * Round 106, a test: boots 97-105 never saw the device write host memory
 * above 0x20000 (rings, ioctl responses and events all lie below it), and
 * the receive buffers were always above it; the firmware takes them and its
 * receive path stalls (rxnobuf). Mode 24 puts the four event buffers at
 * 0x40000: if events still come (the scan's and the join's), the device
 * writes there and that is not the cause; if they stop, it is.
 */
#define WIFI_HOST_EVENT_24 0x40000u
#define WIFI_RXBUFS_24 255u
#define WIFI_HOST_SCRATCH 0x11000u      /* DMA_D2H_SCRATCH_BUF_LEN 8 */
#define WIFI_HOST_IOCTL_IN 0x11800u     /* mode 14: the ioctl's input */
#define WIFI_HOST_IOCTL 0x12000u        /* two 8 KiB ioctl-response buffers */
#define WIFI_HOST_EVENT 0x16000u        /* four 2 KiB event buffers */
#define WIFI_HOST_IOCTL2 0x18000u       /* mode 15: two more ioctl-response buffers */
#define WIFI_HOST_IOVAR_IN 0x1c000u     /* modes 15 and 16: the iovars' inputs, 512 bytes each */
#define WIFI_HOST_IOCTL3 0x1e000u       /* mode 16: two 4 KiB ioctl-response buffers */
#define WIFI_HOST_IOCTL4 0x1d000u       /* mode 17: two 2 KiB ioctl-response buffers */
#define WIFI_HOST_BLOB_IN 0x20000u      /* mode 19: one clmload chunk's input, 2 KiB */
#define WIFI_HOST_RXBUF 0x30000u        /* mode 22: the receive buffers */
#define WIFI_RXBUFS 32u
static unsigned wifi_host_bytes = WIFI_HOST_BYTES, wifi_rxbufs = WIFI_RXBUFS, wifi_rxbuf_off = 0x30000u;
static unsigned wifi_brcmfmac;          /* mode 24: as brcmfmac does it */
/* Round 103: b2l_wifi_band=5 (or 2) prefers the record's network on that
 * band. The BCM4375 runs RSDB: wl0 is 5 GHz only, wl1 2.4 GHz only (its
 * console), and boots 97-102 joined on 2.4 GHz (wl1); Scion's S9 has one
 * core. 0: the stronger signal, as before. */
static uint32_t wifi_band_pref;
#define WIFI_RXBUF_BYTES 2048u          /* DHD_FLOWRING_RX_BUFPOST_PKTSZ */
#define WIFI_RX_FILL 0xa5u              /* mode 24: an unwritten receive buffer byte (round 108) */
/* Round 104: the length each receive buffer is posted with (data_buf_len);
 * the buffers stay WIFI_RXBUF_BYTES apart. Boot 103 (5 GHz): the network's
 * four copies of message 1 reached the firmware and were counted rxnobuf
 * ("no buffer"), with all 255 buffers of 2048 bytes taken; the firmware
 * asks for 1670 (rxbufpost_sz), and DHD posts its buffers only after asking,
 * with that length. Mode 24 does too. */
static unsigned wifi_rxbuf_len = WIFI_RXBUF_BYTES;
static unsigned wifi_event_off = 0x16000u;      /* WIFI_HOST_EVENT, or WIFI_HOST_EVENT_24 in mode 24 */
#define WIFI_HOST_TXRING 0x28000u       /* mode 23: flow ring 2 */
#define WIFI_TX_ITEMS 64u
#define WIFI_TX_ITEM 48u                /* H2DRING_TXPOST_ITEMSIZE, no extension tags */
#define WIFI_HOST_TXBUF 0x29000u        /* mode 23: the transmit buffers */
#define WIFI_TXBUFS 4u
#define WIFI_TXBUF_BYTES 1024u
/* Round 110, mode 25: en0's frames go out through 64 buffers of 2 KiB at
 * 0xd0000, after the receive buffers (which end at 0xcf800). */
#define WIFI_HOST_TXBUF_25 0xd0000u
#define WIFI_TXBUFS_25 64u
#define WIFI_TXBUF_BYTES_25 2048u
static unsigned wifi_txbuf_off = WIFI_HOST_TXBUF, wifi_txbufs = WIFI_TXBUFS, wifi_txbuf_bytes = WIFI_TXBUF_BYTES;
static unsigned wifi_service_mode;      /* mode 25: the link stays, and en0 carries it */
static int wifi_serving;                /* mode 25: wifi_service runs */
/* bsd/net/b2l_net.c: en0 */
extern int b2l_net_attach(const uint8_t address[6]);
extern void b2l_net_link(int up);
extern void b2l_net_input(const uint8_t *frame, unsigned length);
extern unsigned b2l_net_dequeue(uint8_t *frame, unsigned room);
extern unsigned b2l_net_waiting(void);          /* round 136 */
/*
 * Round 136: the service loop looks at the rings every 2 ms while frames move and every 10 ms when they do not:
 * a hundred wake-ups a second for a phone that lies there with its display off. With the display off and nothing
 * moving it now looks every b2l_wifi_dark_ms (50; 0 or less than 11: as before; 200 at most); the first frame
 * either way brings the 2 ms back (round 144: one for a group, for a few looks).
 */
extern int b2l_fb_display_is_off(void);
static uint32_t wifi_dark_ms = 50;
/*
 * Round 148: in the dark the radio may sleep between two beacons (b2l_wifi_doze.h). b2l_wifi_doze=0: it always listens; 1: only in the dark.
 * Round 164: and the whole chip while nothing passes (b2l_wifi_sleep.h). Asked for by B2LBattery.cpp, which waits for the answer.
 */
extern int b2l_dark_drew_lately(void);  /* B2LMali.cpp */
extern uint32_t b2l_touched_ms_ago(void);       /* the same: a finger, or a key */
extern uint32_t b2l_mfc_encoded_ms_ago(void);   /* bsd/dev/b2l_mfc_enc.c: a picture for a car, or a film */
extern uint32_t b2l_report_apart(uint32_t seconds);     /* b2l_persistent_log.c: rarer in a long dark */
static uint32_t wifi_doze_on = 2;
static unsigned wifi_doze_losses, wifi_doze_said;
/* Round 171: beacons left out in the dark (b2l_wifi_beacons.h). b2l_wifi_skip=0: every one that announces something is heard. */
static uint32_t wifi_skip_on = 1;
/* and the chip answers who asks for this phone's IPv4 address by itself, in the dark, as with the stock driver: a router's question
 * need not wake the phone for half a second. b2l_wifi_arp=0: the question passes, as since round 164. */
static uint32_t wifi_arp_on = 1;
static uint8_t wifi_arp_told, wifi_arp_off;             /* it answers now; off: the chip refused, on this link */
/* what else the stock driver tells the chip on each link (wifi_manners): b2l_wifi_manners=0 */
static uint32_t wifi_manners_on = 1;
static uint8_t wifi_skipping, wifi_skip_off;            /* off: the chip refused, on this link */
static unsigned wifi_account_said;                      /* how often it was asked how it rested; 100: it does not say */
static unsigned wifi_deep_other;
volatile uint32_t b2l_wifi_sleep_asked, b2l_wifi_sleep_answer;
extern int b2l_bt_linked(void);         /* B2LBluetooth.cpp: how many Bluetooth links there are */
extern int b2l_net_address4(uint8_t ip[4]);     /* bsd/net/b2l_net.c: en0's IPv4 address, 0: none */
static uint32_t wifi_signal_on = 1;     /* round 144: iOS is told how the network is heard; b2l_wifi_signal=0: not */
/* Round 144: what a look at a served link costs (wifi_ring_view) and one doorbell for a pass's frames; with
 * b2l_wifi_light=0 as before: the whole view, the three rings made coherent, a doorbell for each frame. */
static uint32_t wifi_light = 1;
extern void b2l_net_report(void);
/* Mode 23: the private join record after the CLM blob (B2LFW004). */
#define WIFI_JOIN_BYTES 128u
/*
 * Round 111, mode 26: the radio answers iOS's Wi-Fi. bsd/net/b2l_wifi_sta.c is the station side of HakiOS's
 * station boundary (bsd/net/b2l_hakios_sta.c, its own thread) and Apple80211 bridge (b2l_hakios_apple80211.c,
 * wifid's ioctls on en0), taken from malthiscode/ios-b1lte (APSL-2.0). This thread takes their requests one at a
 * time between its own work: a scan, a join (of any network iOS names, as a join record in memory) or a leave.
 */
static unsigned wifi_sta_mode;
static uint8_t wifi_sta_record[WIFI_JOIN_BYTES];        /* the network iOS asked for, while it is joined */
static int wifi_sta_answered;           /* the join asked for was answered: joined */
static int wifi_sta_error;              /* why the last join did not come through (an errno) */
static int wifi_sta_lost;               /* why the last link ended (an errno); 0 when it was asked to */
static int wifi_flow_gone;              /* flow ring 2's delete completion: its status + 1; 0 none yet */
/*
 * Round 115. Boot 114: en0 had its address and Internet for a moment, then nothing more went out: 67 frames sent, 63
 * of them still waiting for their transmit completion six minutes later (the answers to at least 30 of them had
 * come), so the ring stayed full and the network let the silent station go (reason 4). Mode 24 had left host_cap at
 * 0, as brcmfmac does on the S9, together with the 255 receive buffers that had in fact made the difference.
 * malthiscode/ios-b1lte runs this same firmware (flags 0x30040007, flags2 0x40801001) with DHD's host_cap and as many
 * receive buffers, and gets every completion, the EAPOL frames' ones too, which ours never had. So mode 26 gives the
 * firmware DHD's host_cap; b2l_wifi_hostcap=0 leaves it out again.
 */
static uint32_t wifi_hostcap;
/* Mode 26: flow ring 2 is best effort (tid 0), not voice (7, rounds 97-114), and so are its frames. */
static unsigned wifi_tid = 7;
/* The tx (0) and rx (1) completion rings: items read since they were made (the next one's epoch), the next one's
 * index, looks that found it not all there yet, and how many were taken all the same. */
static uint32_t wifi_cpl_seq[2], wifi_cpl_at[2];
static unsigned wifi_cpl_torn[2], wifi_cpl_odd;
static uint32_t wifi_rx_posted;         /* the rx post ring's next item after the last join (0: none yet) */
extern int b2l_net_attach_wireless(const uint8_t address[6]);
extern int b2l_wifi_sta_start(const uint8_t address[6], const uint8_t *ssid, unsigned ssid_len, const uint8_t *pass,
    unsigned pass_len);
extern int b2l_wifi_sta_next(unsigned wait_ms, uint8_t ssid[32], unsigned *ssid_len, uint8_t pass[64],
    unsigned *pass_len, unsigned *flags);
extern int b2l_wifi_sta_pending(void);
extern int b2l_wifi_sta_cell_wanted(void);      /* round 182: the trial of Apple's direct link is asked for (b2l_wifi_cell.h) */
extern unsigned b2l_wifi_sta_cell_take(unsigned *channel, unsigned *seconds);
extern char b2l_wifi_country[3];                /* b2l_wifi_sta.c: the network's, zeroes until one said it */
extern void b2l_wifi_sta_done(int error);
extern void b2l_wifi_sta_country(const char country[2]);
extern void b2l_wifi_sta_heard_reset(void);
extern void b2l_wifi_sta_heard_add(const uint8_t bssid[6], const uint8_t *ssid, unsigned ssid_len, unsigned channel,
    int rssi, unsigned beacon, unsigned capability, const uint8_t *ies, unsigned ies_len);
extern void b2l_wifi_sta_joined(const uint8_t bssid[6], const uint8_t *ssid, unsigned ssid_len, unsigned channel,
    int rssi);
extern void b2l_wifi_sta_left(int error);
extern void b2l_wifi_sta_signal(int rssi, int noise, unsigned rate, unsigned sent, unsigned failed, unsigned heard_frames,
    const uint8_t *antennas, unsigned antennas_bytes);
extern void b2l_wifi_sta_gone(void);            /* round 144: wifi_sta_radio has ended, nobody answers any more */
/* Round 134 (bsd/net/b2l_wifi_sta.c, b2l_wifi_scan_plan.h): the channels and the time of the scan just taken; what
 * came of a scan with a list (1: once more, on every channel); a join of the station side's own, between its two
 * scans: 1 when somebody waits for the radio. */
#define WIFI_PLAN_MOST 32u
extern unsigned b2l_wifi_sta_scan_plan(uint16_t *chanspecs, unsigned most, unsigned *dwell_ms);
extern int b2l_wifi_sta_scan_planned(unsigned chanspecs, int refused, unsigned networks);
extern int b2l_wifi_sta_gives_way(void);
/* A scan asked for while a network is joined (b2l_wifi_air.h): asked, taken (its channels, its time on each, its name),
 * about to be sent, called off by who asked, over. */
extern int b2l_wifi_sta_air_wanted(void);
extern int b2l_wifi_sta_air_take(uint16_t *chanspecs, unsigned most, unsigned *dwell_ms, uint8_t ssid[32],
    unsigned *ssid_len, int *passive);
extern void b2l_wifi_sta_air_begun(void);
extern int b2l_wifi_sta_air_cut(void);
extern void b2l_wifi_sta_air_done(int what, unsigned networks);
extern void b2l_wifi_sta_ending(void);          /* the loop has ended; b2l_wifi_sta_left comes when the link is down */
/* Round 135: the channels the network a join names was last heard on (0: not heard), for the join's first pass. */
#define WIFI_JOIN_ON 4u
extern unsigned b2l_wifi_sta_heard_on(const uint8_t *ssid, unsigned ssid_len, uint16_t *chanspecs, unsigned most);
/* bsd/sys/errno.h's, for the station side */
#define WIFI_ENOENT 2
#define WIFI_EIO 5
#define WIFI_EOPNOTSUPP 45
#define WIFI_ECONNRESET 54
#define WIFI_ETIMEDOUT 60
#define WIFI_EAUTH 80
/* Mode 19: the board's CLM blob (bcmdhd_clm.blob) after the NVRAM in the
 * attachment (B2LFW003), pinned like the firmware; dhd_download_blob's chunk. */
#define WIFI_CLM_BYTES 29464u
#define WIFI_CLM_MAX_BYTES 65536u
#define WIFI_CLM_CHUNK 1400u
extern ppnum_t pmap_find_phys(pmap_t, addr64_t);
/* bcmmsgbuf.h sizes for IPC revision 7 (the default, not DHD_HTPUT_TUNABLES). */
static const struct { uint32_t offset; uint16_t items, size; } wifi_rings[5] = {
    { 0x00000, 64, 40 },        /* H2D control submission */
    { 0x01000, 512, 32 },       /* H2D rx post */
    { 0x05000, 64, 24 },        /* D2H control completion */
    { 0x06000, 1024, 24 },      /* D2H tx completion */
    { 0x0c000, 512, 40 },       /* D2H rx completion */
};
static uint8_t *wifi_host;      /* KMA_PERMANENT: never freed, never reused */
static uint64_t wifi_host_pa;
/* 4 while bus mastering is on: the guards then expect it on both sides. */
static uint32_t wifi_master;
static const uint8_t *wifi_firmware;
static const uint8_t *wifi_nvram;
static unsigned wifi_nvram_bytes;
static const uint8_t *wifi_clm;
static unsigned wifi_clm_bytes;
static const uint8_t *wifi_join;        /* mode 23: the private join record, read by the kernel only */
/* S10 port, mode 19: the control rings wrap (clmload is 22 ioctls). Every
 * completion is counted from the start (wifi_d2h_count, at the last look;
 * wifi_d2h_ring, the ring index then; wifi_d2h_parsed, how many were read),
 * an item's slot is its count modulo the ring. The buffers the firmware
 * holds are known (bit n: request id n), so none is posted twice. While
 * wifi_quick is set an ioctl is waited for only until its completion. */
static uint32_t wifi_d2h_count, wifi_d2h_ring, wifi_d2h_parsed, wifi_events_held, wifi_ioctls_held;
static int wifi_quick;
/*
 * Round 135. Boot 137, the fifth try with a car: the radio was iOS's 69 s after this file's work began (105 s after
 * the kernel started, 3 s after the car's Bluetooth), and the first thing done with it was this file's own join of
 * the private record's network, which from the car is too weak to answer: 26 s of the radio, while the car's
 * credentials came and went twice.
 *
 * wifi_home (boot argument b2l_wifi_home=1; without it 0): the private record's network is the kernel's own, asked
 * for when the radio is given to iOS and again whenever its link is lost, as in rounds 111 to 134. Without it the
 * kernel joins nothing by itself: iOS joins what its owner picks in Settings, and what it remembers.
 *
 * wifi_slow (b2l_wifi_slow=1; without it 0): the bring-up as it was written, one diagnostic mode at a time. Of
 * those 69 s, 52 were the 2 s every command's answer was watched for (26 commands), 6 a pause so that the log
 * reached the disk before the firmware ran, 2 the firmware left on its own, and 9 three more scans. In mode 26
 * without it (wifi_brisk): a command is waited for until its answer, as DHD does and as every command after the
 * bring-up already was; no pauses; one scan, the passive one, the radio's proof that it hears.
 */
static uint32_t wifi_home, wifi_slow;
static int wifi_brisk, wifi_quick_base;

/* Round 135: the kernel log has no times of its own; the moments that matter say theirs (ms since the kernel
 * started). */
static unsigned
wifi_ms(void)
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return (unsigned)(ns / 1000000u);
}
struct wifi_join_state;
static struct wifi_join_state *wifi_joining;
static void wifi_join_event(struct wifi_join_state *, const uint8_t *, unsigned);
static void wifi_join_flow_created(struct wifi_join_state *, unsigned);
extern void b2l_sha256(const void *, size_t, uint8_t[32]);
extern void read_frandom(void *, unsigned int);

/* The layout DHD's process_nvram_vars and download_nvram produce: printable
 * name=value entries, each ended by one NUL, then NUL padding whose last four
 * bytes are always zero. scripts/package-boot.py applies the same rule. */
static int
wifi_nvram_check(const uint8_t *p, unsigned n)
{
    unsigned entries = 0, start = 0, equals = 0, ended = 0;
    char type[16] = "?", rev[16] = "?";
    if (n < 8 || n > WIFI_NVRAM_MAX_BYTES || (n & 3) || p[n - 4] || p[n - 3] || p[n - 2] || p[n - 1])
        goto bad;
    for (unsigned i = 0; i < n; i++) {
        uint8_t c = p[i];
        if (ended) {
            if (c) goto bad;
            continue;
        }
        if (!c) {
            if (i == start) { ended = 1; continue; }
            if (equals <= start + 1) goto bad;
            entries++; start = i + 1; equals = 0;
            continue;
        }
        if (c < 0x20 || c > 0x7e) goto bad;
        if (c == '=' && !equals) equals = i + 1;
    }
    if (!entries) goto bad;
    for (unsigned i = 0; i < n && p[i]; ) {
        unsigned length = 0;
        while (p[i + length]) length++;
        const char *entry = (const char *)p + i;
        char *out = !strncmp(entry, "boardtype=", 10) ? type : !strncmp(entry, "boardrev=", 9) ? rev : NULL;
        if (out) {
            unsigned skip = out == type ? 10 : 9, copy = length - skip;
            if (copy > 15) copy = 15;
            memcpy(out, entry + skip, copy);
            out[copy] = 0;
        }
        i += length + 1;
    }
    wlog("private NVRAM input verified: bytes=%u entries=%u boardtype=%s boardrev=%s\n", n, entries, type, rev);
    return 0;
bad:
    wlog("private NVRAM input rejected: bytes=%u; not the DHD-processed layout\n", n);
    return -1;
}

static int
wifi_firmware_input(uint32_t mode)
{
    static const uint8_t expected[32] = {
        0x16,0x76,0xf4,0x6c,0xe5,0x6b,0x96,0xf5,0x8d,0xc7,0x0d,0xe0,0x8b,0xea,0xab,0x4a,
        0xb3,0x36,0x2e,0xe6,0xdd,0x75,0x14,0x65,0xa8,0xd6,0xa0,0x02,0x3c,0x3c,0x54,0xad
    };
    DTEntry dt;
    const void *prop;
    unsigned n;
    uint64_t range[2];
    uint8_t digest[32];
    const boot_args *args = (const boot_args *)PE_state.bootArgs;
    static const uint8_t expected_clm[32] = {
        0x5e,0x55,0x20,0xcc,0x65,0x59,0x91,0x92,0x3b,0x7c,0x88,0xc8,0x5c,0x2c,0x02,0x7d,
        0x22,0xb0,0x46,0x2d,0xc6,0xa3,0xbf,0xd8,0xfd,0x19,0x1c,0xbe,0xfa,0xe3,0x33,0x00
    };
    wifi_firmware = NULL;
    wifi_nvram = NULL;
    wifi_nvram_bytes = 0;
    wifi_clm = NULL;
    wifi_clm_bytes = 0;
    wifi_join = NULL;
    if (!args || SecureDTLookupEntry(NULL, "/chosen", &dt) != kSuccess ||
        SecureDTGetProperty(dt, "b2l,wifi-firmware", &prop, &n) != kSuccess || n != sizeof(range)) return -1;
    memcpy(range, prop, sizeof(range));
    /* The firmware alone (B2LFW001), followed by the NVRAM (B2LFW002), and
     * then perhaps the board's CLM blob (B2LFW003), which is known by its size
     * and its pinned SHA-256 at the end. */
    if (range[1] < WIFI_FIRMWARE_BYTES ||
        range[1] - WIFI_FIRMWARE_BYTES > WIFI_NVRAM_MAX_BYTES + WIFI_CLM_MAX_BYTES + WIFI_JOIN_BYTES ||
        ((range[1] - WIFI_FIRMWARE_BYTES) & 3) || (range[0] & 4095) ||
        range[0] < args->physBase || range[0] > args->topOfKernelData ||
        range[1] > args->topOfKernelData - range[0]) return -1;
    const uint8_t *data = (const uint8_t *)ml_static_ptovirt(range[0]);
    if (!data) return -1;
    b2l_sha256(data, WIFI_FIRMWARE_BYTES, digest);
    if (memcmp(digest, expected, sizeof(expected))) return -1;
    unsigned nvram = (unsigned)(range[1] - WIFI_FIRMWARE_BYTES), clm = 0;
    /* Mode 23: the join record ends the attachment: "B2LJOIN1", the lengths,
     * then the first 16 bytes of the SHA-256 of its first 112. */
    const uint8_t *join = data + range[1] - WIFI_JOIN_BYTES;
    if (nvram >= WIFI_CLM_BYTES + WIFI_JOIN_BYTES + 8 && !memcmp(join, "B2LJOIN1", 8)) {
        b2l_sha256(join, 112, digest);
        if (memcmp(digest, join + 112, 16) || join[8] < 1 || join[8] > 32 || join[9] < 8 || join[9] > 64) return -1;
        nvram -= WIFI_JOIN_BYTES;
    } else {
        join = NULL;
    }
    if (nvram >= WIFI_CLM_BYTES + 8) {
        b2l_sha256(data + WIFI_FIRMWARE_BYTES + nvram - WIFI_CLM_BYTES, WIFI_CLM_BYTES, digest);
        if (!memcmp(digest, expected_clm, sizeof(expected_clm))) clm = WIFI_CLM_BYTES;
        nvram -= clm;
    }
    if (nvram > WIFI_NVRAM_MAX_BYTES) return -1;
    if (mode >= 11 && wifi_nvram_check(data + WIFI_FIRMWARE_BYTES, nvram)) return -1;
    wifi_firmware = data;
    wlog("private firmware input verified: bytes=%u SHA-256 pinned; no filesystem access\n", WIFI_FIRMWARE_BYTES);
    if (mode >= 11) {
        wifi_nvram = data + WIFI_FIRMWARE_BYTES;
        wifi_nvram_bytes = nvram;
    }
    if (clm) {
        wifi_clm = data + WIFI_FIRMWARE_BYTES + nvram;
        wifi_clm_bytes = clm;
        wlog("private CLM blob verified: bytes=%u SHA-256 pinned\n", clm);
    }
    if (join && clm) {
        wifi_join = join;
        wlog("private join record verified (a network to join; its name and password are never logged)\n");
        /* Boot 95: the network was not heard although the phone was near its
         * router. Two verdicts about the name, never the name: bytes outside
         * ASCII (an editor's encoding may differ from the router's) and
         * spaces at either end. */
        unsigned high = 0, ends = join[12] == ' ' || join[12 + join[8] - 1] == ' ';
        for (unsigned i = 0; i < join[8]; i++) high |= join[12 + i] >= 0x80;
        wlog("private join record: the name has %s, %s\n", high ? "bytes outside ASCII" : "only ASCII",
            ends ? "a space at an end" : "no space at either end");
    }
    return 0;
}

struct wifi_region {
    vm_offset_t physical, mapped;
    vm_size_t size;
};

static uint32_t
wifi_read(const struct wifi_region *region, unsigned offset)
{
    return *(volatile const uint32_t *)(region->mapped + offset);
}

static void
wifi_write(const struct wifi_region *region, unsigned offset, uint32_t value)
{
    *(volatile uint32_t *)(region->mapped + offset) = value;
    __asm__ volatile ("dsb sy" ::: "memory");
}

#define WIFI_PINS_PERIC0 0x10430000ul
extern void b2l_pins_rmw(volatile uint32_t *reg, uint32_t mask, uint32_t value);

/* Change and restore only owned bits, preserving every other pin and PMU bit.
 * An all-ones register is not used as the input to a read-modify-write. */
static int
wifi_bits(const struct wifi_region *region, unsigned offset, uint32_t mask, uint32_t value)
{
    uint32_t before = wifi_read(region, offset);
    if (before == UINT32_MAX) {
        wlog("bits invalid read pa=%#lx off=%#x mask=%#x\n",
            (unsigned long)region->physical, offset, mask);
        return -1;
    }
    uint32_t after = (before & ~mask) | (value & mask);
    /* GPG0 has the sensor hub's pin beside the chip's power: both change it under one lock (bsd/dev/b2l_shub.c). */
    if (after != before && region->physical == WIFI_PINS_PERIC0) {
        b2l_pins_rmw((volatile uint32_t *)(region->mapped + offset), mask, value);
    } else if (after != before) wifi_write(region, offset, after);
    uint32_t checked = wifi_read(region, offset);
    if (checked != UINT32_MAX && (checked & mask) == (value & mask)) return 0;
    wlog("bits mismatch pa=%#lx off=%#x mask=%#x before=%#x got=%#x want=%#x\n",
        (unsigned long)region->physical, offset, mask, before, checked, value & mask);
    return -1;
}

static int
wifi_restore_bits(const struct wifi_region *region, unsigned offset, uint32_t mask, uint32_t value)
{
    for (unsigned attempt = 0; attempt < 3; attempt++) {
        if (!wifi_bits(region, offset, mask, value)) return 0;
        delay_for_interval(1, NSEC_PER_MSEC);
    }
    return -1;
}

/* Samsung writes this channel-zero profile without checking its readback.
 * Epoch 53 measured 0x1d02 -> write 0x1d0c -> read 0x1d04 on this board.
 * Preserve that exact vendor write; accept only the exact observed exception,
 * not a general waiver for bit 3 or a claim that the bit is read-only. */
static int
wifi_phy_sysreg_profile(const struct wifi_region *sysreg)
{
    uint32_t before = wifi_read(sysreg, 0x1050);
    if (before == UINT32_MAX) {
        wlog("PHY SYSREG profile invalid initial read\n");
        return -1;
    }
    uint32_t next = (before & ~0xfeu) | 0x0cu;
    if (next != before) wifi_write(sysreg, 0x1050, next);
    uint32_t checked = wifi_read(sysreg, 0x1050);
    if (checked != UINT32_MAX && (checked & 0xfeu) == 0x0c) return 0;
    if (before == 0x1d02 && next == 0x1d0c && checked == 0x1d04) {
        wlog("PHY SYSREG profile: observed board readback before=%#x wrote=%#x got=%#x\n",
            before, next, checked);
        return 0;
    }
    wlog("PHY SYSREG profile mismatch before=%#x wrote=%#x got=%#x mask=0xfe want=0xc\n",
        before, next, checked);
    return -1;
}

/* PCI configuration control is in the low half-word. Write zero to status
 * bits in the high half, and to PME_Status (W1C) in the PMCSR low half. */
static int
wifi_control16(const struct wifi_region *dbi, unsigned off, uint32_t mask, uint32_t value)
{
    uint32_t before = wifi_read(dbi, off);
    if (before == UINT32_MAX) return -1;
    uint32_t next = ((before & 0xffffu) & ~mask) | (value & mask);
    if (off == 0x44) next &= ~0x8000u;
    wifi_write(dbi, off, next);
    uint32_t checked = wifi_read(dbi, off);
    if (checked != UINT32_MAX && (checked & mask) == (value & mask)) return 0;
    wlog("PCI control mismatch off=%#x mask=%#x before=%#x got=%#x want=%#x\n",
        off, mask, before, checked, value & mask);
    return -1;
}

static int
wifi_reset_pulse(const struct wifi_region *elbi, unsigned off, unsigned final_us)
{
    wifi_write(elbi, off, 1); delay(10);
    wifi_write(elbi, off, 0); delay(10);
    wifi_write(elbi, off, 1); delay(final_us);
    uint32_t value = wifi_read(elbi, off);
    if (value == 1) return 0;
    wlog("reset pulse mismatch off=%#x got=%#x want=1\n", off, value);
    return -1;
}

static int
wifi_atu_enable(const struct wifi_region *dbi, unsigned index)
{
    uint32_t control = 0;
    wifi_write(dbi, 0x908, 0x80000000);
    for (unsigned attempt = 0; attempt < 5; attempt++) {
        control = wifi_read(dbi, 0x908);
        if (control == 0x80000000) return 0;
        if (control == UINT32_MAX) break;
        delay_for_interval(9, NSEC_PER_MSEC);
    }
    wlog("ATU%u enable failed: readback=%#x\n", index, control);
    return -1;
}

static int
wifi_cfg_ready(struct wifi_region *regions, uint64_t deadline)
{
    const struct wifi_region *elbi = &regions[4], *dbi = &regions[8];
    uint32_t link = wifi_read(elbi, 0x74), status = wifi_read(dbi, 0x80);
    uint32_t command = wifi_read(dbi, 0x04), viewport = wifi_read(dbi, 0x900);
    if (mach_absolute_time() >= deadline || link == UINT32_MAX ||
        (link & 31u) < 0x0d || (link & 31u) > 0x14 || status == UINT32_MAX ||
        ((status >> 16) & 15u) != 1 || ((status >> 20) & 63u) != 1 ||
        command == UINT32_MAX || (command & 0x147u) != (2u | wifi_master) || viewport != 1) return 0;
    return wifi_read(dbi, 0x908) == 0x80000000;
}

static int
wifi_cfg_write_checked(struct wifi_region *regions, unsigned offset, uint32_t value,
    uint64_t deadline)
{
    if (!wifi_cfg_ready(regions, deadline)) return -1;
    const struct wifi_region *cfg = &regions[9];
    wifi_write(cfg, 0x2000 + offset, value);
    if (!wifi_cfg_ready(regions, deadline)) return -1;
    uint32_t checked = wifi_read(cfg, 0x2000 + offset);
    if (checked == value) return 0;
    wlog("BAR0 config mismatch off=%#x got=%#x want=%#x\n", offset, checked, value);
    return -1;
}

static int
wifi_ep_memory_command(struct wifi_region *regions, uint32_t value, uint64_t deadline)
{
    if (!wifi_cfg_ready(regions, deadline)) return -1;
    const struct wifi_region *cfg = &regions[9];
    uint32_t before = wifi_read(cfg, 0x2004);
    if (before == UINT32_MAX || (value != 0 && value != 2)) return -1;
    value |= wifi_master;   /* S10 port, mode 13: bus mastering stays as it was set */
    wifi_write(cfg, 0x2004, ((before & 0xffffu) & ~7u) | value);
    if (!wifi_cfg_ready(regions, deadline)) return -1;
    uint32_t checked = wifi_read(cfg, 0x2004);
    if (checked != UINT32_MAX && (checked & 7u) == value) return 0;
    wlog("BAR0 memory command mismatch got=%#x want=%#x; %s\n", checked, value,
        wifi_master ? "bus mastering was on (mode 13)" : "BME never requested");
    return -1;
}

static int
wifi_cfg_restore(struct wifi_region *regions, unsigned offset, uint32_t value)
{
    for (unsigned attempt = 0; attempt < 3; attempt++) {
        if (!wifi_cfg_write_checked(regions, offset, value, UINT64_MAX)) return 0;
        delay_for_interval(1, NSEC_PER_MSEC);
    }
    return -1;
}

/*
 * Round 174: with a link served (b2l_wifi_light) what the guard below proves holds for a millisecond: this thread alone moves the window,
 * and the chip is put to sleep by wifi_nap, which ends it. Until then a guard is one read, of whether the PCIe link is up, not fourteen,
 * four of them across it, and the window is moved as DHD moves it, with one write and its reading back. A pass with frames both ways
 * read 318 registers and wrote 44 for the dozen it is about; now 36 and 8, and a look at a link where nothing moves 18, not 31
 * (counted in tests/test_wifi_gen1.py). b2l_wifi_light=0 has the whole guard each time, as before.
 */
static uint32_t wifi_proved;            /* where the window is, its lowest bit set; 0: nothing is proved */
static uint64_t wifi_proved_until;

static int
wifi_link_up(const struct wifi_region *regions)
{
    const uint32_t link = wifi_read(&regions[4], 0x74);
    return link != UINT32_MAX && (link & 31u) >= 0x0d && (link & 31u) <= 0x14;
}

static int
wifi_bar_ready(struct wifi_region *regions, uint32_t window, uint64_t deadline)
{
    const struct wifi_region *dbi = &regions[8], *cfg = &regions[9];
    if (wifi_proved && wifi_serving && mach_absolute_time() < wifi_proved_until)
        return wifi_proved == (window | 1u) && wifi_link_up(regions) && mach_absolute_time() < deadline;
    wifi_proved = 0;
    if (wifi_bits(dbi, 0x900, UINT32_MAX, 0)) return 0;
    uint32_t control = wifi_read(dbi, 0x908);
    if (wifi_bits(dbi, 0x900, UINT32_MAX, 1) || control != 0x80000000 ||
        !wifi_cfg_ready(regions, deadline) || (wifi_read(cfg, 0x2004) & 7u) != (2u | wifi_master) ||
        wifi_read(cfg, 0x2010) != 0x14400004 || wifi_read(cfg, 0x2014) != 0) return 0;
    const uint32_t at = wifi_read(cfg, 0x2080);
    if (wifi_serving && wifi_light && !(at & 4095u)) {
        wifi_proved = at | 1u;                  /* (all of it holds wherever the window is: wifi_bp_window moves it) */
        clock_interval_to_deadline(1, NSEC_PER_MSEC, &wifi_proved_until);
    }
    return at == window;
}

static int
wifi_erom_capture(struct wifi_region *regions, unsigned *captured_words, unsigned *target_signature)
{
    /* aidmp.h puts ER_REMAPCONTROL at 0xe00. Never read it or later registers.
     * An exact ER_END|ER_VALID (0xf) terminates only at a tagged-entry boundary;
     * 64-bit address/size extensions are untagged data and may also equal 0xf. */
    unsigned state = 0, size_follows = 0;
    /* Host-validated epoch58 witnesses for just the two fixed probe targets.
     * This is an additional device guard, not a general EROM decoder. */
    static const struct { unsigned off; uint32_t value; } witnesses[] = {
        { 0x44, 0x4bf83e01 }, { 0x48, 0x0f084411 }, { 0x50, 0x18002005 },
        { 0x68, 0x181020c5 }, { 0x70, 0x4bf83c01 }, { 0x74, 0x40084411 },
        { 0x7c, 0x18003005 }, { 0xa0, 0x181030c5 },
    };
    *captured_words = *target_signature = 0;
    uint64_t deadline;
    clock_interval_to_deadline(100, NSEC_PER_MSEC, &deadline);
    wlog("EROM capture begin: measured page=0x18111000, max=896 words, 100 ms; descriptors not followed\n");
    for (unsigned i = 0; i < 896; i++) {
        if (!wifi_bar_ready(regions, 0x18111000, deadline)) {
            wlog("EROM capture stopped: guard/deadline before word=%u state=%u\n", i, state);
            return -1;
        }
        uint32_t word = wifi_read(&regions[10], i * 4);
        *captured_words = i + 1;
        wlog("EROM +%#x raw=%#x\n", i * 4, word);
        if (word == UINT32_MAX) {
            wlog("EROM capture stopped: invalid all-ones word=%u\n", i);
            return -1;
        }
        for (unsigned n = 0; n < sizeof(witnesses) / sizeof(witnesses[0]); n++) {
            if (i * 4 == witnesses[n].off && word == witnesses[n].value)
                *target_signature |= 1u << n;
        }
        if (state == 0) {
            if (word == 0x0f) {
                wlog("EROM capture complete: words=%u; raw table only, no core access\n", i + 1);
                return 0;
            }
            if ((word & 1u) && (word & 6u) == 4) {
                size_follows = (word & 0x30u) == 0x30u;
                if (word & 8u) state = 1; /* 64-bit address high word. */
                else if (size_follows) state = 2;
            }
        } else if (state == 1) state = size_follows ? 2 : 0;
        else if (state == 2) state = (word & 8u) ? 3 : 0; /* Optional high size. */
        else state = 0;
    }
    wlog("EROM capture stopped: 896-word bound reached without terminator\n");
    return -1;
}

static int
wifi_backplane_window(struct wifi_region *regions, uint32_t window, uint64_t deadline)
{
    return wifi_ep_memory_command(regions, 0, deadline) ||
        wifi_cfg_write_checked(regions, 0x80, window, deadline) ||
        wifi_ep_memory_command(regions, 2, deadline) ? -1 : 0;
}

static int
wifi_core_snapshot(struct wifi_region *regions, uint32_t *r4_cap, unsigned *r4_halted)
{
    const struct wifi_region *bar = &regions[10];
    static const uint32_t wrappers[] = { 0x18103000, 0x18102000 };
    static const unsigned offsets[] = { 0x408, 0x500, 0x800 };
    uint32_t values[2][3] = { { 0 } };
    *r4_cap = *r4_halted = 0;
    uint64_t deadline;
    clock_interval_to_deadline(100, NSEC_PER_MSEC, &deadline);
    wlog("core snapshot begin: measured PCIe2/R4 wrappers; no core clock/reset writes\n");
    for (unsigned core = 0; core < 2; core++) {
        if (wifi_backplane_window(regions, wrappers[core], deadline)) return -1;
        for (unsigned i = 0; i < 3; i++) {
            if (!wifi_bar_ready(regions, wrappers[core], deadline)) return -1;
            values[core][i] = wifi_read(bar, offsets[i]);
            wlog("core wrapper=%#x +%#x raw=%#x\n", wrappers[core], offsets[i], values[core][i]);
            if (values[core][i] == UINT32_MAX) return -1;
        }
    }
    /* Broadcom ai_iscoreup: CLOCK_EN set, FGC clear, RESET clear. The R4
     * CPUHALT flag is reported only, never modified in this checkpoint. */
    unsigned r4_up = (values[1][0] & 3u) == 1 && !(values[1][2] & 1u);
    wlog("R4 state: up=%u CPUHALT=%u; no clock/reset changes\n", r4_up, (values[1][0] >> 5) & 1u);
    if (r4_up) {
        if (wifi_backplane_window(regions, 0x18002000, deadline) ||
            !wifi_bar_ready(regions, 0x18002000, deadline)) return -1;
        uint32_t cap = wifi_read(bar, 4); /* sbhndarm.h: corecapabilities. */
        wlog("R4 core capabilities=%#x; bank indices and RAM untouched\n", cap);
        if (cap == UINT32_MAX) return -1;
        *r4_cap = cap;
        *r4_halted = !!(values[1][0] & 0x20u);
    } else wlog("R4 capabilities skipped: core-up prerequisites absent\n");
    wlog("core snapshot complete: wrappers=2 R4_capabilities=%s; no chip writes or firmware\n",
        r4_up ? "read" : "skipped");
    return 0;
}

static int
wifi_tcm_index(struct wifi_region *regions, uint32_t index, uint64_t deadline)
{
    if (!wifi_bar_ready(regions, 0x18002000, deadline)) return -1;
    wifi_write(&regions[10], 0x40, index);
    if (!wifi_bar_ready(regions, 0x18002000, deadline)) return -1;
    return wifi_read(&regions[10], 0x40) == index ? 0 : -1;
}

static int
wifi_tcm_inventory(struct wifi_region *regions, int *restore_failed, unsigned *measured_profile)
{
    const struct wifi_region *bar = &regions[10];
    uint32_t original = 0, bytes = 0;
    unsigned read_banks = 0;
    int changed = 0, restored = 1, result = -1;
    unsigned matches = 1;
    *measured_profile = 0;
    uint64_t deadline;
    /* Only the measured capability word is admitted by the caller: 5 TCMA
     * and 8 TCMB banks. si_tcm_size selects BANKIDX then reads BANKINFO.
     * We never reset/clock the core, write BANKPDA, or access TCM contents. */
    clock_interval_to_deadline(100, NSEC_PER_MSEC, &deadline);
    if (!wifi_bar_ready(regions, 0x18002000, deadline)) goto out;
    original = wifi_read(bar, 0x40);
    if (original >= 13) {
        wlog("TCM inventory skipped: original BANKIDX=%#x outside measured 13 banks\n", original);
        goto out;
    }
    wlog("TCM inventory begin: TCMA=5 TCMB=8 original_BANKIDX=%u; selector writes only\n", original);
    for (unsigned bank = 0; bank < 13; bank++) {
        /* Mark owned before attempting a posted write, including lost writes. */
        changed = 1;
        if (wifi_tcm_index(regions, bank, deadline) ||
            !wifi_bar_ready(regions, 0x18002000, deadline)) goto out;
        uint32_t info = wifi_read(bar, 0x44);
        if (info == UINT32_MAX) goto out;
        if (info != (bank == 4 ? 0x88c07u : 0x108c0fu)) matches = 0;
        uint32_t size = ((info & 0x7fu) + 1u) * ((info & 0x200u) ? 1024u : 8192u);
        bytes += size;
        read_banks++;
        wlog("TCM bank=%u info=%#x bytes=%u; no RAM access\n", bank, info, size);
    }
    result = 0;
out:
    if (changed) {
        restored = 0;
        /* A separate bounded cleanup budget still checks live link/BAR state.
         * Loss of access forbids further chip writes; parent powers down. */
        clock_interval_to_deadline(100, NSEC_PER_MSEC, &deadline);
        for (unsigned attempt = 0; attempt < 3; attempt++) {
            if (!wifi_tcm_index(regions, original, deadline)) {
                restored = 1; break;
            }
            delay_for_interval(1, NSEC_PER_MSEC);
        }
    }
    if (!restored) *restore_failed = -1;
    if (!result && restored && matches && bytes == 0x190000) *measured_profile = 1;
    wlog("TCM inventory end: stage=%s banks=%u bytes=%u selector_restore=%s; no RAM/firmware\n",
        result ? "incomplete" : "complete", read_banks, bytes,
        changed ? (restored ? "verified" : "FAILED") : "unchanged");
    return result || !restored ? -1 : 0;
}

static int
wifi_firmware_halted(struct wifi_region *regions, uint64_t deadline)
{
    if (wifi_backplane_window(regions, 0x18102000, deadline) ||
        !wifi_bar_ready(regions, 0x18102000, deadline)) return 0;
    uint32_t io = wifi_read(&regions[10], 0x408);
    if (!wifi_bar_ready(regions, 0x18102000, deadline)) return 0;
    uint32_t reset = wifi_read(&regions[10], 0x800);
    return io != UINT32_MAX && reset != UINT32_MAX && (io & 0x23u) == 0x21u && !(reset & 1u);
}

static uint32_t
wifi_firmware_word(unsigned at)
{
    return (uint32_t)wifi_firmware[at] | (uint32_t)wifi_firmware[at+1] << 8 |
        (uint32_t)wifi_firmware[at+2] << 16 | (uint32_t)wifi_firmware[at+3] << 24;
}

static int
wifi_firmware_download(struct wifi_region *regions)
{
    uint64_t deadline;
    unsigned verified = 0;
    /* DHD uses base0x170000 and TCM0x190000 on this exact measured profile.
     * Only this pinned image is written. No reset vector at zero, NVRAM,
     * RAM-size token, DMA, IRQ or CPUHALT release is programmed. */
    clock_interval_to_deadline(5000, NSEC_PER_MSEC, &deadline);
    wlog("firmware download begin: base=0x170000 bytes=%u; 5 s bound, R4 halted, DMA off\n", WIFI_FIRMWARE_BYTES);
    for (unsigned page = 0; page < WIFI_FIRMWARE_BYTES; page += 4096) {
        uint32_t window = 0x170000 + page;
        unsigned length = WIFI_FIRMWARE_BYTES - page;
        if (length > 4096) length = 4096;
        if (!wifi_firmware_halted(regions, deadline) ||
            wifi_backplane_window(regions, window, deadline)) goto stopped;
        for (unsigned chunk = 0; chunk < length; chunk += 64) {
            unsigned end = chunk + 64;
            if (end > length) end = length;
            if (!wifi_bar_ready(regions, window, deadline)) goto stopped;
            for (unsigned off = chunk; off < end; off += 4)
                wifi_write(&regions[10], off, wifi_firmware_word(page + off));
            if (!wifi_bar_ready(regions, window, deadline)) goto stopped;
            for (unsigned off = chunk; off < end; off += 4) {
                if (wifi_read(&regions[10], off) != wifi_firmware_word(page + off)) goto stopped;
                verified += 4;
            }
        }
    }
    if (!wifi_firmware_halted(regions, deadline)) goto stopped;
    wlog("firmware download complete: bytes=%u readback=verified R4=halted; execution/NVRAM/DMA/IRQs disabled\n", verified);
    return 0;
stopped:
    wlog("firmware download stopped: verified_bytes=%u; no further RAM writes or firmware execution\n", verified);
    return -1;
}

/* S10 port, mode 11. One backplane word through BAR0's 4 KiB window, moved
 * only when needed; every access is bracketed by the same link/BAR guard. */
static int
wifi_bp_window(struct wifi_region *regions, uint32_t address, uint64_t deadline)
{
    uint32_t window = address & ~4095u;
    if (wifi_bar_ready(regions, window, deadline)) return 0;
    if (wifi_proved && mach_absolute_time() < deadline && wifi_link_up(regions)) {
        wifi_write(&regions[9], 0x2080, window);
        if (wifi_read(&regions[9], 0x2080) == window) {
            wifi_proved = window | 1u;
            return 0;
        }
    }
    wifi_proved = 0;
    return wifi_backplane_window(regions, window, deadline) || !wifi_bar_ready(regions, window, deadline) ? -1 : 0;
}

static int
wifi_bp_read(struct wifi_region *regions, uint32_t address, uint32_t *value, uint64_t deadline)
{
    if (wifi_bp_window(regions, address, deadline)) return -1;
    *value = wifi_read(&regions[10], address & 4095u);
    return wifi_bar_ready(regions, address & ~4095u, deadline) ? 0 : -1;
}

static int
wifi_bp_write(struct wifi_region *regions, uint32_t address, uint32_t value, uint64_t deadline)
{
    if (wifi_bp_window(regions, address, deadline)) return -1;
    wifi_write(&regions[10], address & 4095u, value);
    return wifi_bar_ready(regions, address & ~4095u, deadline) ? 0 : -1;
}

static uint32_t
wifi_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* Word-aligned bytes into dongle RAM, each word read back. */
static int
wifi_bp_block(struct wifi_region *regions, uint32_t address, const uint8_t *data, unsigned bytes, uint64_t deadline)
{
    for (unsigned at = 0; at < bytes; at += 4) {
        uint32_t word = wifi_le32(data + at), got = 0;
        if (wifi_bp_write(regions, address + at, word, deadline) ||
            wifi_bp_read(regions, address + at, &got, deadline) || got != word) {
            wlog("RAM write stopped at %#x: got=%#x want=%#x\n", address + at, got, word);
            return -1;
        }
    }
    return 0;
}

/* aiutils.c _ai_core_reset on the R4's only wrapper (one master wrapper, so
 * no second one): each step waits up to 300 us for resetstatus to clear. */
static int
wifi_r4_idle(struct wifi_region *regions, uint64_t deadline)
{
    uint32_t status = 0;
    for (unsigned i = 0; i < 30; i++) {
        if (wifi_bp_read(regions, WIFI_R4_WRAPPER + 0x804, &status, deadline)) return -1;
        if (!status) return 0;
        delay(10);
    }
    wlog("R4 wrapper resetstatus stays %#x\n", status);
    return -1;
}

static int
wifi_r4_reset(struct wifi_region *regions, uint32_t bits, uint64_t deadline)
{
    uint32_t value = 0;
    if (wifi_r4_idle(regions, deadline) ||
        wifi_bp_write(regions, WIFI_R4_WRAPPER + 0x800, 1, deadline)) return -1;
    delay(10);
    if (wifi_r4_idle(regions, deadline) ||
        wifi_bp_write(regions, WIFI_R4_WRAPPER + 0x408, bits | 3u, deadline) ||
        wifi_bp_read(regions, WIFI_R4_WRAPPER + 0x408, &value, deadline) ||
        wifi_r4_idle(regions, deadline)) return -1;
    for (unsigned attempt = 0;; attempt++) {
        if (wifi_bp_read(regions, WIFI_R4_WRAPPER + 0x800, &value, deadline)) return -1;
        if (!value) break;
        if (attempt == 9 || wifi_r4_idle(regions, deadline) ||
            wifi_bp_write(regions, WIFI_R4_WRAPPER + 0x800, 0, deadline) ||
            wifi_r4_idle(regions, deadline)) return -1;
    }
    if (wifi_bp_write(regions, WIFI_R4_WRAPPER + 0x408, bits | 1u, deadline) ||
        wifi_bp_read(regions, WIFI_R4_WRAPPER + 0x408, &value, deadline)) return -1;
    delay(10);
    if ((value & 0x23u) == (bits | 1u)) return 0;
    wlog("R4 wrapper ioctrl=%#x after reset, want %#x\n", value, bits | 1u);
    return -1;
}

/* A NUL-terminated firmware string (assert file/expression), at most 95 bytes. */
static void
wifi_log_string(struct wifi_region *regions, const char *what, uint32_t address, uint64_t deadline)
{
    char text[96];
    unsigned length = 0;
    if (address < WIFI_RAM_BASE || address >= WIFI_RAM_END - 96) return;
    for (uint32_t at = address & ~3u; length < sizeof(text) - 1; at += 4) {
        uint32_t word;
        if (wifi_bp_read(regions, at, &word, deadline)) break;
        for (unsigned b = 0; b < 4 && length < sizeof(text) - 1; b++) {
            if (at + b < address) continue;
            char c = (char)(word >> (8 * b));
            if (!c) goto done;
            text[length++] = c >= 0x20 && c <= 0x7e ? c : '.';
        }
    }
done:
    text[length] = 0;
    wlog("firmware %s: %s\n", what, text);
}

static int
wifi_hex_digit(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

/* S10 port: an address the firmware prints (bcm_ether_ntoa, xx:xx:xx:xx:xx:xx)
 * never reaches the log; from mode 17 on the console can name networks. */
static void
wifi_mask_addresses(char *s, unsigned n)
{
    for (unsigned k = 0; k + 17 <= n; k++) {
        int match = 1;
        for (unsigned p = 0; match && p < 17; p++) match = p % 3 == 2 ? s[k + p] == ':' : wifi_hex_digit(s[k + p]);
        if (!match) continue;
        for (unsigned p = 0; p < 17; p++)
            if (p % 3 != 2) s[k + p] = 'x';
        k += 16;
    }
}

/* The text before the console's write index, one log line per firmware line;
 * from *last on (mode 12's second read), at most 4 KiB. *last becomes the index. */
static void
wifi_log_console(struct wifi_region *regions, uint32_t console, uint64_t deadline, uint32_t *last)
{
    static char text[4096 + 4];
    uint32_t buffer = 0, size = 0, index = 0;
    if (console < WIFI_RAM_BASE || console > WIFI_RAM_END - 32 ||
        wifi_bp_read(regions, console + 8, &buffer, deadline) ||
        wifi_bp_read(regions, console + 12, &size, deadline) ||
        wifi_bp_read(regions, console + 16, &index, deadline)) {
        wlog("console structure at %#x unreadable\n", console);
        return;
    }
    wlog("console at %#x: buffer=%#x size=%u index=%u\n", console, buffer, size, index);
    if (buffer < WIFI_RAM_BASE || size == 0 || size > 0x10000 || buffer > WIFI_RAM_END - size || index > size) {
        wlog("console buffer outside RAM or index beyond it; text not read\n");
        return;
    }
    unsigned count = index > 4096 ? 4096 : index, from = index - count, length = 0;
    if (*last <= index && *last > from) from = *last;
    if (*last == index && index != 0) {
        wlog("console: no new text since index %u\n", index);
        return;
    }
    *last = index;
    for (uint32_t at = (buffer + from) & ~3u; at < buffer + index; at += 4) {
        uint32_t word;
        if (wifi_bp_read(regions, at, &word, deadline)) {
            wlog("console read stopped at %#x\n", at);
            break;
        }
        for (unsigned b = 0; b < 4; b++) {
            if (at + b < buffer + from || at + b >= buffer + index) continue;
            text[length++] = (char)(word >> (8 * b));
        }
    }
    unsigned lines = 0, start = 0;
    for (unsigned i = 0; i <= length && lines < 120; i++) {
        if (i < length && text[i] != '\n' && i - start < 160) continue;
        char saved = text[i];
        text[i] = 0;
        for (unsigned j = start; j < i; j++) {
            if (text[j] == '\r') text[j] = ' ';
            else if (text[j] < 0x20 || text[j] > 0x7e) text[j] = '.';
        }
        wifi_mask_addresses(text + start, i - start);
        if (i > start) {
            wlog("console: %s\n", text + start);
            lines++;
        }
        text[i] = saved;
        start = i < length && text[i] == '\n' ? i + 1 : i;
    }
    wlog("console end: bytes=%u lines=%u\n", length, lines);
}

static int
wifi_in_ram(uint32_t address, uint32_t bytes)
{
    return !(address & 3u) && address >= WIFI_RAM_BASE && address <= WIFI_RAM_END - bytes;
}

/*
 * S10 port, mode 12, read only: what the running firmware set up for the
 * host (bcmpcie.h): the whole pciedev_shared_t (32 words, IPC revision 7),
 * its ring_info_t (19 words), the five common rings' ring_mem_t and the
 * read/write indices of those rings in dongle memory, and the two mailbox
 * data words. This is what Linux DHD reads in dhdpcie_readshared before it
 * sets up any ring; nothing is written.
 */
static void
wifi_log_rings(struct wifi_region *regions, uint32_t shared, uint64_t deadline)
{
    static const struct { uint32_t bit; const char *name; } names[] = {
        { 0x100, "assert_built" }, { 0x200, "assert" }, { 0x400, "trap" }, { 0x8000, "evt_seqnum" },
        { 0x10000, "dma_index" }, { 0x20000, "d2h_sync_seqnum" }, { 0x40000, "d2h_sync_xorcsum" },
        { 0x80000, "idle_flow_ring" }, { 0x100000, "2byte_indices" }, { 0x200000, "fatal_logbuf" },
        { 0x400000, "idma" }, { 0x800000, "msi_multi" }, { 0x1000000, "ifrm" }, { 0x2000000, "use_mailbox" },
        { 0x4000000, "mfgbuild" }, { 0x8000000, "timestamp_db0" }, { 0x10000000, "hostrdy" },
        { 0x20000000, "no_oob_dw" }, { 0x40000000, "inband_ds" }, { 0x80000000u, "dar" },
    };
    uint32_t w[32], info[19], mem[5][4], value;
    char text[320];
    unsigned length = 0;
    if (!wifi_in_ram(shared, sizeof(w))) {
        wlog("rings: shared area at %#x too close to the end of RAM\n", shared);
        return;
    }
    for (unsigned i = 0; i < 32; i++) {
        if (wifi_bp_read(regions, shared + 4 * i, &w[i], deadline)) {
            wlog("rings: shared word %u unreadable\n", i);
            return;
        }
    }
    text[0] = 0;
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]) && length < sizeof(text) - 24; i++) {
        if (w[0] & names[i].bit) {
            int n = snprintf(text + length, sizeof(text) - length, " %s", names[i].name);
            if (n > 0) length += (unsigned)n;
        }
    }
    wlog("shared flags %#x (IPC revision %u):%s\n", w[0], w[0] & 0xffu, length ? text : " none");
    wlog("shared: lfrag_pkts=%u max_host_rxbufs=%u dma_rxoffset=%#x h2d_mb=%#x d2h_mb=%#x rings_info=%#x "
        "scratch_len=%u buzz/trap_len=%#x flags2=%#x host_cap=%#x fatal_logbuf=%#x flags3=%#x etd=%#x "
        "txpost_ext_tags=%#x\n", w[8] & 0xffffu, w[8] >> 16, w[9], w[10], w[11], w[12], w[13], w[19], w[20],
        w[21], w[24], w[27], w[30], w[31]);
    for (unsigned i = 0; i < 2; i++) {
        uint32_t box = w[10 + i];
        if (wifi_in_ram(box, 4) && !wifi_bp_read(regions, box, &value, deadline))
            wlog("%s mailbox data at %#x: %#x\n", i ? "d2h" : "h2d", box, value);
    }
    if (!wifi_in_ram(w[12], sizeof(info))) {
        wlog("rings: rings_info %#x outside RAM\n", w[12]);
        return;
    }
    for (unsigned i = 0; i < 19; i++) {
        if (wifi_bp_read(regions, w[12] + 4 * i, &info[i], deadline)) {
            wlog("rings: ring_info word %u unreadable\n", i);
            return;
        }
    }
    wlog("rings info at %#x: ringmem=%#x h2d_w=%#x h2d_r=%#x d2h_w=%#x d2h_r=%#x max_tx_flowrings=%u "
        "submission=%u completion=%u vdevs=%u hwa_db=%#x/%#x\n", w[12], info[0], info[1], info[2], info[3],
        info[4], info[13] & 0xffffu, info[13] >> 16, info[14] & 0xffffu, info[14] >> 16, info[17], info[18]);
    wlog("rings host addresses (unset by us): h2d_w %#x:%#x h2d_r %#x:%#x d2h_w %#x:%#x d2h_r %#x:%#x ifrm %#x:%#x\n",
        info[6], info[5], info[8], info[7], info[10], info[9], info[12], info[11], info[16], info[15]);
    if (!wifi_in_ram(info[0], sizeof(mem))) {
        wlog("rings: ringmem %#x outside RAM\n", info[0]);
        return;
    }
    for (unsigned r = 0; r < 5; r++) {
        for (unsigned i = 0; i < 4; i++) {
            if (wifi_bp_read(regions, info[0] + 16 * r + 4 * i, &mem[r][i], deadline)) {
                wlog("rings: ring_mem %u unreadable\n", r);
                return;
            }
        }
        wlog("ring %u: id %u type %u max_item %u item %u bytes base %#x:%#x\n", r, mem[r][0] & 0xffffu,
            (mem[r][0] >> 16) & 0xffu, mem[r][1] & 0xffffu, mem[r][1] >> 16, mem[r][3], mem[r][2]);
    }
    /* 4-byte indices unless the firmware says 2 (PCIE_SHARED_2BYTE_INDICES). */
    const unsigned size = (w[0] & 0x100000u) ? 2 : 4;
    static const char *const arrays[] = { "h2d write", "h2d read", "d2h write", "d2h read" };
    for (unsigned a = 0; a < 4; a++) {
        unsigned count = a < 2 ? 2 : 3;
        uint32_t base = info[1 + a], idx[3] = { 0 };
        if (!wifi_in_ram(base & ~3u, 12)) {
            wlog("rings: %s indices at %#x outside RAM\n", arrays[a], base);
            continue;
        }
        for (unsigned i = 0; i < count; i++) {
            uint32_t at = base + i * size, word = 0;
            if (wifi_bp_read(regions, at & ~3u, &word, deadline)) break;
            idx[i] = size == 4 ? word : (word >> (8 * (at & 2u))) & 0xffffu;
        }
        wlog("rings: %s indices at %#x: %u %u %u\n", arrays[a], base, idx[0], idx[1], count == 3 ? idx[2] : 0);
    }
}

/* ---- S10 port, mode 13: the host side of the message rings ---- */

/* One dongle RAM word, written and read back. */
static int
wifi_tcm_set(struct wifi_region *regions, uint32_t address, uint32_t value, uint64_t deadline)
{
    uint32_t got = 0;
    if (!wifi_in_ram(address, 4) || wifi_bp_write(regions, address, value, deadline) ||
        wifi_bp_read(regions, address, &got, deadline) || got != value) {
        wlog("mode 13: RAM word %#x got=%#x want=%#x\n", address, got, value);
        return -1;
    }
    return 0;
}

/* The rings, scratch word and buffers: one physically contiguous extent of
 * owned RAM below 4 GiB, zeroed, never freed (as b2l_ufs_transport.c). */
static int
wifi_host_memory(void)
{
    vm_offset_t va = 0;
    if (wifi_host) return 0;
    if (kmem_alloc_contig(kernel_map, &va, wifi_host_bytes, PAGE_MASK, (ppnum_t)(((1ull << 32) >> PAGE_SHIFT) - 1),
            0, KMA_DATA | KMA_ZERO | KMA_PERMANENT, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS || !va) {
        wlog("mode 13: no contiguous host memory below 4 GiB; host side not started\n");
        return -1;
    }
    uint64_t pa = ptoa_64(pmap_find_phys(kernel_pmap, (addr64_t)va));
    int contiguous = pa != 0 && !(pa & 4095u) && pa + wifi_host_bytes <= (1ull << 32);
    for (uint32_t off = PAGE_SIZE; contiguous && off < wifi_host_bytes; off += PAGE_SIZE)
        contiguous = ptoa_64(pmap_find_phys(kernel_pmap, (addr64_t)(va + off))) == pa + off;
    if (!contiguous || !b2l_ram_contains_range(b2l_owned_ram, b2l_owned_ram_count, pa, wifi_host_bytes)) {
        wlog("mode 13: host memory at pa %#llx is not contiguous owned RAM below 4 GiB; kept, not used\n",
            (unsigned long long)pa);
        return -1;
    }
    wifi_host = (uint8_t *)va;
    wifi_host_pa = pa;
    wlog("mode 13: host memory %u bytes at pa %#llx: contiguous owned RAM, zeroed, never freed\n",
        wifi_host_bytes, (unsigned long long)pa);
    return 0;
}

/* Bus mastering on (bits 4: the root port forwards upstream, then the
 * endpoint masters) or off (0: the endpoint stops, then the root port),
 * memory decoding kept on both. Off is tried whatever the guards say. */
static int
wifi_master_set(struct wifi_region *regions, uint32_t bits, uint64_t deadline)
{
    const struct wifi_region *dbi = &regions[8], *cfg = &regions[9];
    uint32_t rc = wifi_read(dbi, 0x04), ep;
    if (rc == UINT32_MAX) return -1;
    rc &= 0xffffu;      /* the status half is write-1-to-clear: written as zero */
    if (bits) {
        if (wifi_master || !wifi_cfg_ready(regions, deadline)) return -1;
        ep = wifi_read(cfg, 0x2004);
        if (ep == UINT32_MAX || (ep & 7u) != 2u) return -1;
        wifi_write(dbi, 0x04, rc | 4u);
        wifi_master = 4;
        if (!wifi_cfg_ready(regions, deadline)) return -1;
        wifi_write(cfg, 0x2004, ((ep & 0xffffu) & ~7u) | 6u);
    } else {
        wifi_master = rc & 4u;          /* what the root port has now */
        if (!wifi_cfg_ready(regions, deadline)) {
            wifi_master = 0;
            return -1;
        }
        ep = wifi_read(cfg, 0x2004);
        if (ep != UINT32_MAX) wifi_write(cfg, 0x2004, ((ep & 0xffffu) & ~7u) | 2u);
        wifi_write(dbi, 0x04, rc & ~4u);
        wifi_master = 0;
    }
    if (!wifi_cfg_ready(regions, deadline) || (wifi_read(cfg, 0x2004) & 7u) != (2u | bits)) return -1;
    return 0;
}

static void
wifi_put(uint8_t *p, uint32_t value, unsigned bytes)
{
    for (unsigned i = 0; i < bytes; i++) p[i] = (uint8_t)(value >> (8 * i));
}

/* What the firmware did with the host side. */
struct wifi_host_view {
    uint32_t h2d_read, d2h_write[3], mailbox_int, d2h_data;
    uint32_t d2h_count;         /* control completions written so far, through ring wraps */
};

static void
wifi_host_count(struct wifi_host_view *v)
{
    /* Between two looks the firmware writes less than a ring: it stops at
     * the read index, which is given back as completions are read. */
    if (v->d2h_write[0] < wifi_rings[2].items) {
        wifi_d2h_count += (v->d2h_write[0] + wifi_rings[2].items - wifi_d2h_ring) % wifi_rings[2].items;
        wifi_d2h_ring = v->d2h_write[0];
    }
    v->d2h_count = wifi_d2h_count;
}

static int
wifi_host_view(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *v,
    uint64_t deadline)
{
    memset(v, 0, sizeof(*v));
    if (wifi_bp_read(regions, info[2], &v->h2d_read, deadline)) return -1;
    for (unsigned i = 0; i < 3; i++)
        if (wifi_bp_read(regions, info[3] + 4 * i, &v->d2h_write[i], deadline)) return -1;
    if (wifi_bp_read(regions, WIFI_PCIE_CORE + WIFI_MAILBOX_INT, &v->mailbox_int, deadline)) return -1;
    if (wifi_in_ram(d2h_mb, 4) && wifi_bp_read(regions, d2h_mb, &v->d2h_data, deadline)) return -1;
    wifi_host_count(v);
    return 0;
}

/*
 * Round 144: a look at a link that is served, 20 to 500 times a second. It needs the three completion write indices
 * and nothing else: the control ring's read index and the mailbox words above are for the bring-up's log, and the
 * first mailbox lies in another 4 KiB window, so each look moved the window there and back even when nothing had
 * happened. With the control ring's read index written again as well, a look cost 329 register reads and 43 writes;
 * now 18 and 2 (counted in tests/test_wifi_gen1.py). The indices are three words in a row, read between two guards;
 * across a window's end, one by one as above. The rest of *v stays as the last full look left it.
 */
static int
wifi_ring_view(struct wifi_region *regions, const uint32_t *info, struct wifi_host_view *v, uint64_t deadline)
{
    const uint32_t window = info[3] & ~4095u;
    if (((info[3] + 8) & ~4095u) == window) {
        uint32_t write[3];
        if (wifi_bp_window(regions, info[3], deadline)) return -1;
        for (unsigned i = 0; i < 3; i++) write[i] = wifi_read(&regions[10], (info[3] & 4095u) + 4 * i);
        if (!wifi_bar_ready(regions, window, deadline)) return -1;
        memcpy(v->d2h_write, write, sizeof(write));
    } else {
        for (unsigned i = 0; i < 3; i++)
            if (wifi_bp_read(regions, info[3] + 4 * i, &v->d2h_write[i], deadline)) return -1;
    }
    wifi_host_count(v);
    return 0;
}

/* An item of the control completion ring that is a mailbox word of the chip's (d2h_mailbox_data_t). */
static void
wifi_deep_item(const uint8_t *c)
{
    if (c[0] != 0x24) return;
    const uint32_t word = wifi_le32(c + 12);
    if (word != B2L_WS_CHIP_AGREES && wifi_deep_other++ < 8) wlog("mode 26: the chip's mailbox says %#x\n", word);
}

/* Round 144: the items of completion ring r from index `from` up to `to`, as the device wrote them and not as the
 * cache may hold them. The CPU writes none of them, so what shares a line with them loses nothing. */
static void
wifi_ring_flush(unsigned r, uint32_t from, uint32_t to)
{
    const vm_offset_t base = (vm_offset_t)wifi_host + wifi_rings[r].offset;
    const unsigned long size = wifi_rings[r].size;
    if (to < from) {
        FlushPoC_DcacheRegion(base + size * from, size * (wifi_rings[r].items - from));
        from = 0;
    }
    if (to > from) FlushPoC_DcacheRegion(base + size * from, size * (to - from));
}

static void
wifi_log_view(const char *when, unsigned posted, const struct wifi_host_view *v)
{
    wlog("mode 13: %s: control submissions read %u of %u; completion writes %u %u %u; "
        "mailbox int %#x; d2h mailbox data %#x\n", when, v->h2d_read, posted % wifi_rings[0].items, v->d2h_write[0], v->d2h_write[1],
        v->d2h_write[2], v->mailbox_int, v->d2h_data);
}

/* Every 200 ms for 2 s, the state when it changed and at the end. */
static int
wifi_host_poll(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, unsigned posted, const char *after,
    struct wifi_host_view *last)
{
    struct wifi_host_view now;
    uint64_t deadline;
    for (unsigned i = 1; i <= 10; i++) {
        delay_for_interval(200, NSEC_PER_MSEC);
        clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
        if (wifi_host_view(regions, info, d2h_mb, &now, deadline)) {
            wlog("mode 13: poll %u lost the link/BAR guard\n", i);
            return -1;
        }
        if (memcmp(&now, last, sizeof(now)) || i == 10) {
            char when[48];
            snprintf(when, sizeof(when), "%u ms after the %s", 200 * i, after);
            wifi_log_view(when, posted, &now);
        }
        *last = now;
    }
    return 0;
}

/* Where the buffer with this request id is, 0 for none. */
static uint32_t
wifi_host_buffer(uint32_t request)
{
    if (request >= 1 && request <= 2) return WIFI_HOST_IOCTL + 0x2000u * (request - 1);
    if (request >= 3 && request <= 6) return wifi_event_off + 0x800u * (request - 3);
    if (request >= 7 && request <= 8) return WIFI_HOST_IOCTL2 + 0x2000u * (request - 7);
    if (request >= 9 && request <= 10) return WIFI_HOST_IOCTL3 + 0x1000u * (request - 9);
    if (request >= 11 && request <= 12) return WIFI_HOST_IOCTL4 + 0x800u * (request - 11);
    return 0;
}

/* The completions the firmware wrote, with dhd_prot_d2h_sync_xorcsum's
 * check (all words XOR to zero), and anything in the scratch and buffers. */
static void
wifi_log_host_writes(const struct wifi_host_view *v, int dump_buffers)
{
    FlushPoC_DcacheRegion((vm_offset_t)wifi_host, wifi_host_bytes);
    for (unsigned r = 2; r < 5; r++) {
        unsigned n = v->d2h_write[r - 2] < wifi_rings[r].items ? v->d2h_write[r - 2] : 0, first = 0;
        if (r == 2) {       /* the last 16 control completions, counted through ring wraps */
            n = v->d2h_count;
            first = n > 16 ? n - 16 : 0;
        }
        for (unsigned i = first; i < n && i < first + (r == 2 ? 16u : 2u); i++) {
            const uint8_t *c = wifi_host + wifi_rings[r].offset + wifi_rings[r].size * (i % wifi_rings[r].items);
            uint32_t x = 0;
            for (unsigned w = 0; w < wifi_rings[r].size; w += 4) x ^= wifi_le32(c + w);
            wlog("mode 13: ring %u item %u: type %#x if %u flags %#x epoch %u request %#x status %d ring %u; "
                "%#x %#x %#x %#x; xor %#x\n", r, i, c[0], c[1], c[2], c[3], wifi_le32(c + 4),
                (int)(int16_t)(c[8] | c[9] << 8), (unsigned)(c[10] | c[11] << 8), wifi_le32(c + 12),
                wifi_le32(c + 16), wifi_le32(c + 20), wifi_rings[r].size > 24 ? wifi_le32(c + 24) : 0, x);
        }
    }
    const uint8_t *s = wifi_host + WIFI_HOST_SCRATCH;
    wlog("mode 13: scratch %#x %#x\n", wifi_le32(s), wifi_le32(s + 4));
    /* Modes 13 and 14 only, the first six buffers: from mode 15 on, an
     * answer can hold the MAC address and an event packet starts with
     * addresses; those are reported as verdicts or event types instead. */
    for (unsigned i = 0; dump_buffers && i < 6; i++) {
        const uint8_t *b = wifi_host + wifi_host_buffer(1 + i);
        uint32_t w0 = wifi_le32(b), w1 = wifi_le32(b + 4), w2 = wifi_le32(b + 8), w3 = wifi_le32(b + 12);
        if (w0 | w1 | w2 | w3)
            wlog("mode 13: %s buffer %u: %#x %#x %#x %#x\n", i < 2 ? "ioctl-response" : "event", i, w0, w1, w2, w3);
    }
}

/*
 * S10 port, mode 14: one ioctl the way dhd_fillup_ioct_reqst sends it, once
 * the firmware has taken the six buffers: MSG_TYPE_IOCTLPTR_REQ for
 * WLC_GET_MAGIC (0), 4 bytes in and out, request id DHD_IOCTL_REQ_PKTID, its
 * input in phone memory; write index 7 and DB0. The firmware should answer
 * on the control completion ring (MSG_TYPE_IOCTLPTR_REQ_ACK, then
 * MSG_TYPE_IOCTL_CMPLT) and put 0x14e46c77 (WLC_IOCTL_MAGIC) in the first
 * ioctl-response buffer: the chip writing phone memory.
 */
static int
wifi_host_ioctl(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last)
{
    uint64_t deadline, in = wifi_host_pa + WIFI_HOST_IOCTL_IN;
    if (last->h2d_read != 6) {
        wlog("mode 14: the firmware took %u of the 6 buffers; no ioctl sent\n", last->h2d_read);
        return 0;
    }
    uint8_t *item = wifi_host + wifi_rings[0].offset + wifi_rings[0].size * 6;
    memset(wifi_host + WIFI_HOST_IOCTL_IN, 0, 64);
    item[0] = 0x09;                             /* MSG_TYPE_IOCTLPTR_REQ */
    item[3] = (uint8_t)((254 + 6) % 253);       /* the seventh H2D item */
    wifi_put(item + 4, 0xfffe, 4);              /* DHD_IOCTL_REQ_PKTID */
    wifi_put(item + 8, 0, 4);                   /* WLC_GET_MAGIC */
    wifi_put(item + 12, 1, 2);                  /* trans_id */
    wifi_put(item + 14, 4, 2);                  /* input_buf_len */
    wifi_put(item + 16, 4, 2);                  /* output_buf_len */
    wifi_put(item + 24, (uint32_t)in, 4);
    wifi_put(item + 28, (uint32_t)(in >> 32), 4);
    CleanPoC_DcacheRegion((vm_offset_t)item, wifi_rings[0].size);
    CleanPoC_DcacheRegion((vm_offset_t)wifi_host + WIFI_HOST_IOCTL_IN, 64);
    clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
    if (wifi_tcm_set(regions, info[1], 7, deadline) ||
        wifi_bp_write(regions, WIFI_PCIE_CORE + WIFI_H2D_DB0, 0xff000007u, deadline)) {
        wlog("mode 14: ioctl write index or DB0 failed\n");
        return -1;
    }
    wlog("mode 14: ioctl WLC_GET_MAGIC sent (4 bytes in and out, input at pa %#llx), write index 7, DB0 %#x\n",
        (unsigned long long)in, 0xff000007u);
    return wifi_host_poll(regions, info, d2h_mb, 7, "ioctl", last);
}

/* The NVRAM's macaddr=xx:xx:xx:xx:xx:xx, 0 when there is none. */
static int
wifi_nvram_mac(uint8_t mac[6])
{
    for (unsigned i = 0; wifi_nvram && i < wifi_nvram_bytes && wifi_nvram[i]; ) {
        const char *e = (const char *)wifi_nvram + i;
        unsigned length = 0;
        while (i + length < wifi_nvram_bytes && e[length]) length++;
        if (length == 25 && !strncmp(e, "macaddr=", 8)) {
            for (unsigned b = 0; b < 6; b++) {
                unsigned v = 0;
                for (unsigned k = 0; k < 2; k++) {
                    char c = e[8 + 3 * b + k];
                    unsigned d = c >= '0' && c <= '9' ? (unsigned)(c - '0') : c >= 'a' && c <= 'f' ?
                        (unsigned)(c - 'a' + 10) : c >= 'A' && c <= 'F' ? (unsigned)(c - 'A' + 10) : 16;
                    if (d == 16) return 0;
                    v = v << 4 | d;
                }
                mac[b] = (uint8_t)v;
            }
            return 1;
        }
        i += length + 1;
    }
    return 0;
}

/* S10 port, mode 19: every 20 ms for up to 2 s, until a MSG_TYPE_IOCTL_CMPLT
 * comes after completion `done`; one line only if none came. Round 144: every
 * millisecond at first for a question asked while en0's frames wait. */
static int wifi_prompt;
static int
wifi_host_wait(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, uint32_t done,
    struct wifi_host_view *last)
{
    uint64_t deadline;
    for (unsigned i = 0; i < 100; i++) {
        delay_for_interval(wifi_prompt && i < 20 ? 1 : 20, NSEC_PER_MSEC);
        clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
        if (wifi_host_view(regions, info, d2h_mb, last, deadline)) {
            wlog("mode 19: the link/BAR guard was lost while waiting\n");
            return -1;
        }
        if (last->d2h_count == done) continue;
        FlushPoC_DcacheRegion((vm_offset_t)wifi_host + wifi_rings[2].offset,
            (unsigned long)wifi_rings[2].items * wifi_rings[2].size);
        for (uint32_t k = last->d2h_count - done >= wifi_rings[2].items ? last->d2h_count - 1 : done;
             k < last->d2h_count; k++)
            if (wifi_host[wifi_rings[2].offset + wifi_rings[2].size * (k % wifi_rings[2].items)] == 0x0c) return 0;
    }
    wifi_log_view("2000 ms of waiting", last->h2d_read, last);
    return 0;
}

/*
 * S10 port, modes 15 and 16: one WLC_GET_VAR (262) or WLC_SET_VAR (263) at
 * control submission item `item`, the way DHD sends iovars: the name (and,
 * to set, the value after it) as the input, `length` bytes in and out,
 * request id DHD_IOCTL_REQ_PKTID, transaction id item - 7, then the write
 * index and DB0, and 2 s of polling. 0: answered (*answer, *bytes, *status
 * from the newest MSG_TYPE_IOCTL_CMPLT and its buffer), 1: no answer, -1: a
 * failed access.
 */
static int
wifi_host_var(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    const char *tag, unsigned item, unsigned cmd, const char *name, const uint8_t *value, unsigned value_bytes,
    unsigned length, uint32_t in_off, const uint8_t **answer, unsigned *bytes, int *status)
{
    const uint64_t in = wifi_host_pa + in_off;
    const int iovar = cmd == 262 || cmd == 263;    /* WLC_GET_VAR, WLC_SET_VAR: the name first */
    const unsigned done = last->d2h_count, name_bytes = iovar ? (unsigned)strlen(name) + 1 : 0;
    const unsigned in_size = length > 0x200u ? (length + 63u) & ~63u : 0x200u;
    const unsigned windex = (item + 1) % wifi_rings[0].items;
    uint64_t deadline;
    memset(wifi_host + in_off, 0, in_size);
    if (iovar) memcpy(wifi_host + in_off, name, name_bytes);
    if (value) memcpy(wifi_host + in_off + name_bytes, value, value_bytes);
    uint8_t *e = wifi_host + wifi_rings[0].offset + wifi_rings[0].size * (item % wifi_rings[0].items);
    memset(e, 0, wifi_rings[0].size);
    e[0] = 0x09;                                /* MSG_TYPE_IOCTLPTR_REQ */
    e[3] = (uint8_t)((254 + item) % 253);
    wifi_put(e + 4, 0xfffe, 4);                 /* DHD_IOCTL_REQ_PKTID */
    wifi_put(e + 8, cmd, 4);
    wifi_put(e + 12, item - 7, 2);              /* trans_id */
    /* input_buf_len, output_buf_len. Boot 93: "cap" asked in 2048 bytes got
     * no completion at all, and modes 21 to 23 stopped there. DHD never sends
     * more than MSGBUF_IOCTL_MAX_RQSTLEN (1536) of input; the answer may be
     * longer. */
    wifi_put(e + 14, length < 1536u ? length : 1536u, 2);
    wifi_put(e + 16, length, 2);
    wifi_put(e + 24, (uint32_t)in, 4);
    wifi_put(e + 28, (uint32_t)(in >> 32), 4);
    CleanPoC_DcacheRegion((vm_offset_t)wifi_host + wifi_rings[0].offset,
        (unsigned long)wifi_rings[0].items * wifi_rings[0].size);
    CleanPoC_DcacheRegion((vm_offset_t)wifi_host + in_off, in_size);
    clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
    if (wifi_tcm_set(regions, info[1], windex, deadline) ||
        wifi_bp_write(regions, WIFI_PCIE_CORE + WIFI_H2D_DB0, 0xff000000u | windex, deadline)) {
        wlog("%s: %s: write index or DB0 failed\n", tag, name);
        return -1;
    }
    if (!wifi_quick && iovar)       /* mode 19's chunks have lines of their own */
        wlog("%s: WLC_%s_VAR %s sent (%u bytes in and out), write index %u, DB0 %#x\n", tag,
            cmd == 263 ? "SET" : "GET", name, length, windex, 0xff000000u | windex);
    else if (!wifi_quick)
        wlog("%s: ioctl %u (%s) sent (%u bytes in and out), write index %u, DB0 %#x\n", tag, cmd, name, length,
            windex, 0xff000000u | windex);
    if (wifi_quick ? wifi_host_wait(regions, info, d2h_mb, done, last) :
        wifi_host_poll(regions, info, d2h_mb, item + 1, name, last)) return -1;
    FlushPoC_DcacheRegion((vm_offset_t)wifi_host, wifi_host_bytes);
    const unsigned upto = last->d2h_count;
    int found = 0;
    if (upto - wifi_d2h_parsed >= wifi_rings[2].items) wifi_d2h_parsed = upto - (wifi_rings[2].items - 1);
    for (unsigned i = wifi_d2h_parsed; i < upto; i++) {
        const uint8_t *c = wifi_host + wifi_rings[2].offset + wifi_rings[2].size * (i % wifi_rings[2].items);
        const uint32_t id = wifi_le32(c + 4);
        if (c[0] == 0x0e && id >= 3 && id <= 6) wifi_events_held &= ~(1u << id);  /* an event used its buffer */
        if (wifi_joining && c[0] == 0x0e && id >= 3 && id <= 6 && (unsigned)(c[12] | c[13] << 8) <= 0x800u)
            wifi_join_event(wifi_joining, wifi_host + wifi_host_buffer(id), (unsigned)(c[12] | c[13] << 8));
        if (wifi_joining && c[0] == 0x04)       /* MSG_TYPE_FLOW_RING_CREATE_CMPLT */
            wifi_join_flow_created(wifi_joining, (unsigned)(c[8] | c[9] << 8));
        if (c[0] == 0x06)                       /* MSG_TYPE_FLOW_RING_DELETE_CMPLT (mode 26) */
            wifi_flow_gone = (int)(c[8] | c[9] << 8) + 1;
        if (c[0] == 0x0c && id >= 1 && id <= 12) wifi_ioctls_held &= ~(1u << id);
        wifi_deep_item(c);
        if (c[0] != 0x0c || i < done) continue;
        *status = (int16_t)(c[8] | c[9] << 8);
        *bytes = c[12] | c[13] << 8;
        uint32_t at = wifi_host_buffer(wifi_le32(c + 4));
        if (!at || *bytes > 0x1000u) {
            wlog("%s: %s: completion %u status %d, %u bytes in buffer id %#x (not ours)\n", tag, name, i, *status,
                *bytes, wifi_le32(c + 4));
            continue;
        }
        *answer = wifi_host + at;
        found = 1;
    }
    wifi_d2h_parsed = upto;
    if (!found) wlog("%s: %s: no completion in 2 s\n", tag, name);
    return found ? 0 : 1;
}

/* Ioctl-response buffers with request ids `id` and `id` + 1, from item
 * `item` on, after giving the completion read index back
 * (dhd_prot_upd_read_idx); a buffer the firmware still holds is not posted
 * again. -1 on a failed access, else how many items were written. */
static int
wifi_host_repost(struct wifi_region *regions, const uint32_t *info, const struct wifi_host_view *last,
    unsigned item, unsigned id)
{
    uint64_t deadline;
    int written = 0;
    clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
    if (wifi_tcm_set(regions, info[4], last->d2h_write[0], deadline)) return -1;
    for (unsigned i = 0; i < 2; i++) {
        if (wifi_ioctls_held & (1u << (id + i))) continue;
        const unsigned at = item + (unsigned)written;
        uint8_t *e = wifi_host + wifi_rings[0].offset + wifi_rings[0].size * (at % wifi_rings[0].items);
        uint64_t pa = wifi_host_pa + wifi_host_buffer(id + i);
        memset(e, 0, wifi_rings[0].size);
        e[0] = 0x0b;                            /* MSG_TYPE_IOCTLRESP_BUF_POST */
        e[3] = (uint8_t)((254 + at) % 253);
        wifi_put(e + 4, id + i, 4);
        wifi_put(e + 8, id < 9 ? 0x2000u : id < 11 ? 0x1000u : 0x800u, 2);
        wifi_put(e + 16, (uint32_t)pa, 4);
        wifi_put(e + 20, (uint32_t)(pa >> 32), 4);
        wifi_ioctls_held |= 1u << (id + i);
        written++;
    }
    return written;
}

/* The MAC the loader puts in /chosen from the private attachment. */
static int
wifi_chosen_mac(uint8_t mac[6])
{
    DTEntry dt;
    const void *prop = NULL;
    unsigned int n = 0;
    if (SecureDTLookupEntry(NULL, "/chosen", &dt) != kSuccess ||
        SecureDTGetProperty(dt, "mac-address-wifi0", &prop, &n) != kSuccess || n != 6 || !prop) return 0;
    memcpy(mac, prop, 6);
    return 1;
}

/*
 * S10 port, mode 16: when the chip's address is not the attachment's, set
 * it and read it back (items *next on). 0: go on, 1: unanswered (stop, as
 * DHD would with an ioctl outstanding), -1: a failed access.
 */
static int
wifi_host_mac(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    const uint8_t chip[6], unsigned *next)
{
    const uint8_t *answer = NULL;
    unsigned bytes = 0;
    int status = 0, r;
    uint8_t chosen[6];
    if (!wifi_chosen_mac(chosen)) {
        wlog("mode 16: no mac-address-wifi0 in /chosen; nothing set\n");
        return 0;
    }
    if (!memcmp(chip, chosen, 6)) {
        wlog("mode 16: the chip's address already is the attachment's; nothing set\n");
        return 0;
    }
    r = wifi_host_repost(regions, info, last, *next, 9);
    if (r < 0) return -1;
    *next += (unsigned)r;
    wlog("mode 16: the chip's address is not the attachment's; completion read index %u given back, two more "
        "ioctl-response buffers posted\n", last->d2h_write[0]);
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 16", (*next)++, 263, "cur_etheraddr", chosen, 6, 20,
        WIFI_HOST_IOVAR_IN + 0x400u, &answer, &bytes, &status);
    if (r) return r;
    wlog("mode 16: cur_etheraddr set: status %d\n", status);
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 16", (*next)++, 262, "cur_etheraddr", NULL, 0, 32,
        WIFI_HOST_IOVAR_IN + 0x600u, &answer, &bytes, &status);
    if (r) return r;
    wlog("mode 16: cur_etheraddr read back (status %d, %u bytes): %s\n", status, bytes,
        bytes < 6 ? "too short" : memcmp(answer, chosen, 6) ? "still NOT the attachment's" : "now the attachment's");
    return 0;
}

/*
 * S10 port, mode 19: the board's CLM (regulatory) blob, as DHD's
 * dhd_apply_default_clm and dhd_download_blob load it before the radio comes
 * up. Boot 81: without it the firmware has "Data: Generic.Min" and the
 * country "#n", and refuses to scan (BCME_EPERM). WLC_SET_VAR "clmload" in
 * chunks of 1400 bytes, each a wl_dload_data_t: flag (DLOAD_HANDLER_VER << 12,
 * DL_BEGIN on the first, DL_END on the last), DL_TYPE_CLM, the chunk's
 * length, crc 0, the bytes, padded to 8; ioctl-response buffers 11 and 12
 * posted for every two. Then "clmload_status", "clmver" and "country"; the
 * country is set to "IT" (boot 82: the NVRAM's GB came with the CLM), and to
 * "XZ" rev 11, the universal code Samsung's DHD uses when it knows no other
 * (dhd_custom_sec.c), if "IT" is refused while it is still "#n" -- settings:
 * nothing is transmitted. 0: go on, 1: unanswered, -1: a failed access.
 */
static int
wifi_host_clm(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next)
{
    static uint8_t chunk[16 + WIFI_CLM_CHUNK];
    const uint8_t *answer = NULL;
    unsigned bytes = 0, chunks = 0;
    int status = 0, r;
    if (!wifi_clm) {
        wlog("mode 19: no CLM blob in the attachment; none loaded\n");
        return 0;
    }
    wifi_quick = 1;
    for (unsigned off = 0; off < wifi_clm_bytes; off += WIFI_CLM_CHUNK, chunks++) {
        const unsigned n = wifi_clm_bytes - off < WIFI_CLM_CHUNK ? wifi_clm_bytes - off : WIFI_CLM_CHUNK;
        const unsigned size = (12u + n + 7u) & ~7u;
        const unsigned flag = 0x1000u | (off == 0 ? 2u : 0u) | (off + n == wifi_clm_bytes ? 4u : 0u);
        if (chunks % 2 == 0) {
            r = wifi_host_repost(regions, info, last, *next, 11);
            if (r < 0) goto failed;
            *next += (unsigned)r;
        }
        memset(chunk, 0, sizeof(chunk));
        wifi_put(chunk, flag, 2);
        wifi_put(chunk + 2, 2, 2);              /* DL_TYPE_CLM */
        wifi_put(chunk + 4, n, 4);
        memcpy(chunk + 12, wifi_clm + off, n);
        r = wifi_host_var(regions, info, d2h_mb, last, "mode 19", (*next)++, 263, "clmload", chunk, size, 8 + size,
            WIFI_HOST_BLOB_IN, &answer, &bytes, &status);
        if (r) {
            wlog("mode 19: clmload chunk %u (%u bytes at %u, flag %#x): no answer\n", chunks + 1, n, off, flag);
            wifi_quick = wifi_quick_base;
            return r < 0 ? -1 : 1;
        }
        if (status) {
            wlog("mode 19: clmload chunk %u (%u bytes at %u, flag %#x): status %d\n", chunks + 1, n, off, flag,
                status);
            wifi_quick = wifi_quick_base;
            return 1;
        }
    }
    wlog("mode 19: CLM blob sent: %u bytes in %u clmload chunks, every one status 0\n", wifi_clm_bytes, chunks);
    r = wifi_host_repost(regions, info, last, *next, 11);
    if (r < 0) goto failed;
    *next += (unsigned)r;
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 19", (*next)++, 262, "clmload_status", NULL, 0, 32,
        WIFI_HOST_IOVAR_IN + 0xa00u, &answer, &bytes, &status);
    if (r) goto unanswered;
    wlog("mode 19: clmload_status (status %d, %u bytes): %u\n", status, bytes, bytes >= 4 ? wifi_le32(answer) : 0);
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 19", (*next)++, 262, "clmver", NULL, 0, 512,
        WIFI_HOST_IOVAR_IN + 0x400u, &answer, &bytes, &status);
    if (r) goto unanswered;
    char text[160];
    unsigned k = 0;
    for (unsigned i = 0; status == 0 && i < bytes && answer[i] && k + 4 < sizeof(text); i++) {
        if (answer[i] == '\n') {
            if (i + 1 < bytes && answer[i + 1]) { text[k++] = ' '; text[k++] = '|'; text[k++] = ' '; }
        } else {
            text[k++] = answer[i] >= 0x20 && answer[i] <= 0x7e ? (char)answer[i] : '.';
        }
    }
    text[k] = 0;
    wlog("mode 19: clmver now (status %d, %u bytes): %s\n", status, bytes, k ? text : "(none)");
    r = wifi_host_repost(regions, info, last, *next, 9);
    if (r < 0) goto failed;
    *next += (unsigned)r;
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 19", (*next)++, 262, "country", NULL, 0, 32,
        WIFI_HOST_IOVAR_IN + 0x600u, &answer, &bytes, &status);
    if (r) goto unanswered;
    const int null_country = status == 0 && bytes >= 12 && answer[0] == '#' && answer[1] == 'n';
    const int italy = status == 0 && bytes >= 12 && answer[0] == 'I' && answer[1] == 'T' && answer[2] == 0;
    wlog("mode 19: country now (status %d, %u bytes): %s\n", status, bytes,
        status || bytes < 12 ? "not given" : null_country ? "still #n" : italy ? "IT" :
        "a country of the CLM's (the NVRAM's ccode)");
    if (italy) b2l_wifi_sta_country("IT");
    /*
     * Boot 82: with the CLM the firmware took the NVRAM's ccode=GB (rev 0),
     * Samsung's default for the European board; Android sets the country of
     * the network it is in afterwards. This phone is in Italy: "IT" with rev
     * -1, which lets the firmware take the CLM's default revision for it, as
     * DHD's wldev_set_country does when its table has no entry. XZ rev 11
     * stays the answer to a refusal while the country is still "#n". A
     * setting: nothing is transmitted.
     */
    int italy_status = 0;
    if (!italy) {
        static const uint8_t it[12] = { 'I', 'T', 0, 0, 0xff, 0xff, 0xff, 0xff, 'I', 'T', 0, 0 };   /* wl_country_t */
        r = wifi_host_var(regions, info, d2h_mb, last, "mode 19", (*next)++, 263, "country", it, sizeof(it), 20,
            WIFI_HOST_IOVAR_IN + 0x800u, &answer, &bytes, &status);
        if (r) goto unanswered;
        italy_status = status;
        wlog("mode 19: country set to IT (rev -1, the CLM's default): status %d\n", status);
        /* buffers 9 and 10 answered the reading and the setting: 11 and 12
         * for the XZ setting and the reading back */
        r = wifi_host_repost(regions, info, last, *next, 11);
        if (r < 0) goto failed;
        *next += (unsigned)r;
    }
    if (italy_status != 0 && null_country) {
        static const uint8_t xz[12] = { 'X', 'Z', 0, 0, 11, 0, 0, 0, 'X', 'Z', 0, 0 };   /* wl_country_t */
        r = wifi_host_var(regions, info, d2h_mb, last, "mode 19", (*next)++, 263, "country", xz, sizeof(xz), 20,
            WIFI_HOST_IOVAR_IN + 0xa00u, &answer, &bytes, &status);
        if (r) goto unanswered;
        wlog("mode 19: country set to XZ rev 11: status %d\n", status);
    }
    if (!italy) {
        r = wifi_host_var(regions, info, d2h_mb, last, "mode 19", (*next)++, 262, "country", NULL, 0, 32,
            WIFI_HOST_IOVAR_IN + 0xc00u, &answer, &bytes, &status);
        if (r) goto unanswered;
        if (status == 0 && bytes >= 12) {
            char abbrev[5], ccode[5];
            for (unsigned c = 0; c < 4; c++) {
                abbrev[c] = answer[c] >= 0x20 && answer[c] <= 0x7e ? (char)answer[c] : 0;
                ccode[c] = answer[8 + c] >= 0x20 && answer[8 + c] <= 0x7e ? (char)answer[8 + c] : 0;
            }
            abbrev[4] = ccode[4] = 0;
            wlog("mode 19: country after the setting: %s rev %d, ccode %s\n", abbrev, (int)wifi_le32(answer + 4), ccode);
            b2l_wifi_sta_country(abbrev);
        } else {
            wlog("mode 19: country after the setting (status %d, %u bytes): not given\n", status, bytes);
        }
    }
    wifi_quick = wifi_quick_base;
    return 0;
unanswered:
    wifi_quick = wifi_quick_base;
    return r < 0 ? -1 : 1;
failed:
    wifi_quick = wifi_quick_base;
    return -1;
}

/*
 * S10 port, mode 17: the radio up, as dhd_preinit_ioctls ends: two more
 * ioctl-response buffers (2 KiB, request ids 11 and 12), then WLC_UP (2, a
 * zero int) and WLC_GET_VAR "isup", then 2 s more for what the firmware
 * sends by itself. Its MSG_TYPE_WL_EVENT completions are logged with the
 * event type and status only (an event packet starts with addresses). No
 * scan or join is asked for, so nothing is asked to be transmitted.
 */
static int
wifi_host_up(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next)
{
    const uint8_t *answer = NULL;
    unsigned bytes = 0;
    int status = 0, r;
    static const uint8_t zero[4];
    const uint32_t from = last->d2h_count;
    r = wifi_host_repost(regions, info, last, *next, 11);
    if (r < 0) return -1;
    *next += (unsigned)r;
    wlog("mode 17: completion read index %u given back; two more ioctl-response buffers posted\n",
        last->d2h_write[0]);
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 17", (*next)++, 2, "WLC_UP", zero, 4, 4,
        WIFI_HOST_IOVAR_IN + 0x800u, &answer, &bytes, &status);
    if (r) return r;
    wlog("mode 17: WLC_UP: status %d\n", status);
    const int up = status;
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 17", (*next)++, 262, "isup", NULL, 0, 32,
        WIFI_HOST_IOVAR_IN + 0xa00u, &answer, &bytes, &status);
    if (r) return r;
    wlog("mode 17: isup (status %d, %u bytes): %u\n", status, bytes, bytes >= 4 ? wifi_le32(answer) : 0);
    if (wifi_host_poll(regions, info, d2h_mb, *next, "isup", last)) return -1;
    FlushPoC_DcacheRegion((vm_offset_t)wifi_host, wifi_host_bytes);
    unsigned events = 0;
    const uint32_t upto = last->d2h_count;
    for (uint32_t i = upto - from >= wifi_rings[2].items ? upto - (wifi_rings[2].items - 1) : from; i < upto; i++) {
        const uint8_t *c = wifi_host + wifi_rings[2].offset + wifi_rings[2].size * (i % wifi_rings[2].items);
        if (c[0] != 0x0e) continue;     /* MSG_TYPE_WL_EVENT */
        if (wifi_le32(c + 4) >= 3 && wifi_le32(c + 4) <= 6) wifi_events_held &= ~(1u << wifi_le32(c + 4));
        uint32_t at = wifi_host_buffer(wifi_le32(c + 4));
        unsigned length = c[12] | c[13] << 8;
        events++;
        if (!at || length < 40 || events > 8) continue;
        /* bcm_event_t: ether header (14), bcmeth header (10), wl_event_msg_t
         * (version, flags, then event_type and status, big-endian) */
        const uint8_t *m = wifi_host + at + 24;
        wlog("mode 17: event %u: %u bytes, type %u status %u\n", events, length,
            (unsigned)m[4] << 24 | (unsigned)m[5] << 16 | (unsigned)m[6] << 8 | m[7],
            (unsigned)m[8] << 24 | (unsigned)m[9] << 16 | (unsigned)m[10] << 8 | m[11]);
    }
    wlog("mode 17: %u firmware events so far\n", events);
    return up ? 2 : 0;
}

static uint32_t
wifi_be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* One MSG_TYPE_EVENT_BUF_POST at control submission item `item`. */
static void
wifi_host_event_post(unsigned item, unsigned id)
{
    uint8_t *e = wifi_host + wifi_rings[0].offset + wifi_rings[0].size * (item % wifi_rings[0].items);
    const uint64_t pa = wifi_host_pa + wifi_host_buffer(id);
    wifi_events_held |= 1u << id;
    memset(e, 0, wifi_rings[0].size);
    e[0] = 0x0d;
    e[3] = (uint8_t)((254 + item) % 253);
    wifi_put(e + 4, id, 4);
    wifi_put(e + 8, 0x800u, 2);
    wifi_put(e + 16, (uint32_t)pa, 4);
    wifi_put(e + 20, (uint32_t)(pa >> 32), 4);
}

/* What mode 18 heard. Addresses are kept only to count networks once. */
struct wifi_scan {
    unsigned results, networks, networks_5g, others, malformed, given, logged, done;
    unsigned named, hidden;             /* mode 21: networks with a name or without (never the name) */
    /* mode 23: the network the private record names, compared in memory */
    unsigned target, target_chanspec, target_rsn_len, directed;  /* directed: asked by name (boot 94) */
    /* round 131: the target's primary channel (the chanspec's low byte is the middle of a wide network); networks
     * wider than 20 MHz; results whose own primary-channel byte names another channel than their chanspec */
    unsigned target_channel, wide, two_minds;
    unsigned compared;                  /* boot 95: networks compared with the record's name, as verdicts */
    int target_rssi;
    uint8_t target_bssid[6], target_rsn[64];
    /* boot 96: the network's own name (it may differ from the record's in
     * letter case only), and whether it matched exactly */
    uint8_t target_ssid[32];
    unsigned target_ssid_len, target_exact, target_band_ok;
    int rssi_min, rssi_max;
    uint32_t final_status, channels[8];
    uint8_t seen[48][6];
};

/*
 * The scan made while the link is served (wifi_air_step). params to v2: what wifi_sta_radio was given to ask for a
 * scan with, kept for the service loop. running: sent and not over; its results come as events, wifi_join_event
 * passes them on to `s`. off_at: when it was called off, 0 if it was not. again: b2l_air_passes may be asked.
 */
static struct {
    uint8_t *params;
    unsigned size, ssid, q, channels, off_at, made;
    int v2, running, off;
    uint32_t again;
    struct b2l_air_rules rules;
    struct wifi_scan s;
} wifi_air;

static uint8_t
wifi_lower(uint8_t c)
{
    return c >= 'A' && c <= 'Z' ? (uint8_t)(c + 32) : c;
}

/* Boot 95: how one network's name compares with the record's, as verdicts
 * only (never a name, a length or an address): the same length, equal
 * ignoring case, equal ignoring case and spaces at the ends, a similar start
 * (at least 4 bytes and half the shorter name, ignoring case). */
static void
wifi_name_verdicts(const uint8_t *a, unsigned n, const uint8_t *b, unsigned m, unsigned v[4])
{
    unsigned a0 = 0, a1 = n, b0 = 0, b1 = m, prefix = 0;
    while (a0 < a1 && a[a0] == ' ') a0++;
    while (a1 > a0 && a[a1 - 1] == ' ') a1--;
    while (b0 < b1 && b[b0] == ' ') b0++;
    while (b1 > b0 && b[b1 - 1] == ' ') b1--;
    v[0] = n == m;
    v[1] = n == m && n != 0;
    for (unsigned i = 0; v[1] && i < n; i++) v[1] = wifi_lower(a[i]) == wifi_lower(b[i]);
    v[2] = a1 - a0 == b1 - b0 && a1 > a0;
    for (unsigned i = 0; v[2] && i < a1 - a0; i++) v[2] = wifi_lower(a[a0 + i]) == wifi_lower(b[b0 + i]);
    while (prefix < n && prefix < m && wifi_lower(a[prefix]) == wifi_lower(b[prefix])) prefix++;
    v[3] = prefix >= 4 && 2 * prefix >= (n < m ? n : m);
}

static void
wifi_scan_event(struct wifi_scan *s, const uint8_t *packet, unsigned length)
{
    const uint8_t *m = packet + 24;     /* wl_event_msg_t: big-endian */
    const uint32_t type = wifi_be32(m + 4), status = wifi_be32(m + 8), datalen = wifi_be32(m + 20);
    if (type != 69) {                   /* WLC_E_ESCAN_RESULT */
        if (++s->others <= 4) wlog("mode 18: event type %u status %u\n", type, status);
        return;
    }
    if (status != 8) {                  /* WLC_E_STATUS_PARTIAL: one more result; anything else ends it */
        s->done = 1;
        s->final_status = status;
        return;
    }
    /* wl_escan_result_t (buflen, version, sync_id, bss_count) then
     * wl_bss_info_t: BSSID at 8, chanspec at 72, RSSI at 78, n_cap at 81, ctl_ch at 88, little-endian */
    const uint8_t *e = m + 48, *bi = e + 12;
    if (datalen < 12 + 80 || length < 72u || datalen > length - 72u || (e[10] | e[11] << 8) < 1 || wifi_le32(bi + 4) < 80 ||
        wifi_le32(bi + 4) > datalen - 12u) {
        s->malformed++;
        return;
    }
    const unsigned chanspec = bi[72] | bi[73] << 8;
    /* Round 131: the primary channel (arm64/b2l_wifi_chanspec.h), which is what iOS asks for and compares with. */
    const unsigned ctl_ch = wifi_le32(bi + 4) > 88 && bi[81] != 0 ? bi[88] : 0u;
    const unsigned channel = b2l_wifi_result_channel(chanspec, ctl_ch);
    if (b2l_wifi_result_channel_differs(chanspec, ctl_ch)) s->two_minds++;
    const int rssi = (int16_t)(bi[78] | bi[79] << 8);
    const char *band = (chanspec & 0xc000u) == 0 ? "2.4" : (chanspec & 0xc000u) == 0xc000u ? "5" : "6";
    unsigned k = 0;
    while (k < s->networks && k < 48 && memcmp(s->seen[k], bi + 8, 6)) k++;
    const int again = k < s->networks && k < 48;
    if (!again) {
        if (s->networks < 48) memcpy(s->seen[s->networks], bi + 8, 6);
        s->networks++;
        if (bi[18] != 0) s->named++;        /* wl_bss_info_t SSID_len: counted, the name never read */
        else s->hidden++;
        s->networks_5g += band[0] != '2';
        s->wide += b2l_wifi_chanspec_width(chanspec) > 20;
        if (wifi_join && s->compared < 16) {
            unsigned v[4];
            s->compared++;
            wifi_name_verdicts(bi + 19, bi[18] <= 32 ? bi[18] : 32, wifi_join + 12, wifi_join[8], v);
            wlog("mode 23: network %u (channel %u, RSSI %d dBm, %s) against the record's name: %s, %s, %s, %s\n",
                s->networks, channel, rssi, bi[18] ? "named" : "hidden", v[0] ? "same length" : "another length",
                v[1] ? "equal ignoring case" : "not equal ignoring case",
                v[2] ? "equal ignoring case and end spaces" : "not equal ignoring end spaces",
                v[3] ? "a similar start" : "no similar start");
        }
    }
    /* Boot 96: the user's router was heard at -67 dBm, its name equal to the
     * record's only ignoring letter case, so there was no join. A name equal
     * ignoring case is taken too, and the network's own spelling is used for
     * the join and the PMK (the passphrase's salt); an exact match is
     * preferred over one, then the stronger signal. */
    unsigned exact = wifi_join && bi[18] == wifi_join[8] && !memcmp(bi + 19, wifi_join + 12, wifi_join[8]);
    unsigned nocase = exact;
    for (unsigned i = 0; !nocase && wifi_join && bi[18] == wifi_join[8] && i <= wifi_join[8]; i++) {
        if (i == wifi_join[8]) nocase = 1;
        else if (wifi_lower(bi[19 + i]) != wifi_lower(wifi_join[12 + i])) break;
    }
    const unsigned band_ok = wifi_band_pref == 5 ? channel > 14 : wifi_band_pref == 2 ? channel <= 14 : 1;
    /* wl_bss_info_t: ie_offset at 116, ie_length at 120; the RSN element (48) */
    const uint8_t *rsn = NULL;
    if (nocase) {
        const unsigned size = wifi_le32(bi + 4), ie_off = bi[116] | bi[117] << 8, ie_len = wifi_le32(bi + 120);
        if (size >= 124 && ie_off >= 124 && ie_len <= size && ie_off <= size - ie_len)
            for (unsigned p = ie_off; !rsn && p + 2 <= ie_off + ie_len && p + 2u + bi[p + 1] <= ie_off + ie_len; p += 2u + bi[p + 1])
                if (bi[p] == 48 && bi[p + 1] + 2u <= sizeof(s->target_rsn)) rsn = bi + p;
    }
    /* Round 171: asked without a key, only a network that asks for none (the capability's privacy bit, at 16, is 0); asked with
     * one, only one that has a use for it: a stranger's open network of the same name is not the one wanted. */
    const unsigned private = (bi[16] & 0x10u) != 0;
    const unsigned suits = wifi_join && (wifi_join[9] ? private || rsn : !private);
    if (nocase && suits && (!s->target || (exact && !s->target_exact) ||
        (exact == s->target_exact && band_ok && !s->target_band_ok) ||
        (exact == s->target_exact && band_ok == s->target_band_ok && rssi > s->target_rssi))) {
        s->target = 1;
        s->target_exact = exact;
        s->target_band_ok = band_ok;
        s->target_ssid_len = bi[18];
        memcpy(s->target_ssid, bi + 19, bi[18]);
        s->target_chanspec = chanspec;
        s->target_channel = channel;
        s->target_rssi = rssi;
        s->target_rsn_len = 0;
        memcpy(s->target_bssid, bi + 8, 6);
        if (rsn) {
            memcpy(s->target_rsn, rsn, rsn[1] + 2u);
            s->target_rsn_len = rsn[1] + 2u;
        }
    }
    if (wifi_sta_mode) {
        /* Mode 26: what iOS is shown (bsd/net/b2l_wifi_sta.c keeps it, never logged): the network's address, name,
         * channel, signal, beacon interval (wl_bss_info_t at 14), capability (at 16) and information elements. */
        const unsigned size = wifi_le32(bi + 4), ie_off = bi[116] | bi[117] << 8, ie_len = wifi_le32(bi + 120);
        const int ies_ok = size >= 124 && ie_off >= 124 && ie_len <= size && ie_off <= size - ie_len;
        b2l_wifi_sta_heard_add(bi + 8, bi + 19, bi[18] <= 32 ? bi[18] : 32, channel, rssi, bi[14] | bi[15] << 8,
            bi[16] | bi[17] << 8, ies_ok ? bi + ie_off : NULL, ies_ok ? ie_len : 0);
    }
    s->results++;
    s->channels[channel / 32] |= 1u << (channel % 32);
    if (rssi < s->rssi_min) s->rssi_min = rssi;
    if (rssi > s->rssi_max) s->rssi_max = rssi;
    if (s->logged++ < 12)
        wlog("mode 18: result %u: channel %u (%s GHz), RSSI %d dBm%s\n", s->results, channel, band, rssi,
            again ? ", a network heard before" : "");
}

/*
 * Mode 18: the escan's events until its final status (or 6 s more): each
 * MSG_TYPE_WL_EVENT read and its buffer posted again. *at: the completions
 * read so far, *ms: the time waited. -1: a failed access.
 */
static int
wifi_scan_wait(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next, struct wifi_scan *s, uint32_t *at, unsigned *ms)
{
    uint64_t deadline;
    uint32_t read_back = UINT32_MAX;
    /* Round 115, mode 26: the firmware has four event buffers for its results; they go back every 20 ms. */
    const unsigned step = wifi_sta_mode ? 20 : 100;
    for (unsigned tick = 0; ; tick++) {
        const uint32_t w = last->d2h_count;
        unsigned posted = 0;
        if (w - *at >= wifi_rings[2].items) {
            wlog("mode 18: %u completions since the last read, more than the ring; stopped\n", w - *at);
            break;
        }
        if (w != *at) FlushPoC_DcacheRegion((vm_offset_t)wifi_host, wifi_host_bytes);
        for (; *at < w; (*at)++) {
            const uint8_t *c = wifi_host + wifi_rings[2].offset + wifi_rings[2].size * (*at % wifi_rings[2].items);
            if (c[0] != 0x0e) continue;
            const uint32_t id = wifi_le32(c + 4);
            const unsigned length = c[12] | c[13] << 8;
            if (id < 3 || id > 6) {
                wlog("mode 18: event in buffer id %#x, not an event buffer of ours\n", id);
                continue;
            }
            if (length >= 72 && length <= 0x800u) wifi_scan_event(s, wifi_host + wifi_host_buffer(id), length);
            else s->malformed++;
            wifi_host_event_post((*next)++, id);
            posted++;
            s->given++;
        }
        wifi_d2h_parsed = *at;
        clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
        if (last->d2h_write[0] != read_back && wifi_tcm_set(regions, info[4], last->d2h_write[0], deadline)) return -1;
        read_back = last->d2h_write[0];
        if (posted) {
            const unsigned windex = *next % wifi_rings[0].items;
            CleanPoC_DcacheRegion((vm_offset_t)wifi_host + wifi_rings[0].offset,
                (unsigned long)wifi_rings[0].items * wifi_rings[0].size);
            if (wifi_tcm_set(regions, info[1], windex, deadline) ||
                wifi_bp_write(regions, WIFI_PCIE_CORE + WIFI_H2D_DB0, 0xff000000u | windex, deadline)) {
                wlog("mode 18: event buffer write index or DB0 failed\n");
                return -1;
            }
        }
        if (s->done || tick >= 6000 / step) break;
        delay_for_interval(step, NSEC_PER_MSEC);
        *ms += step;
        clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
        if (wifi_host_view(regions, info, d2h_mb, last, deadline)) {
            wlog("mode 18: the link/BAR guard was lost while scanning\n");
            return -1;
        }
    }
    return 0;
}

static void
wifi_channel_list(const uint32_t *bits, char *list, unsigned size)
{
    unsigned n = 0;
    list[0] = 0;
    for (unsigned ch = 1; ch < 256 && n + 5 < size; ch++)
        if (bits[ch / 32] & (1u << (ch % 32))) n += (unsigned)snprintf(list + n, size - n, " %u", ch);
}

/*
 * S10 port, mode 18: one passive scan, the radio's first work on air, and
 * listening only: escan with the passive scan type sends no probe request,
 * so nothing is transmitted. First the ioctl-response buffers 7 to 12 are
 * posted again (consumed by now, or never posted), the event buffers the
 * firmware has used are given back, "scan_ver" is read (which wl_scan_params
 * layout the firmware wants), "clmver", "country" and "mpc" are read, and
 * "event_msgs" is read and set with WLC_E_ESCAN_RESULT (69). Then "escan": version 1,
 * WL_SCAN_ACTION_START, any SSID, the broadcast BSSID, any BSS type,
 * passive, the firmware's own channel list, 110 ms each. For up to 8 s every
 * MSG_TYPE_WL_EVENT is read and its buffer posted again, as dhd_prot refills
 * event buffers, until the escan's final status. Logged: counts, channels,
 * signal levels; never a network's name or address. The rings may wrap.
 */
/* ---- S10 port, mode 23: joining the network the private record names ---- */

/*
 * Boots 90-91: the firmware has no WPA supplicant of its own (sup_wpa -23),
 * so the 4-way handshake runs here, as wpa_supplicant runs it beside
 * brcmfmac. The network is the one the private record names (B2LFW004: its
 * name and passphrase), found in mode 21's passes by comparing names in
 * memory. Logged: verdicts, status codes, counts, the channel and the level;
 * never the name, the passphrase, an address, a nonce or a key. Every secret
 * is wiped at the end.
 */
struct wifi_join_state {
    uint8_t pmk[32], ptk[48], anonce[32], snonce[32], replay[8], aa[6], spa[6], gtk[32], gtk_rsc[8], ie[24];
    uint8_t eapol[512];                 /* the newest EAPOL frame from the network, waiting */
    unsigned eapol_len, ie_len, group, gtk_len, gtk_id, have_snonce, have_ptk;
    int set_ssid, link, deauth;
    unsigned events, msg1, msg2, msg3, msg4, mic_bad, eapol_other, unwrap_bad, msg4_tx;
    unsigned flow_asked, flow_done, flow_status, flow_ok, tx_w, tx_seen, tx_done, tx_bad;
    uint32_t rx_read, rx_next;
    /* boot 97: associated, then nothing received and a deauthentication for
     * a 4-way handshake timeout: every item read off the receive completion
     * ring, how many were receive completions, and the first few described */
    unsigned rx_items, rx_cmplt, rx_described;
    unsigned keyed, before_keys, frames, arp, ipv4, ipv6, other, offer;
    uint32_t xid;
    unsigned sniffed;                   /* mode 24: EAPOL-Key frames read from the buffers (round 109) */
    /* mode 25 (round 110): group key messages, failed ones, keys set from them, and one waiting to be set */
    unsigned group_msgs, group_bad, group_keys, gtk_pending;
    /* round 115: the transmit slots whose frame has no completion yet, the request id each one waits for, frames
     * given up on (taken by the firmware, never completed), completions nobody waited for, stalls said in the log */
    uint64_t tx_busy;
    uint32_t tx_id[WIFI_TX_ITEMS];
    unsigned tx_lost, tx_late, tx_stalls;
    /* round 144: the control completions' read index as last given back; frames received that were sent to a group
     * (broadcast, multicast), not to this station */
    uint32_t ctl_given;
    unsigned rx_group;
    /* round 144: the network renews the pairwise key on a link that is served. The nonces and the key of the new
     * handshake stay here until its message 3 proves them; then the key is j->ptk, and waits for message 4 (the
     * transmit count after it, 0: not sent) to be out before it goes into the firmware */
    uint8_t new_ptk[48], new_anonce[32], new_snonce[32];
    unsigned have_new, ptk_pending, ptk_after, pair_keys;
    unsigned open;                      /* round 171: the network asks for no key: no handshake, whoever sends one */
    unsigned goes;                      /* round 174: the network said that it goes itself (b2l_air_goes) */
};
/* wifi_joining (declared above): while set, completions read elsewhere reach it */
static unsigned wifi_rx_ready;                  /* mode 22: the firmware took receive buffers */

/*
 * Round 182: the trial of Apple's direct link (b2l_wifi_cell.h), while it runs. What is heard, and of what we sent: taken by the
 * firmware, its word that it was sent (event 60) or not.
 */
static struct b2l_cell wifi_cell;
static int wifi_cell_on;
static unsigned wifi_cell_sent, wifi_cell_not_sent, wifi_cell_last;    /* what the firmware says of our frames; the last word that was not 0 */

static int
wifi_cell_event(uint32_t type, uint32_t status, const uint8_t *packet, unsigned length)
{
    if (type == 75) {                           /* WLC_E_ACTION_FRAME_RX */
        (void)b2l_cell_event(&wifi_cell, packet, length);
        return 1;
    }
    if (type == 60) {                           /* WLC_E_ACTION_FRAME_COMPLETE */
        if (status) {                           /* 2: nobody acknowledged it, which nobody does with a frame to everybody */
            wifi_cell_not_sent++;
            wifi_cell_last = status;
        }
        else wifi_cell_sent++;
        return 1;
    }
    return type == 70;                          /* WLC_E_ACTION_FRAME_OFF_CHAN_COMPLETE */
}

static void
wifi_join_event(struct wifi_join_state *j, const uint8_t *packet, unsigned length)
{
    if (length < 72) return;
    const uint8_t *m = packet + 24;     /* wl_event_msg_t, big-endian */
    const uint32_t type = wifi_be32(m + 4), status = wifi_be32(m + 8), reason = wifi_be32(m + 12);
    const unsigned flags = (unsigned)(m[2] << 8 | m[3]);
    if (type == 69) {                   /* of the scan made while the link is served, or a late one */
        if (wifi_air.running) wifi_scan_event(&wifi_air.s, packet, length);
        return;
    }
    j->events++;
    if (wifi_cell_on && wifi_cell_event(type, status, packet, length)) return;
    if (type == 0) j->set_ssid = (int)status + 1;               /* WLC_E_SET_SSID: 1 is success */
    else if (type == 16) j->link = (flags & 1u) ? 1 : -1;       /* WLC_E_LINK */
    else if (type == 5 || type == 6 || type == 11 || type == 12) {
        j->deauth = (int)reason + 1;
        j->goes |= (unsigned)b2l_air_goes(type, reason);
    }
    if (j->events <= 16) wlog("mode 23: event %u status %u reason %u flags %#x\n", type, status, reason, flags);
}

static void
wifi_join_flow_created(struct wifi_join_state *j, unsigned status)
{
    j->flow_done = 1;
    j->flow_status = status;
}

/* A frame from the network (an Ethernet frame, as the firmware gives it). */
static void
wifi_join_rx(struct wifi_join_state *j, const uint8_t *f, unsigned len)
{
    const unsigned type = (unsigned)(f[12] << 8 | f[13]);
    j->rx_group += f[0] & 1u;
    if (type == 0x888eu) {
        if (len - 14 <= sizeof(j->eapol) && !j->eapol_len && !memcmp(f + 6, j->aa, 6)) {
            memcpy(j->eapol, f + 14, len - 14);
            j->eapol_len = len - 14;
        } else {
            j->eapol_other++;
        }
        return;
    }
    if (!j->keyed) {
        j->before_keys++;
        return;
    }
    j->frames++;
    if (wifi_serving) {
        b2l_net_input(f, len);          /* round 110: every frame but EAPOL goes up to en0 */
        return;
    }
    if (type == 0x0806u) j->arp++;
    else if (type == 0x86ddu) j->ipv6++;
    else if (type != 0x0800u) j->other++;
    else {
        j->ipv4++;
        /* An offer for our discover: UDP 67 to 68, BOOTREPLY, our xid, the cookie, option 53 = 2. */
        const uint8_t *ip = f + 14;
        const unsigned ihl = (ip[0] & 15u) * 4u;
        if ((ip[0] >> 4) != 4 || ihl < 20 || ip[9] != 17 || len < 14 + ihl + 8 + 240) return;
        const uint8_t *udp = ip + ihl, *b = udp + 8;
        if ((udp[0] << 8 | udp[1]) != 67 || (udp[2] << 8 | udp[3]) != 68 || b[0] != 2 || wifi_be32(b + 4) != j->xid ||
            wifi_be32(b + 236) != 0x63825363u) return;
        for (unsigned p = 240; 14 + ihl + 8 + p + 3 <= len && b[p] != 255; p += b[p] ? 2u + b[p + 1] : 1u)
            if (b[p] == 53 && b[p + 1] == 1 && b[p + 2] == 2) j->offer++;
    }
}

/*
 * Round 109. Boot 108: the device wrote the network's four copies of message
 * 1 into receive buffers 0 to 3 (bytes 12 to 200, the EAPOL type at byte 94
 * of each) and wrote no rx completion. In mode 24 the join now also reads
 * them from there: at each look, once the flow ring is up and no EAPOL frame
 * waits, the receive buffers are searched for an EAPOL-Key frame (the type
 * 0x888e, then version 1 or 2, type 3, and a body of at least 95 bytes that
 * fits). One found goes to the 4-way handshake as if a completion had
 * brought it, and its buffer is filled with 0xa5 again; the device could
 * race that write only by reusing the same buffer at the same moment. The
 * first two found are described: where the type is, whether an LLC/SNAP
 * header comes before it (an 802.11 frame) or not (an Ethernet one), the
 * key descriptor and key info, the byte runs the device wrote, and the bytes
 * from the first written one up to 44 before the type: the receive status.
 * No 802.11 header can start before that, so they hold no address. Never
 * the nonce or any other byte of the frame.
 */
static void
wifi_join_sniff(struct wifi_join_state *j)
{
    static const char hex[] = "0123456789abcdef";
    FlushPoC_DcacheRegion((vm_offset_t)wifi_host + wifi_rxbuf_off, (unsigned long)wifi_rxbufs * WIFI_RXBUF_BYTES);
    for (unsigned k = 0; k < wifi_rxbufs; k++) {
        uint8_t *b = wifi_host + wifi_rxbuf_off + (size_t)WIFI_RXBUF_BYTES * k;
        for (unsigned at = 0; at + 2 + 99 <= WIFI_RXBUF_BYTES; at++) {
            if (b[at] != 0x88 || b[at + 1] != 0x8e) continue;
            const uint8_t *e = b + at + 2;
            const unsigned body = (unsigned)(e[2] << 8 | e[3]);
            if ((e[0] != 1 && e[0] != 2) || e[1] != 3 || body < 95 || 4 + body > sizeof(j->eapol) ||
                at + 2 + 4 + body > WIFI_RXBUF_BYTES) continue;
            if (j->sniffed++ < 2) {
                char runs[80], status[2 * 48 + 1];
                unsigned n = 0, shown = 0, first = WIFI_RXBUF_BYTES, sn = 0;
                runs[0] = 0;
                for (unsigned i = 0; i < WIFI_RXBUF_BYTES;) {
                    if (b[i] == WIFI_RX_FILL) {
                        i++;
                        continue;
                    }
                    /* a run ends at four fill bytes in a row; a written 0xa5 alone does not split it */
                    const unsigned start = i;
                    unsigned end = i + 1, gap = 0;
                    for (i++; i < WIFI_RXBUF_BYTES && gap < 4; i++) {
                        if (b[i] == WIFI_RX_FILL) {
                            gap++;
                        } else {
                            gap = 0;
                            end = i + 1;
                        }
                    }
                    if (first == WIFI_RXBUF_BYTES) first = start;
                    if (shown++ < 6 && n < sizeof(runs))
                        n += (unsigned)snprintf(runs + n, sizeof(runs) - n, " %u-%u", start, end);
                }
                const unsigned upto = at >= 44 ? at - 44 : 0;
                for (unsigned i = first; i < upto && i < first + 48; i++) {
                    status[sn++] = hex[b[i] >> 4];
                    status[sn++] = hex[b[i] & 15u];
                }
                status[sn] = 0;
                const int llc = at >= 6 && b[at - 6] == 0xaa && b[at - 5] == 0xaa && b[at - 4] == 0x03 &&
                    !b[at - 3] && !b[at - 2] && !b[at - 1];
                wlog("mode 24: EAPOL-Key frame %u read from receive buffer %u without a completion: the type at byte "
                    "%u, %s before it; descriptor %u, key info %#x, body %u bytes; written runs%s; bytes %u to %u "
                    "(receive status): %s\n", j->sniffed, k, at, llc ? "an LLC/SNAP header" : "no LLC/SNAP header",
                    e[4], (unsigned)(e[5] << 8 | e[6]), body, runs, first, upto > first ? upto : first, status);
            }
            memcpy(j->eapol, e, 4 + body);
            j->eapol_len = 4 + body;
            memset(b, WIFI_RX_FILL, WIFI_RXBUF_BYTES);
            CleanPoC_DcacheRegion((vm_offset_t)b, WIFI_RXBUF_BYTES);
            return;
        }
    }
}

/*
 * Round 115: the next item of a completion ring (0 tx, 1 rx) is all there when its words XOR to 0 and its epoch is
 * the ring's own count from 1, modulo 253 (the shared flags ask for xorcsum; dhd_prot_d2h_sync_xorcsum): the write
 * index can be seen before the item is. Not yet: 0, and the next look reads it again; after 25 looks it is taken as
 * it is, and after eight of those nothing is checked any more.
 */
static int
wifi_cpl_ready(unsigned k, const uint8_t *c, unsigned size)
{
    uint32_t x = 0;
    if (!wifi_sta_mode) return 1;
    for (unsigned i = 0; i < size; i += 4) x ^= wifi_le32(c + i);
    if ((x || c[3] != (uint8_t)((1 + wifi_cpl_seq[k]) % 253)) && wifi_cpl_odd < 8) {
        if (++wifi_cpl_torn[k] < 25) return 0;
        wlog("mode 26: an item of the %s completion ring never came whole (type %#x, XOR %s, epoch %u for %u)%s\n",
            k ? "rx" : "tx", c[0], x ? "not 0" : "0", c[3], (1 + wifi_cpl_seq[k]) % 253,
            ++wifi_cpl_odd == 8 ? ": no longer checked" : "");
    }
    wifi_cpl_torn[k] = 0;
    wifi_cpl_seq[k]++;
    wifi_cpl_at[k] = (wifi_cpl_at[k] + 1) % wifi_rings[3 + k].items;
    return 1;
}

/* What was written while nobody read (between two links) is passed over, and counted. */
static void
wifi_cpl_skip(unsigned k, uint32_t to)
{
    wifi_cpl_seq[k] += (to + wifi_rings[3 + k].items - wifi_cpl_at[k]) % wifi_rings[3 + k].items;
    wifi_cpl_at[k] = to;
    wifi_cpl_torn[k] = 0;
}

/*
 * One look at the rings: control completions (events, the flow ring's
 * creation), transmit and receive completions; used event and receive
 * buffers posted again, read indices given back. -1 on a failed access.
 */
static int
wifi_join_look(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next, struct wifi_join_state *j)
{
    uint64_t deadline;
    clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
    /* Round 144: while the link is served, the write indices alone, and only the items that are new are made
     * coherent (round 110: the three rings whole, 48 KiB at each look); buffers when read. */
    const int light = wifi_serving && wifi_light;
    if (light ? wifi_ring_view(regions, info, last, deadline) :
        wifi_host_view(regions, info, d2h_mb, last, deadline)) return -1;
    if (!wifi_serving)
        FlushPoC_DcacheRegion((vm_offset_t)wifi_host, wifi_host_bytes);
    else if (!light)
        FlushPoC_DcacheRegion((vm_offset_t)wifi_host + wifi_rings[2].offset,
            wifi_rings[4].offset + (unsigned long)wifi_rings[4].items * wifi_rings[4].size - wifi_rings[2].offset);
    unsigned posted = 0, reposted = 0;
    const uint32_t upto = last->d2h_count;
    if (upto - wifi_d2h_parsed >= wifi_rings[2].items) wifi_d2h_parsed = upto - (wifi_rings[2].items - 1);
    if (light) wifi_ring_flush(2, wifi_d2h_parsed % wifi_rings[2].items, upto % wifi_rings[2].items);
    for (; wifi_d2h_parsed < upto; wifi_d2h_parsed++) {
        const uint8_t *c = wifi_host + wifi_rings[2].offset + wifi_rings[2].size * (wifi_d2h_parsed % wifi_rings[2].items);
        const uint32_t id = wifi_le32(c + 4);
        if (c[0] == 0x0e && id >= 3 && id <= 6) {
            const unsigned length = c[12] | c[13] << 8;
            wifi_events_held &= ~(1u << id);
            if (wifi_serving) FlushPoC_DcacheRegion((vm_offset_t)wifi_host + wifi_host_buffer(id), 0x800u);
            if (length <= 0x800u) wifi_join_event(j, wifi_host + wifi_host_buffer(id), length);
            wifi_host_event_post((*next)++, id);
            posted++;
        } else if (c[0] == 0x04) {      /* MSG_TYPE_FLOW_RING_CREATE_CMPLT */
            wifi_join_flow_created(j, (unsigned)(c[8] | c[9] << 8));
        } else if (c[0] == 0x06) {      /* MSG_TYPE_FLOW_RING_DELETE_CMPLT (mode 26) */
            wifi_flow_gone = (int)(c[8] | c[9] << 8) + 1;
        } else if (c[0] == 0x0c && id >= 1 && id <= 12) {
            wifi_ioctls_held &= ~(1u << id);
        } else {
            wifi_deep_item(c);
        }
    }
    /* Event buffers an ioctl's wait read (wifi_host_var) go back here too. */
    for (unsigned id = 3; id <= 6; id++) {
        if (wifi_events_held & (1u << id)) continue;
        wifi_host_event_post((*next)++, id);
        posted++;
    }
    if (!light || last->d2h_write[0] != j->ctl_given) {
        if (wifi_tcm_set(regions, info[4], last->d2h_write[0], deadline)) return -1;
        j->ctl_given = last->d2h_write[0];
    }
    if (posted) {
        const unsigned windex = *next % wifi_rings[0].items;
        CleanPoC_DcacheRegion((vm_offset_t)wifi_host + wifi_rings[0].offset,
            (unsigned long)wifi_rings[0].items * wifi_rings[0].size);
        if (wifi_tcm_set(regions, info[1], windex, deadline) ||
            wifi_bp_write(regions, WIFI_PCIE_CORE + WIFI_H2D_DB0, 0xff000000u | windex, deadline)) return -1;
    }
    const uint32_t tx_w = last->d2h_write[1], rx_w = last->d2h_write[2];
    if (tx_w < wifi_rings[3].items && tx_w != j->tx_seen) {
        if (light) wifi_ring_flush(3, j->tx_seen, tx_w);
        for (; j->tx_seen != tx_w; j->tx_seen = (j->tx_seen + 1) % wifi_rings[3].items) {
            const uint8_t *c = wifi_host + wifi_rings[3].offset + wifi_rings[3].size * j->tx_seen;
            if (!wifi_cpl_ready(0, c, wifi_rings[3].size)) break;
            if (c[0] != 0x10) continue;         /* MSG_TYPE_TX_STATUS */
            const uint32_t id = wifi_le32(c + 4);
            const unsigned slot = (id - 0x400u) % WIFI_TX_ITEMS;
            if ((j->tx_busy >> slot & 1u) && j->tx_id[slot] == id) j->tx_busy &= ~(1ull << slot);
            else j->tx_late++;
            j->tx_done++;
            if (c[8] | c[9] << 8) j->tx_bad++;
        }
        if (wifi_tcm_set(regions, info[4] + 4, j->tx_seen, deadline)) return -1;
    }
    if (rx_w < wifi_rings[4].items && rx_w != j->rx_read) {
        if (light) wifi_ring_flush(4, j->rx_read, rx_w);
        for (; j->rx_read != rx_w; j->rx_read = (j->rx_read + 1) % wifi_rings[4].items) {
            const uint8_t *c = wifi_host + wifi_rings[4].offset + wifi_rings[4].size * j->rx_read;
            const uint32_t id = wifi_le32(c + 4);
            if (!wifi_cpl_ready(1, c, wifi_rings[4].size)) break;
            j->rx_items++;
            if (j->rx_described < 6) {
                /* type, request id, status, length, offset and flags; of the frame only its EtherType */
                const unsigned dlen = c[14] | c[15] << 8, doff = c[16] | c[17] << 8;
                unsigned ethertype = 0;
                if (c[0] == 0x12 && id >= 0x100u && id < 0x100u + wifi_rxbufs && dlen >= 14 &&
                    doff + dlen <= wifi_rxbuf_len) {
                    const uint8_t *f = wifi_host + wifi_rxbuf_off + WIFI_RXBUF_BYTES * (id - 0x100u) + doff;
                    ethertype = (unsigned)(f[12] << 8 | f[13]);
                }
                j->rx_described++;
                wlog("mode 23: receive completion %u: type %#x id %#x status %u length %u offset %u flags %#x; "
                    "EtherType %#x\n", j->rx_items, c[0], id, (unsigned)(c[8] | c[9] << 8), dlen, doff,
                    (unsigned)(c[18] | c[19] << 8), ethertype);
            }
            if (c[0] != 0x12 || id < 0x100u || id >= 0x100u + wifi_rxbufs) continue;   /* MSG_TYPE_RX_CMPLT */
            j->rx_cmplt++;
            const unsigned k = id - 0x100u, len = c[14] | c[15] << 8, off = c[16] | c[17] << 8;
            /* Round 174: as much of the buffer as is read below, not its 2 KiB for each acknowledgement of 66 bytes */
            if (wifi_serving)
                FlushPoC_DcacheRegion((vm_offset_t)wifi_host + wifi_rxbuf_off + WIFI_RXBUF_BYTES * k,
                    off + len + 14 < WIFI_RXBUF_BYTES ? off + len + 14 : WIFI_RXBUF_BYTES);
            if (len >= 14 && off + len <= wifi_rxbuf_len)
                wifi_join_rx(j, wifi_host + wifi_rxbuf_off + WIFI_RXBUF_BYTES * k + off, len);
            const uint8_t *kind = wifi_host + wifi_rxbuf_off + WIFI_RXBUF_BYTES * k + (off + 14 <= wifi_rxbuf_len ? off : 0);
            if (wifi_brcmfmac && (!wifi_serving || (kind[12] == 0x88 && kind[13] == 0x8e))) {
                /* round 109: read, so filled again (the host's until it is posted) for wifi_join_sniff; while the
                 * link is served only EAPOL frames (round 115: a later join must not find an old one) */
                memset(wifi_host + wifi_rxbuf_off + WIFI_RXBUF_BYTES * k, WIFI_RX_FILL, WIFI_RXBUF_BYTES);
                CleanPoC_DcacheRegion((vm_offset_t)wifi_host + wifi_rxbuf_off + WIFI_RXBUF_BYTES * k, WIFI_RXBUF_BYTES);
            }
            uint8_t *e = wifi_host + wifi_rings[1].offset + wifi_rings[1].size * (j->rx_next % wifi_rings[1].items);
            const uint64_t pa = wifi_host_pa + wifi_rxbuf_off + (uint64_t)WIFI_RXBUF_BYTES * k;
            memset(e, 0, wifi_rings[1].size);
            e[0] = 0x11;
            e[3] = (uint8_t)((1 + j->rx_next) % 253);
            wifi_put(e + 4, id, 4);
            wifi_put(e + 10, wifi_rxbuf_len, 2);
            wifi_put(e + 24, (uint32_t)pa, 4);
            wifi_put(e + 28, (uint32_t)(pa >> 32), 4);
            j->rx_next++;
            reposted++;
        }
        if (wifi_tcm_set(regions, info[4] + 8, j->rx_read, deadline)) return -1;
    }
    if (reposted) {
        /* Round 174: the items posted now, not the 16 KiB of the ring at each pass that received something */
        const unsigned items = wifi_rings[1].items, size = wifi_rings[1].size, w = j->rx_next % items;
        const unsigned from = (w + items - reposted % items) % items, first = reposted < items - from ? reposted : items - from;
        CleanPoC_DcacheRegion((vm_offset_t)wifi_host + wifi_rings[1].offset + size * from, (unsigned long)size * first);
        if (reposted > first)
            CleanPoC_DcacheRegion((vm_offset_t)wifi_host + wifi_rings[1].offset, (unsigned long)size * (reposted - first));
        if (wifi_tcm_set(regions, info[1] + 4, w, deadline) ||
            wifi_bp_write(regions, WIFI_PCIE_CORE + WIFI_H2D_DB0, 0xff000000u | w, deadline)) return -1;
    }
    return 0;
}

/* Flow ring 2, the first after the two common rings, for the network: as
 * dhd_prot_flow_ring_create, its indices zeroed first. */
static int
wifi_join_flow(struct wifi_region *regions, const uint32_t *info, unsigned *next, struct wifi_join_state *j)
{
    uint64_t deadline;
    const uint64_t pa = wifi_host_pa + WIFI_HOST_TXRING;
    memset(wifi_host + WIFI_HOST_TXRING, 0, WIFI_TX_ITEMS * WIFI_TX_ITEM);
    CleanPoC_DcacheRegion((vm_offset_t)wifi_host + WIFI_HOST_TXRING, WIFI_TX_ITEMS * WIFI_TX_ITEM);
    const unsigned item = (*next)++, windex = (item + 1) % wifi_rings[0].items;
    uint8_t *e = wifi_host + wifi_rings[0].offset + wifi_rings[0].size * (item % wifi_rings[0].items);
    memset(e, 0, wifi_rings[0].size);
    e[0] = 0x03;                                /* MSG_TYPE_FLOW_RING_CREATE */
    e[3] = (uint8_t)((254 + item) % 253);
    wifi_put(e + 4, 0x300u, 4);
    memcpy(e + 8, j->aa, 6);
    memcpy(e + 14, j->spa, 6);
    e[20] = (uint8_t)wifi_tid;                  /* tid */
    wifi_put(e + 22, 2, 2);                     /* flow_ring_id */
    wifi_put(e + 28, WIFI_TX_ITEMS, 2);
    wifi_put(e + 30, WIFI_TX_ITEM, 2);
    wifi_put(e + 32, (uint32_t)pa, 4);
    wifi_put(e + 36, (uint32_t)(pa >> 32), 4);
    CleanPoC_DcacheRegion((vm_offset_t)wifi_host + wifi_rings[0].offset,
        (unsigned long)wifi_rings[0].items * wifi_rings[0].size);
    clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
    if (wifi_tcm_set(regions, info[1] + 8, 0, deadline) || wifi_tcm_set(regions, info[2] + 8, 0, deadline) ||
        wifi_tcm_set(regions, info[1], windex, deadline) ||
        wifi_bp_write(regions, WIFI_PCIE_CORE + WIFI_H2D_DB0, 0xff000000u | windex, deadline)) return -1;
    j->flow_asked = 1;
    wlog("mode 23: flow ring 2 asked for (%u items of %u bytes, tid %u), write index %u\n", WIFI_TX_ITEMS,
        WIFI_TX_ITEM, wifi_tid, windex);
    return 0;
}

/*
 * Mode 26: flow ring 2 deleted after a link ends, so that the next join can create it again
 * (MSG_TYPE_FLOW_RING_DELETE, tx_flowring_delete_request_t: flow_ring_id at 8, reason at 10, as
 * dhd_prot_flow_ring_delete). Its completion (0x06) is waited for up to 1 s.
 */
static int
wifi_join_flow_delete(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next, struct wifi_join_state *j)
{
    uint64_t deadline;
    const unsigned item = (*next)++, windex = (item + 1) % wifi_rings[0].items;
    uint8_t *e = wifi_host + wifi_rings[0].offset + wifi_rings[0].size * (item % wifi_rings[0].items);
    memset(e, 0, wifi_rings[0].size);
    e[0] = 0x05;                                /* MSG_TYPE_FLOW_RING_DELETE */
    e[3] = (uint8_t)((254 + item) % 253);
    wifi_put(e + 4, 0x301u, 4);
    wifi_put(e + 8, 2, 2);                      /* flow_ring_id */
    CleanPoC_DcacheRegion((vm_offset_t)wifi_host + wifi_rings[0].offset,
        (unsigned long)wifi_rings[0].items * wifi_rings[0].size);
    wifi_flow_gone = 0;
    clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
    if (wifi_tcm_set(regions, info[1], windex, deadline) ||
        wifi_bp_write(regions, WIFI_PCIE_CORE + WIFI_H2D_DB0, 0xff000000u | windex, deadline)) return -1;
    unsigned waited = 0;
    for (; waited < 1000 && !wifi_flow_gone; waited += 20) {
        if (wifi_join_look(regions, info, d2h_mb, last, next, j)) return -1;
        if (!wifi_flow_gone) delay_for_interval(20, NSEC_PER_MSEC);
    }
    if (wifi_flow_gone)
        wlog("mode 26: flow ring 2 deleted: status %d\n", wifi_flow_gone - 1);
    else
        wlog("mode 26: flow ring 2 delete not answered within %u ms\n", waited);
    j->flow_ok = 0;
    return 0;
}

/* One frame on flow ring 2: its Ethernet header in the item
 * (host_txbuf_post_t), the rest in a transmit buffer. The firmware sees it
 * once wifi_tx_ring has told it so. 1: not taken. */
static int
wifi_tx_put(struct wifi_join_state *j, const uint8_t dst[6], unsigned ethertype, const uint8_t *payload, unsigned len)
{
    if (!j->flow_ok || len > wifi_txbuf_bytes) return 1;
    const unsigned slot = j->tx_w % WIFI_TX_ITEMS, buffer = j->tx_w % wifi_txbufs;
    uint8_t *e = wifi_host + WIFI_HOST_TXRING + WIFI_TX_ITEM * slot;
    uint8_t *b = wifi_host + wifi_txbuf_off + wifi_txbuf_bytes * buffer;
    const uint64_t pa = wifi_host_pa + wifi_txbuf_off + (uint64_t)wifi_txbuf_bytes * buffer;
    memcpy(b, payload, len);
    memset(e, 0, WIFI_TX_ITEM);
    e[0] = 0x0f;                                /* MSG_TYPE_TX_POST */
    e[3] = (uint8_t)((1 + j->tx_w) % 253);
    wifi_put(e + 4, 0x400u + j->tx_w, 4);
    memcpy(e + 8, dst, 6);
    memcpy(e + 14, j->spa, 6);
    e[20] = (uint8_t)(ethertype >> 8);
    e[21] = (uint8_t)ethertype;
    e[22] = (uint8_t)(0x01u | wifi_tid << 5);   /* an 802.3 frame, the flow ring's priority */
    e[23] = 1;                                  /* one segment */
    wifi_put(e + 32, (uint32_t)pa, 4);
    wifi_put(e + 36, (uint32_t)(pa >> 32), 4);
    wifi_put(e + 42, len, 2);
    CleanPoC_DcacheRegion((vm_offset_t)b, len);
    CleanPoC_DcacheRegion((vm_offset_t)e, WIFI_TX_ITEM);
    j->tx_id[slot] = 0x400u + j->tx_w;
    j->tx_busy |= 1ull << slot;
    j->tx_w++;
    return 0;
}

/* Flow ring 2's write index and its doorbell: what was put on the ring so far is the firmware's. -1: a failed access. */
static int
wifi_tx_ring(struct wifi_region *regions, const uint32_t *info, const struct wifi_join_state *j)
{
    uint64_t deadline;
    clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
    if (wifi_tcm_set(regions, info[1] + 8, j->tx_w % WIFI_TX_ITEMS, deadline) ||
        wifi_bp_write(regions, WIFI_PCIE_CORE + WIFI_H2D_DB0, 0xff000000u | (j->tx_w % WIFI_TX_ITEMS), deadline))
        return -1;
    return 0;
}

/* One frame, sent at once: the handshake's, and the ones of the modes that serve no link. */
static int
wifi_join_send(struct wifi_region *regions, const uint32_t *info, struct wifi_join_state *j, const uint8_t dst[6],
    unsigned ethertype, const uint8_t *payload, unsigned len)
{
    const int r = wifi_tx_put(j, dst, ethertype, payload, len);
    return r ? r : wifi_tx_ring(regions, info, j);
}

/* The EAPOL-Key MIC: HMAC-SHA1 with the KCK over the frame, its MIC field zero. */
static void
wifi_eapol_mic(const uint8_t kck[16], const uint8_t *frame, unsigned len, uint8_t out[16])
{
    static uint8_t copy[512];
    uint8_t mac[20];
    memset(out, 0, 16);
    if (len > sizeof(copy) || len < 97) return;
    memcpy(copy, frame, len);
    memset(copy + 81, 0, 16);
    const uint8_t *parts[1] = { copy };
    const size_t lens[1] = { len };
    b2l_hmac_sha1(kck, 16, parts, lens, 1, mac);
    memcpy(out, mac, 16);
    memset(mac, 0, sizeof(mac));
    memset(copy, 0, len);
}

/*
 * The waiting EAPOL frame: message 1 (pairwise, ack, no MIC) gets message 2
 * with our SNonce and RSN element; message 3 (pairwise, ack, MIC, install)
 * is checked (its MIC with the KCK: the passphrase is right only then; its
 * ANonce), its key data unwrapped with the KEK for the group key, and gets
 * message 4. -1 on a failed access.
 */
static int
wifi_join_handshake(struct wifi_region *regions, const uint32_t *info, struct wifi_join_state *j)
{
    const uint8_t *f = j->eapol;
    const unsigned len = j->eapol_len;
    if (j->open || len < 99 || f[1] != 3 || f[4] != 2) {
        j->eapol_other++;
        return 0;
    }
    const unsigned body = (unsigned)(f[2] << 8 | f[3]), ki = (unsigned)(f[5] << 8 | f[6]);
    const unsigned kdl = (unsigned)(f[97] << 8 | f[98]);
    if (4 + body > len || 99 + kdl > 4 + body || (ki & 7u) != 2) {
        j->eapol_other++;
        return 0;
    }
    if ((ki & 0x0008u) && (ki & 0x0080u) && !(ki & 0x0100u)) {
        j->msg1++;
        /* Round 144: on a link that is served the network renews the pairwise key this way (hostapd's
         * wpa_ptk_rekey, some routers once an hour). Message 1 proves nothing about who sent it, so the key in use
         * and the replay counter stay as they are: the new key is made beside them, until message 3. */
        const int again = j->keyed != 0;
        uint8_t *ptk = again ? j->new_ptk : j->ptk, *anonce = again ? j->new_anonce : j->anonce;
        uint8_t *snonce = again ? j->new_snonce : j->snonce;
        unsigned *have = again ? &j->have_new : &j->have_ptk;
        if (!*have || memcmp(anonce, f + 17, 32)) {
            uint8_t data[76];
            memcpy(anonce, f + 17, 32);
            if (again || !j->have_snonce) {
                read_frandom(snonce, 32);
                if (!again) j->have_snonce = 1;
            }
            const int a = memcmp(j->aa, j->spa, 6) < 0, n = memcmp(anonce, snonce, 32) < 0;
            memcpy(data, a ? j->aa : j->spa, 6);
            memcpy(data + 6, a ? j->spa : j->aa, 6);
            memcpy(data + 12, n ? anonce : snonce, 32);
            memcpy(data + 44, n ? snonce : anonce, 32);
            b2l_prf_sha1(j->pmk, 32, "Pairwise key expansion", data, 76, ptk, 48);
            memset(data, 0, sizeof(data));
            *have = 1;
        }
        if (!again) memcpy(j->replay, f + 9, 8);
        uint8_t m[4 + 95 + 22];
        memset(m, 0, sizeof(m));
        m[0] = 1;
        m[1] = 3;
        m[3] = 95 + 22;
        m[4] = 2;
        m[5] = 0x01;                            /* key info: HMAC-SHA1/AES, pairwise, MIC */
        m[6] = 0x0a;
        memcpy(m + 9, f + 9, 8);
        memcpy(m + 17, snonce, 32);
        m[98] = 22;
        memcpy(m + 99, j->ie, 22);
        wifi_eapol_mic(ptk, m, sizeof(m), m + 81);
        const int r = wifi_join_send(regions, info, j, j->aa, 0x888eu, m, sizeof(m));
        memset(m, 0, sizeof(m));
        if (r < 0) return -1;
        if (r == 0) j->msg2++;
        if (j->msg1 <= 3) wlog("mode 23: 4-way message 1 received, message 2 %s\n", r == 0 ? "sent" : "not sent");
        return 0;
    }
    if ((ki & 0x0008u) && (ki & 0x0080u) && (ki & 0x0100u) && (ki & 0x0040u)) {
        j->msg3++;
        uint8_t check[16];
        wifi_eapol_mic(j->ptk, f, 4 + body, check);
        int mic_ok = j->have_ptk && !memcmp(check, f + 81, 16) && !memcmp(f + 17, j->anonce, 32);
        /* round 144: of the key being renewed, or sent again because our message 4 got lost; never an old one */
        const int fresh = !mic_ok && j->keyed && j->have_new;
        if (fresh) {
            wifi_eapol_mic(j->new_ptk, f, 4 + body, check);
            mic_ok = !memcmp(check, f + 81, 16) && !memcmp(f + 17, j->new_anonce, 32);
        }
        if (j->keyed && memcmp(f + 9, j->replay, 8) <= 0) mic_ok = 0;
        memset(check, 0, sizeof(check));
        if (!mic_ok && j->keyed) {
            if (j->group_bad++ < 4)
                wlog("mode 25: a pairwise key message did not check (MIC, nonce or replay counter): ignored\n");
            return 0;
        }
        if (!mic_ok) {
            if (j->mic_bad++ == 0)
                wlog("mode 23: 4-way message 3's MIC does not verify: the password in the private record is not "
                    "this network's\n");
            return 0;
        }
        if (!(ki & 0x1000u) || kdl < 24 || kdl % 8 || kdl > 256) {
            if (j->unwrap_bad++ == 0) wlog("mode 23: 4-way message 3 has no encrypted key data (%u bytes)\n", kdl);
            return 0;
        }
        uint8_t plain[248], gtk[32];
        unsigned gtk_id = 0, gtk_len = 0;
        if (!b2l_aes_unwrap((fresh ? j->new_ptk : j->ptk) + 16, f + 99, kdl / 8 - 1, plain)) {
            if (j->unwrap_bad++ == 0) wlog("mode 23: 4-way message 3's key data does not unwrap with the KEK\n");
            return 0;
        }
        for (unsigned p = 0; p + 2 <= kdl - 8; p += 2u + plain[p + 1]) {
            const unsigned t = plain[p], l = plain[p + 1];
            if (p + 2 + l > kdl - 8) break;
            if (t == 0xdd && l >= 6 + 16 && l - 6 <= 32 && plain[p + 2] == 0 && plain[p + 3] == 0x0f &&
                plain[p + 4] == 0xac && plain[p + 5] == 1) {
                gtk_id = plain[p + 6] & 3u;
                gtk_len = l - 6;
                memcpy(gtk, plain + p + 8, gtk_len);
            }
        }
        memset(plain, 0, sizeof(plain));
        if (fresh) {
            memcpy(j->ptk, j->new_ptk, 48);
            memcpy(j->anonce, j->new_anonce, 32);
            memset(j->new_ptk, 0, sizeof(j->new_ptk));
            j->have_new = 0;
            j->ptk_pending = 1;
        }
        /* A key already in use is never set again (its packet numbers would start over, and what was heard once could
         * be sent to us twice): on a served link the group key only when it is another one. Its first 16 bytes tell;
         * the rest of a TKIP one changed places when it was set. */
        if (gtk_len && (!j->keyed || (fresh && (gtk_id != j->gtk_id || gtk_len != j->gtk_len ||
            memcmp(gtk, j->gtk, 16))))) {
            j->gtk_id = gtk_id;
            j->gtk_len = gtk_len;
            memcpy(j->gtk, gtk, gtk_len);
            j->gtk_pending = j->keyed != 0;
        }
        memset(gtk, 0, sizeof(gtk));
        if (!j->keyed || j->gtk_pending) memcpy(j->gtk_rsc, f + 65, 8);
        memcpy(j->replay, f + 9, 8);
        uint8_t m[4 + 95];
        memset(m, 0, sizeof(m));
        m[0] = 1;
        m[1] = 3;
        m[3] = 95;
        m[4] = 2;
        m[5] = 0x03;                            /* key info: HMAC-SHA1/AES, pairwise, MIC, secure */
        m[6] = 0x0a;
        memcpy(m + 9, j->replay, 8);
        wifi_eapol_mic(j->ptk, m, sizeof(m), m + 81);
        const int r = wifi_join_send(regions, info, j, j->aa, 0x888eu, m, sizeof(m));
        if (r < 0) return -1;
        if (r == 0 && j->msg4++ == 0) j->msg4_tx = j->tx_w;
        if (r == 0 && j->ptk_pending) j->ptk_after = j->tx_w;
        wlog("mode 23: 4-way message 3 received, its MIC verified (the password is right); group key of %u "
            "bytes, key id %u; message 4 %s\n", j->gtk_len, j->gtk_id, r == 0 ? "sent" : "not sent");
        return 0;
    }
    if (!(ki & 0x0008u) && (ki & 0x0080u) && (ki & 0x0100u) && (ki & 0x0200u) && (ki & 0x1000u) && j->keyed) {
        /* Round 110: the group key handshake, while the link is served. Message 1 carries the network's new
         * group key wrapped with the KEK, under the KCK's MIC and a replay counter above the last; message 2
         * answers, and the key is set by wifi_service. */
        j->group_msgs++;
        uint8_t check[16], plain[248], gtk[32];
        unsigned gtk_id = 0, gtk_len = 0;
        wifi_eapol_mic(j->ptk, f, 4 + body, check);
        const int mic_ok = !memcmp(check, f + 81, 16) && memcmp(f + 9, j->replay, 8) > 0;
        memset(check, 0, sizeof(check));
        memset(plain, 0, sizeof(plain));
        if (mic_ok && kdl >= 24 && kdl % 8 == 0 && kdl <= 256 &&
            b2l_aes_unwrap(j->ptk + 16, f + 99, kdl / 8 - 1, plain)) {
            for (unsigned p = 0; p + 2 <= kdl - 8; p += 2u + plain[p + 1]) {
                const unsigned t = plain[p], l = plain[p + 1];
                if (p + 2 + l > kdl - 8) break;
                if (t == 0xdd && l >= 6 + 16 && l - 6 <= 32 && plain[p + 2] == 0 && plain[p + 3] == 0x0f &&
                    plain[p + 4] == 0xac && plain[p + 5] == 1) {
                    gtk_id = plain[p + 6] & 3u;
                    gtk_len = l - 6;
                    memcpy(gtk, plain + p + 8, gtk_len);
                }
            }
        }
        memset(plain, 0, sizeof(plain));
        if (!gtk_len) {
            if (j->group_bad++ < 4)
                wlog("mode 25: a group key message did not check (MIC, replay counter or key data): ignored\n");
            return 0;
        }
        /* Round 174: message 1 again (our answer did not get there) is answered again, but its key is in use: not set a
         * second time, as after message 3 above. */
        const int another = gtk_id != j->gtk_id || gtk_len != j->gtk_len || memcmp(gtk, j->gtk, 16);
        if (another) {
            j->gtk_id = gtk_id;
            j->gtk_len = gtk_len;
            memcpy(j->gtk, gtk, gtk_len);
            memcpy(j->gtk_rsc, f + 65, 8);
        }
        memset(gtk, 0, sizeof(gtk));
        memcpy(j->replay, f + 9, 8);
        uint8_t m[4 + 95];
        memset(m, 0, sizeof(m));
        m[0] = 1;
        m[1] = 3;
        m[3] = 95;
        m[4] = 2;
        m[5] = 0x03;                            /* key info: HMAC-SHA1/AES, MIC, secure; a group message */
        m[6] = 0x02;
        memcpy(m + 9, j->replay, 8);
        wifi_eapol_mic(j->ptk, m, sizeof(m), m + 81);
        const int r = wifi_join_send(regions, info, j, j->aa, 0x888eu, m, sizeof(m));
        if (r < 0) return -1;
        if (another) j->gtk_pending = 1;
        wlog("mode 25: group key message 1 received, its MIC verified; group key of %u bytes, key id %u%s; message 2 "
            "%s\n", j->gtk_len, j->gtk_id, another ? "" : ", in use already", r == 0 ? "sent" : "not sent");
        return 0;
    }
    j->eapol_other++;
    return 0;
}

/* A key into the firmware: "wsec_key" with a wl_wsec_key_t (brcmf_wsec_key_le). */
static int
wifi_join_key(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next, unsigned index, const uint8_t *key, unsigned len, unsigned algo, unsigned flags,
    const uint8_t *rsc, const uint8_t ea[6], int *status)
{
    const uint8_t *answer = NULL;
    unsigned bytes = 0;
    uint8_t k[164];
    memset(k, 0, sizeof(k));
    wifi_put(k, index, 4);
    wifi_put(k + 4, len, 4);
    memcpy(k + 8, key, len);
    wifi_put(k + 112, algo, 4);
    wifi_put(k + 116, flags, 4);
    if (rsc) {
        wifi_put(k + 132, 1, 4);                /* iv_initialized */
        wifi_put(k + 140, (uint32_t)rsc[2] | (uint32_t)rsc[3] << 8 | (uint32_t)rsc[4] << 16 | (uint32_t)rsc[5] << 24, 4);
        wifi_put(k + 144, (uint32_t)rsc[0] | (uint32_t)rsc[1] << 8, 2);
    }
    memcpy(k + 156, ea, 6);
    int r = wifi_host_repost(regions, info, last, *next, 11);
    if (r < 0) return -1;
    *next += (unsigned)r;
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 23", (*next)++, 263, "wsec_key", k, sizeof(k),
        9 + sizeof(k), WIFI_HOST_IOVAR_IN + 0x200u, &answer, &bytes, status);
    memset(k, 0, sizeof(k));
    memset(wifi_host + WIFI_HOST_IOVAR_IN + 0x200u, 0, 0x200u);     /* the key leaves the DMA input too */
    CleanPoC_DcacheRegion((vm_offset_t)wifi_host + WIFI_HOST_IOVAR_IN + 0x200u, 0x200u);
    return r;
}

static int
wifi_join_set(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next, unsigned cmd, const char *name, const uint8_t *value, unsigned value_bytes, unsigned in_off,
    int *status)
{
    const uint8_t *answer = NULL;
    unsigned bytes = 0;
    int r = wifi_host_repost(regions, info, last, *next, 11);
    if (r < 0) return -1;
    *next += (unsigned)r;
    const unsigned length = cmd == 263 ? (unsigned)strlen(name) + 1 + value_bytes : value_bytes;
    return wifi_host_var(regions, info, d2h_mb, last, "mode 23", (*next)++, cmd, name, value, value_bytes, length,
        WIFI_HOST_IOVAR_IN + in_off, &answer, &bytes, status);
}

/*
 * Round 108. Boot 107 (5 GHz): the firmware counted four data frames of 113
 * bytes as received (rxframe 4, rxbyte 452 = 4 x (Ethernet 14 + EAPOL 99),
 * the network's four copies of message 1) with wsec_restrict 0 and
 * eap_restrict 1, and still the host read no rx completion. Mode 24 fills
 * the receive buffers with 0xa5 before posting them; before and after the
 * join the host looks whether the device wrote into any of them, and whether
 * anything is in the rx completion ring. Written without a completion: the
 * frames cross the bus and only their completion is missing. Nothing
 * written: they stop inside the device. Only counts and offsets are logged,
 * never the bytes (they hold addresses).
 */
static void
wifi_rx_scan(const char *when)
{
    unsigned written = 0, eapol = 0, items = 0, first_item = 0, first_type = 0;
    FlushPoC_DcacheRegion((vm_offset_t)wifi_host + wifi_rxbuf_off, (unsigned long)wifi_rxbufs * WIFI_RXBUF_BYTES);
    for (unsigned k = 0; k < wifi_rxbufs; k++) {
        const uint8_t *b = wifi_host + wifi_rxbuf_off + (size_t)WIFI_RXBUF_BYTES * k;
        unsigned first = WIFI_RXBUF_BYTES, end = 0, differ = 0, type_at = WIFI_RXBUF_BYTES;
        for (unsigned i = 0; i < WIFI_RXBUF_BYTES; i++) {
            if (b[i] == WIFI_RX_FILL) continue;
            if (first == WIFI_RXBUF_BYTES) first = i;
            end = i + 1;
            differ++;
        }
        if (!differ) continue;
        for (unsigned i = first; i + 1 < end; i++) {
            if (b[i] == 0x88 && b[i + 1] == 0x8e) {
                type_at = i;
                break;
            }
        }
        eapol += type_at < WIFI_RXBUF_BYTES;
        if (written++ < 4) {
            if (type_at < WIFI_RXBUF_BYTES)
                wlog("mode 24: %s: receive buffer %u written at bytes %u to %u (%u differ from the fill); the EAPOL "
                    "type at byte %u\n", when, k, first, end, differ, type_at);
            else
                wlog("mode 24: %s: receive buffer %u written at bytes %u to %u (%u differ from the fill); no EAPOL "
                    "type\n", when, k, first, end, differ);
        }
    }
    FlushPoC_DcacheRegion((vm_offset_t)wifi_host + wifi_rings[4].offset,
        (unsigned long)wifi_rings[4].items * wifi_rings[4].size);
    for (unsigned k = 0; k < wifi_rings[4].items; k++) {
        const uint8_t *e = wifi_host + wifi_rings[4].offset + wifi_rings[4].size * k;
        unsigned any = 0;
        for (unsigned i = 0; i < wifi_rings[4].size; i++) any |= e[i];
        if (!any) continue;
        if (!items++) {
            first_item = k;
            first_type = e[0];
        }
    }
    wlog("mode 24: %s: the device wrote into %u of the %u receive buffers (%u with the EAPOL type 0x888e); rx "
        "completion ring: %u items not zero (the first at %u, type %#x)\n", when, written, wifi_rxbufs, eapol, items,
        first_item, first_type);
}

/*
 * Round 101: boots 99 and 100 joined (link up, every receive buffer taken)
 * and received nothing before the network gave up (reason 15). The
 * firmware's own counters ("counters": wl_cnt_info_t, a version and a
 * length, then xtlvs of an id, a length and 32-bit counts) say whether the
 * radio heard the network's frames and where they were dropped. Numbers
 * only: no name or address is in them.
 */
static void
wifi_join_counters(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next, const char *when)
{
    const uint8_t *answer = NULL;
    unsigned bytes = 0;
    int status = 0;
    int r = wifi_host_repost(regions, info, last, *next, 11);
    if (r < 0) return;
    *next += (unsigned)r;
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 24", (*next)++, 262, "counters", NULL, 0, 2048,
        WIFI_HOST_IOVAR_IN + 0x600u, &answer, &bytes, &status);
    if (r || status || bytes < 4 || answer == NULL) {
        wlog("mode 24: counters %s: no answer (%d, status %d, %u bytes)\n", when, r, status, bytes);
        return;
    }
    const unsigned version = (unsigned)answer[0] | (unsigned)answer[1] << 8;
    const unsigned datalen = (unsigned)answer[2] | (unsigned)answer[3] << 8;
    const unsigned end = 4 + datalen < bytes ? 4 + datalen : bytes;
    wlog("mode 24: counters %s: version %u, %u bytes of data, %u in the answer\n", when, version, datalen, bytes);
    for (unsigned at = 4, n = 0; at + 4 <= end && n < 16; n++) {
        const unsigned id = (unsigned)answer[at] | (unsigned)answer[at + 1] << 8;
        const unsigned len = (unsigned)answer[at + 2] | (unsigned)answer[at + 3] << 8;
        if (at + 4 + len > end) {
            wlog("mode 24: counters %s: xtlv %#x of %u bytes runs past the answer\n", when, id, len);
            break;
        }
        wlog("mode 24: counters %s: xtlv %#x, %u bytes\n", when, id, len);
        for (unsigned w = 0; w < len / 4 && w < 64; w += 16) {
            char line[16 * 11 + 1];
            size_t o = 0;
            line[0] = 0;
            for (unsigned k = w; k < w + 16 && k < len / 4 && o < sizeof(line); k++)
                o += (size_t)snprintf(line + o, sizeof(line) - o, " %u", wifi_le32(answer + at + 4 + 4 * k));
            wlog("mode 24: counters %s: xtlv %#x words from %u:%s\n", when, id, w, line);
        }
        at += 4 + ((len + 3) & ~3u);
    }
}

/*
 * Round 105: boot 104 posted 1670-byte buffers and rxnobuf rose from 4 to 24:
 * the firmware takes the receive buffers but its receive path stalls. Its own
 * account ("dump", a text, by name: packet pools, the PCIe bus), as lines of
 * text. A line is logged only when it holds no address (two hex digits on
 * each side of a colon) and not the network's name; 24 lines a dump at most.
 */
static int
wifi_hexdigit(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static int
wifi_text_private(const char *line, unsigned n, const uint8_t *name, unsigned name_len)
{
    for (unsigned i = 2; i + 2 < n; i++) {
        if (line[i] == ':' && wifi_hexdigit(line[i - 1]) && wifi_hexdigit(line[i - 2]) &&
            wifi_hexdigit(line[i + 1]) && wifi_hexdigit(line[i + 2]))
            return 1;
    }
    for (unsigned i = 0; name_len >= 3 && i + name_len <= n; i++) {
        unsigned k = 0;
        while (k < name_len && wifi_lower((uint8_t)line[i + k]) == wifi_lower(name[k])) k++;
        if (k == name_len) return 1;
    }
    return 0;
}

static void
wifi_join_dump(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next, const char *what, const uint8_t *name, unsigned name_len)
{
    const uint8_t *answer = NULL;
    unsigned bytes = 0;
    int status = 0;
    uint8_t arg[16];
    const unsigned alen = (unsigned)strlen(what) + 1;
    if (alen > sizeof(arg)) return;
    memset(arg, 0, sizeof(arg));
    memcpy(arg, what, alen);
    int r = wifi_host_repost(regions, info, last, *next, 11);
    if (r < 0) return;
    *next += (unsigned)r;
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 24", (*next)++, 262, "dump", arg, alen, 2048,
        WIFI_HOST_IOVAR_IN + 0x600u, &answer, &bytes, &status);
    if (r || status || answer == NULL) {
        wlog("mode 24: dump %s: no answer (%d, status %d, %u bytes)\n", what, r, status, bytes);
        return;
    }
    unsigned lines = 0, hidden = 0, start = 0;
    for (unsigned i = 0; i <= bytes && lines < 24; i++) {
        if (i == bytes || answer[i] == '\n' || answer[i] == 0) {
            char line[161];
            unsigned n = 0;
            for (unsigned k = start; k < i && n + 1 < sizeof(line); k++)
                line[n++] = answer[k] >= 0x20 && answer[k] <= 0x7e ? (char)answer[k] : ' ';
            line[n] = 0;
            if (n > 0) {
                if (wifi_text_private(line, n, name, name_len)) {
                    hidden++;
                } else {
                    wlog("mode 24: dump %s: %s\n", what, line);
                    lines++;
                }
            }
            if (i < bytes && answer[i] == 0) break;
            start = i + 1;
        }
    }
    wlog("mode 24: dump %s: %u lines logged, %u held back (an address or the name), %u bytes\n", what, lines,
        hidden, bytes);
}

/*
 * Round 115: frames wait for a completion and none came for half a second. The firmware's read index of flow ring 2
 * says whether it took them: if it took them all, what still waits is given up on and its slots are used again (1);
 * if not, they stay its own (0). Half a second is longer than a frame lives in the radio's queue.
 */
static int
wifi_tx_unanswered(struct wifi_region *regions, const uint32_t *info, const struct wifi_host_view *last,
    struct wifi_join_state *j)
{
    uint64_t deadline;
    uint32_t taken = 0;
    clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
    if (wifi_bp_read(regions, info[2] + 8, &taken, deadline)) return -1;
    const unsigned waiting = (unsigned)__builtin_popcountll(j->tx_busy);
    const int all = taken == j->tx_w % WIFI_TX_ITEMS;
    if (j->tx_stalls++ < 12 || j->tx_stalls % 500 == 0)
        wlog("mode 26: no transmit completion for 500 ms with %u frames waiting (%u completed, %u given up on before, "
            "%u not expected): flow ring read %u of %u, tx completions read %u of %u; %s\n", waiting, j->tx_done,
            j->tx_lost, j->tx_late, taken, j->tx_w % WIFI_TX_ITEMS, j->tx_seen, last->d2h_write[1],
            all ? "their slots are used again" : "the firmware has not taken them");
    if (all) {
        j->tx_lost += waiting;
        j->tx_busy = 0;
    }
    return all;
}

/*
 * One escan asked of the firmware, with the parameters mode 18 laid out: active unless passive, directed when a name
 * is given, on the nchans channels named (0: every one). What it carried leaves the parameters and the DMA input as
 * soon as it is sent. 0: *status is the firmware's answer; 1: no answer; -1: a failed access.
 */
static int
wifi_escan_send(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next, uint8_t *params, unsigned size, unsigned ssid, unsigned q, int v2, const uint8_t *name,
    unsigned name_len, int passive, const uint16_t *chans, unsigned nchans, unsigned dwell, int *status)
{
    const uint8_t *answer = NULL;
    const unsigned times = v2 ? q + 52 : q + 44, sent = size + ((2 * nchans + 3) & ~3u);
    unsigned bytes = 0;
    const int quick = wifi_quick;
    int r;
    r = wifi_host_repost(regions, info, last, *next, 11);
    if (r < 0) return -1;
    *next += (unsigned)r;
    /* Round 144: the event buffers a command's wait read (wifi_host_var: WLC_UP brings an event, a refused escan may)
     * go back too. The scan gives back the ones of its own events only, so each radio restart cost one of the
     * four, and without any the firmware has nowhere to put an event: every scan silent, until the phone restarts.
     * The command that follows writes the ring's index past them. */
    for (unsigned id = 3; id <= 6; id++)
        if (!(wifi_events_held & (1u << id))) wifi_host_event_post((*next)++, id);
    if (v2) wifi_put(params + q + 48, passive ? 1u : 0u, 4);    /* WL_SCANFLAGS_PASSIVE, or 0: active */
    else params[q + 43] = passive ? 1 : 0;
    if (name_len) {
        wifi_put(params + ssid, name_len, 4);                    /* wlc_ssid_t: SSID_len, then the name */
        memcpy(params + ssid + 4, name, name_len);
    }
    if (nchans) {
        wifi_put(params + times + 16, nchans, 4);                /* channel_num: so many chanspecs follow, no names */
        for (unsigned i = 0; i < nchans; i++) wifi_put(params + size + 2 * i, chans[i], 2);
        if (dwell) wifi_put(params + times + 4, dwell, 4);       /* active_time */
    }
    wifi_quick = 1;             /* round 115: the results are read as they come, not after 2 s */
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 26", (*next)++, 263, "escan", params, sent, sent + 6,
        WIFI_HOST_IOVAR_IN + 0x200u, &answer, &bytes, status);
    wifi_quick = quick;
    if (nchans) {
        wifi_put(params + times + 16, 0, 4);
        memset(params + size, 0, 2 * WIFI_PLAN_MOST);
        wifi_put(params + times + 4, 0xffffffffu, 4);
    }
    if (name_len) {
        memset(params + ssid, 0, 36);
        memset(wifi_host + WIFI_HOST_IOVAR_IN + 0x200u, 0, 0x200u);
        CleanPoC_DcacheRegion((vm_offset_t)wifi_host + WIFI_HOST_IOVAR_IN + 0x200u, 0x200u);
    }
    return r;
}

/* The scan under way is over, whatever came of it. */
static void
wifi_air_over(int what)
{
    const unsigned took = wifi_ms() - wifi_air.rules.began;
    wifi_air.running = 0;
    b2l_air_ended(&wifi_air.rules, wifi_ms(), wifi_air.channels);
    if (wifi_air.made <= 20 || wifi_air.made % 100 == 0)
        wlog("mode 26: scan %u with the network joined: %s after %u ms (final status %u, %u channels asked, 0 is all): "
            "%u results, %u networks (%u on 5 GHz)\n", wifi_air.made, b2l_air_word(what), took, wifi_air.s.final_status,
            wifi_air.channels, wifi_air.s.results, wifi_air.s.networks, wifi_air.s.networks_5g);
    b2l_wifi_sta_air_done(what, wifi_air.s.networks);
}

/* It is called off, as DHD does: WLC_SCAN with the one channel 0xffff. Its last event still comes. -1: a failed access. */
static int
wifi_air_call_off(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next)
{
    uint8_t p[76];
    const unsigned q = wifi_air.q, n = wifi_air.size - q, times = (wifi_air.v2 ? q + 52 : q + 44) - q;
    const int quick = wifi_quick;
    int status = 0;
    wifi_air.off = 1;
    wifi_air.off_at = wifi_ms();
    if (n + 4 > sizeof(p)) return 0;
    memset(p, 0, sizeof(p));
    memcpy(p, wifi_air.params + q, n);          /* wl_scan_params_t, or its second version, as every scan has it */
    wifi_put(p + times + 16, 1, 4);
    wifi_put(p + n, 0xffffu, 2);
    wifi_quick = 1;
    const int r = wifi_join_set(regions, info, d2h_mb, last, next, 50, "WLC_SCAN", p, n + 4, 0x200u, &status);
    wifi_quick = quick;
    return r < 0 ? -1 : 0;
}

/*
 * The scan iOS asked for while its network is joined, one small step of the service's loop: taken, refused by the
 * rules (b2l_wifi_air.h: then the list stands as it was) or sent; its results come with the other events; ended by
 * the firmware's own last one, or called off when it takes too long or somebody wants the link. joined: when the link
 * came up; frames: how many passed in the last second. -1: a failed access.
 */
static int
wifi_air_step(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next, unsigned joined, unsigned frames)
{
    static uint8_t name[32];
    uint16_t chans[WIFI_PLAN_MOST] = { 0 };
    unsigned dwell = 0, name_len = 0;
    int passive = 0, status = 0;
    if (!wifi_air.running) {
        if (!b2l_wifi_sta_air_wanted()) return 0;
        const int took = b2l_wifi_sta_air_take(chans, WIFI_PLAN_MOST, &dwell, name, &name_len, &passive);
        if (took < 0) return 0;                 /* (taken back this very moment) */
        unsigned n = (unsigned)took;
        const int may = wifi_air.params ? b2l_air_may(&wifi_air.rules, wifi_ms(), joined, frames, n) : B2L_AIR_OFF;
        if (may != B2L_AIR_GO) {
            b2l_wifi_sta_air_done(may, 0);
            return 0;
        }
        memset(&wifi_air.s, 0, sizeof(wifi_air.s));
        wifi_air.s.rssi_min = 1000;
        wifi_air.s.rssi_max = -1000;
        wifi_air.s.logged = 12;                 /* no line per result, nor per network */
        wifi_air.s.compared = 16;
        wifi_air.s.others = 4;
        /* (a channel named again is listened to again; one with a name to ask for is not of the kind) */
        const unsigned passes = wifi_air.again && name_len == 0 ? b2l_air_passes(&wifi_air.rules, wifi_ms(), joined, frames, n, passive) : 1;
        for (unsigned i = n; i < n * passes && i < WIFI_PLAN_MOST; i++) chans[i] = chans[i - n];
        n *= passes;
        wifi_air.channels = n;
        wifi_air.off = 0;
        wifi_air.made++;
        b2l_wifi_sta_air_begun();
        b2l_air_began(&wifi_air.rules, wifi_ms());
        wifi_air.running = 1;                   /* (the first results may come with the answer) */
        const int r = wifi_escan_send(regions, info, d2h_mb, last, next, wifi_air.params, wifi_air.size, wifi_air.ssid,
            wifi_air.q, wifi_air.v2, name_len ? name : NULL, name_len, passive, chans, n, dwell, &status);
        memset(name, 0, sizeof(name));
        if (r || status) {
            if (!r) wlog("mode 26: a scan with the network joined: refused, status %d\n", status);
            wifi_air_over(B2L_AIR_REFUSED);
        }
        return r < 0 ? -1 : 0;
    }
    const unsigned now = wifi_ms();
    if (wifi_air.s.done) {
        wifi_air_over(wifi_air.off ? B2L_AIR_CUT : wifi_air.s.final_status ? B2L_AIR_REFUSED : B2L_AIR_GO);
    } else if (!wifi_air.off) {
        if (b2l_wifi_sta_air_cut() || now - wifi_air.rules.began >= B2L_AIR_MOST_MS)
            return wifi_air_call_off(regions, info, d2h_mb, last, next);
    } else if (now - wifi_air.off_at >= B2L_AIR_CALLED_OFF_MS) {
        wifi_air_over(B2L_AIR_CUT);
    }
    return 0;
}

/*
 * The service ends. A scan still under way is called off and its last event waited for, a second at most, so that the
 * scan of the next join finds the firmware free (r: a failed access already, then nothing is asked of it). lost: the
 * link ended by itself: after such a scan that counts against them. One that is asked for and not begun is left to
 * b2l_wifi_sta_left, as is any that comes from here on: it is made as an ordinary scan when the network is left.
 */
static int
wifi_air_end(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next, struct wifi_join_state *j, int r, int lost)
{
    const int was = wifi_air.running;
    if (lost && b2l_air_link_lost(&wifi_air.rules, wifi_ms()))
        wlog("mode 26: the link was lost right after a scan made on it, for the second time: no more of them in this "
            "boot\n");
    if (was) {
        if (!r && !wifi_air.off) r = wifi_air_call_off(regions, info, d2h_mb, last, next);
        for (unsigned waited = 0; !r && waited < 1000 && !wifi_air.s.done; waited += 20) {
            r = wifi_join_look(regions, info, d2h_mb, last, next, j);
            if (!r) delay_for_interval(20, NSEC_PER_MSEC);
        }
        wifi_air_over(B2L_AIR_GONE);
    }
    return r;
}

/*
 * Round 110, mode 25: the link stays. Boot 109 joined (message 1 read from
 * the receive buffers), set both keys and got a DHCP offer with a normal
 * completion; mode 24 then leaves. Mode 25 skips that test and hands the
 * link to iOS: en0 (bsd/net/b2l_net.c, shown as wired Ethernet) is made and
 * its link set up, and this thread serves the rings for as long as the
 * network keeps us. Every received frame but EAPOL goes up to en0; every
 * frame the stack queued on en0 goes out on flow ring 2 (64 buffers of 2 KiB,
 * at most 63 in flight); a group key message from the network is answered
 * and its key set; multicast passes ("allmulti", for IPv6 and mDNS). The
 * rings are looked at every 2 ms while frames move and every 10 ms after 100
 * quiet looks, and only the completion rings and what they point to are made
 * coherent (not the whole MiB). Every 60 s the counts are logged, the rings'
 * and en0's (b2l_net_report: frames and bytes each way, how many ARP, DHCP,
 * DNS and TCP connections, how many addresses); never an address or a name.
 * A deauthentication, a disassociation or the link going down ends it, with
 * en0's link down. Roaming, rejoining and power save are later steps.
 */
/*
 * Round 144: how many looks 2 ms apart are still due after this one: 100 after a frame of ours or one sent to this
 * phone. With the display off a frame for a group (broadcast, multicast) is worth 5: an ordinary network at night
 * brings one or two a second (ARP, mDNS, the access point's own), each kept the loop quick for a quarter of a second,
 * and so it ran 8000 to 10000 times a minute where 50 ms make 1200 (boots 142 to 146). What such a frame makes the
 * phone say within those looks goes out at once and gives the 100 back; later than that it waits 50 ms at most.
 */
#define WIFI_LIVELY 100u
#define WIFI_LIVELY_GROUP 5u
static unsigned
wifi_lively(unsigned lively, unsigned received, unsigned group, int sent, int dark)
{
    if (sent || received != group || (received && !dark)) return WIFI_LIVELY;
    if (received) return lively > WIFI_LIVELY_GROUP ? lively : WIFI_LIVELY_GROUP;
    return lively ? lively - 1 : 0;
}

/*
 * Round 144: how the network joined is heard now (bsd/net/b2l_wifi_signal.h has why, b2l_wifi_signal_pace.h how often). WLC_GET_RSSI, as DHD asks
 * it for the network joined (a record of 12 bytes, all zero), and when iOS is to be told also the noise
 * (WLC_GET_PHY_NOISE) and the speed (WLC_GET_RATE, in units of 500 kbit/s). 0: go on, 1: no answer (it is not asked
 * again on this link), -1: a failed access. Round 175: and what each antenna hears ("phy_rssi_ant", as Samsung's driver
 * asks it), unless the firmware has refused that once.
 */
struct wifi_signal_state {
    struct b2l_wifi_signal_pace pace;
    unsigned off, sent, failed, heard;
};
static uint8_t wifi_signal_whole;       /* the firmware does not say what each antenna hears */

static int
wifi_signal_look(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next, struct wifi_signal_state *s, unsigned sent, unsigned failed, unsigned heard)
{
    static const struct { unsigned cmd, bytes; const char *name; } asks[4] = {
        { 127, 12, "WLC_GET_RSSI" }, { 135, 4, "WLC_GET_PHY_NOISE" }, { 12, 4, "WLC_GET_RATE" }, { 262, 32, "phy_rssi_ant" },
    };
    static const uint8_t zero[12];
    int32_t got[3] = { 0, 0, 0 };
    uint8_t antennas[16];
    unsigned antennas_bytes = 0;
    for (unsigned i = 0; i < (wifi_signal_whole ? 3u : 4u); i++) {
        const uint8_t *answer = NULL;
        unsigned bytes = 0;
        int status = 0, r = wifi_host_repost(regions, info, last, *next, 11);
        if (r < 0) return -1;
        *next += (unsigned)r;
        wifi_prompt = 1;
        r = wifi_host_var(regions, info, d2h_mb, last, "mode 26", (*next)++, asks[i].cmd, asks[i].name, i < 3 ? zero : NULL,
            i < 3 ? asks[i].bytes : 0, asks[i].bytes, WIFI_HOST_IOVAR_IN + 0x400u, &answer, &bytes, &status);
        wifi_prompt = 0;
        if (r < 0 || (r && i < 3)) return r;
        if (i == 3) {
            if (r || status || !answer || bytes < 10) {
                wifi_signal_whole = 1;
                wlog("mode 26: what each antenna hears: %s; not asked again\n", r ? "no answer" : status ? "refused" : "another shape");
            } else {
                antennas_bytes = bytes < sizeof(antennas) ? bytes : (unsigned)sizeof(antennas);
                memcpy(antennas, answer, antennas_bytes);
            }
            break;
        }
        if (!status && bytes >= 4 && answer) got[i] = (int32_t)wifi_le32(answer);
        if (i == 0 && !b2l_wifi_signal_tell(&s->pace, wifi_ms(), got[0])) return 0;
    }
    const unsigned rate = got[2] > 0 && got[2] < 20000 ? (unsigned)got[2] * 500u : 0;
    b2l_wifi_sta_signal(got[0], b2l_wifi_signal_real(got[1]) ? got[1] : 0, rate, sent - s->sent, failed - s->failed,
        heard - s->heard, antennas_bytes ? antennas : NULL, antennas_bytes);
    s->sent = sent;
    s->failed = failed;
    s->heard = heard;
    return 0;
}

/* The link's own rest while the chip sleeps (b2l_wifi_link_rest.h). The sequencer's registers are mapped when it is first asked for. */
static struct wifi_region wifi_sq = { 0x13ec0000, 0, 0x4000 };

static const struct wifi_region *
wifi_rest_region(const struct wifi_region *regions, enum b2l_rest_window w)
{
    return w == B2L_REST_SQ ? &wifi_sq : &regions[w == B2L_REST_CHIP ? 9 : w == B2L_REST_ROOT ? 8 : w == B2L_REST_PCS ? 6 : 4];
}

static uint32_t
wifi_rest_read(void *ctx, enum b2l_rest_window w, uint32_t at)
{
    return wifi_read(wifi_rest_region(ctx, w), at + (w == B2L_REST_CHIP ? 0x2000 : 0));
}

static void
wifi_rest_write(void *ctx, enum b2l_rest_window w, uint32_t at, uint32_t value)
{
    wifi_write(wifi_rest_region(ctx, w), at + (w == B2L_REST_CHIP ? 0x2000 : 0), value);
}

static void
wifi_rest_wait(void *ctx, unsigned us)
{
    (void)ctx;
    delay(us);
}

/*
 * Round 164: the whole chip asleep (b2l_wifi_sleep.h), while its radio sleeps between beacons and nothing passes. What it is told, how
 * it is woken, and the filter that keeps the network's talk to everybody from waking it.
 */
static struct b2l_ws wifi_ws;
extern _Bool b2l_wake_pin_wait(unsigned pin, uint32_t ms);       /* iokit/Kernel/arm/B2LWakePins.h */
/* Round 177: from any processor, with interrupts off (the whole chip's rest, b2l_chip_rest.h). */
_Bool
b2l_wifi_chip_asleep(void)
{
    return __atomic_load_n(&wifi_ws.down, __ATOMIC_ACQUIRE) != 0;
}
/* Round 179: it did not come back from a sleep; there is no Wi-Fi until the phone starts again. */
_Bool b2l_wifi_chip_lost(void);
_Bool
b2l_wifi_chip_lost(void)
{
    return wifi_ws.answer == B2L_WS_LOST;
}
static struct wifi_region wifi_alive = { 0x15850000, 0, 0x4000 };       /* its pin, WLAN_HOST_WAKE: gpa0-7 */
static uint8_t wifi_filtered, wifi_filter_made, wifi_filter_ip[4], wifi_link_low;            /* the filter is on; the link's own deeper rest: 1 ready, 2 not to be had */
static unsigned wifi_found[3];                          /* where the link was in the first of those sleeps: awake, L1, L1.2 */
static uint8_t wifi_link_rests, wifi_link_never;        /* round 167: it may be at rest now; the chip was not reached once, and it never may */

static uint32_t
wifi_ws_read(void *ctx, uint32_t at)
{
    const struct b2l_rest_io link = { ctx, wifi_rest_read, wifi_rest_write, wifi_rest_wait };
    uint32_t value = UINT32_MAX;
    if (!wifi_link_rests) return wifi_rest_read(ctx, B2L_REST_CHIP, at);
    if (b2l_rest_hold(&link)) value = wifi_rest_read(ctx, B2L_REST_CHIP, at);
    b2l_rest_let_go(&link);
    return value;
}

static void
wifi_ws_write(void *ctx, uint32_t at, uint32_t value)
{
    const struct b2l_rest_io link = { ctx, wifi_rest_read, wifi_rest_write, wifi_rest_wait };
    if (!wifi_link_rests) {
        wifi_rest_write(ctx, B2L_REST_CHIP, at, value);
        return;
    }
    if (b2l_rest_hold(&link)) wifi_rest_write(ctx, B2L_REST_CHIP, at, value);
    b2l_rest_let_go(&link);
}

static void
wifi_ws_wait(void *ctx, unsigned ms)
{
    (void)ctx;
    delay_for_interval(ms, NSEC_PER_MSEC);
}

static void
wifi_ws_over(const char *why)
{
    b2l_wifi_sleep_answer = wifi_ws.answer;
    wlog("mode 26: the chip's own sleep: %s\n", why);
}

/* Round 171: the chip answers for the phone's IPv4 address, or no longer. 0: go on (wifi_arp_told says), -1: a failed access. */
static int
wifi_arp_set(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next, const uint8_t *ip)
{
    uint8_t value[4] = { 0 };
    int status = 0, r = 0;
    if (ip) {
        r = wifi_join_set(regions, info, d2h_mb, last, next, 263, "arp_hostip_clear", value, 0, 0x400u, &status);
        if (!r && !status) r = wifi_join_set(regions, info, d2h_mb, last, next, 263, "arp_hostip", ip, 4, 0x400u, &status);
        wifi_put(value, B2L_WS_ARP_MODE, 4);
        if (!r && !status) r = wifi_join_set(regions, info, d2h_mb, last, next, 263, "arp_ol", value, 4, 0x400u, &status);
    }
    if (r >= 0 && ((!r && !status) || !ip)) {
        wifi_put(value, ip != NULL, 4);
        r = wifi_join_set(regions, info, d2h_mb, last, next, 263, "arpoe", value, 4, 0x400u, &status);
    }
    if (r < 0) return -1;
    static unsigned said;
    if (ip && said++ < 4)
        wlog("mode 26: the chip answers for the phone's address while it sleeps: %s\n", r ? "no answer" : status ? "refused" : "taken");
    wifi_arp_told = ip && !r && !status;
    if (ip && !wifi_arp_told) {
        wifi_arp_off = 1;
        return wifi_arp_set(regions, info, d2h_mb, last, next, NULL);
    }
    return 0;
}

/* The firmware's filter for the dark, on or off. 0, also when it refuses (then the chip is not sent to sleep), or -1. */
static int
wifi_filter_set(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next, int on)
{
    uint8_t value[B2L_WS_FILTER_ROOM], ip[4];
    unsigned n = B2L_WS_FILTERS;
    int status = 0, r = 0;

    if (on && !b2l_net_address4(ip)) return 0;          /* no address yet: at a later pass */
    wifi_prompt = 1;
    if (on && (!wifi_filter_made || memcmp(ip, wifi_filter_ip, 4))) {
        n = wifi_filter_made ? 1 : 0;
        if (wifi_filter_made) {
            wifi_put(value, B2L_WS_FILTER_ID + 1, 4);
            r = wifi_join_set(regions, info, d2h_mb, last, next, 263, "pkt_filter_delete", value, 4, 0x400u, &status);
        } else {
            wifi_put(value, 1, 4);                      /* what one of them knows passes, and nothing else */
            r = wifi_join_set(regions, info, d2h_mb, last, next, 263, "pkt_filter_mode", value, 4, 0x400u, &status);
        }
        for (; !r && !status && n < (wifi_filter_made ? 2u : B2L_WS_FILTERS); n++) {
            const unsigned bytes = b2l_ws_filter(n, ip, value);
            r = wifi_join_set(regions, info, d2h_mb, last, next, 263, "pkt_filter_add", value, bytes, 0x400u, &status);
        }
        if (!r && !status) {
            wifi_filter_made = 1;
            memcpy(wifi_filter_ip, ip, 4);
        }
    }
    if (r >= 0 && ((on && !r && !status && !wifi_arp_off) || (!on && wifi_arp_told)) &&
        wifi_arp_set(regions, info, d2h_mb, last, next, on ? ip : NULL)) r = -1;
    for (n = 0; !r && (!status || !on) && n < B2L_WS_FILTERS; n++) {
        wifi_put(value, B2L_WS_FILTER_ID + n, 4);
        wifi_put(value + 4, (uint32_t)(on && !(n == B2L_WS_FILTER_ARP && wifi_arp_told)), 4);
        r = wifi_join_set(regions, info, d2h_mb, last, next, 263, "pkt_filter_enable", value, 8, 0x400u, &status);
    }
    wifi_prompt = 0;
    wifi_filtered = 0;
    if (r < 0) return -1;
    if (!r && !status) {
        wifi_filtered = (uint8_t)on;
        return 0;
    }
    if (!on) {
        wlog("mode 26: the firmware's filter was told to go and %s\n", r ? "did not answer" : "refused");
        return 0;
    }
    wifi_ws.answer = B2L_WS_REFUSED;
    wifi_ws_over(r ? "the firmware did not answer about its filter" : "the firmware refused its filter");
    return wifi_filter_set(regions, info, d2h_mb, last, next, 0);       /* (none of them on alone) */
}

/* What the chip wrote since it was told that the host sleeps: 0 its answer is not there, 1 it is and nothing else, 2 other things
 * too, -1 a failed access. Nothing is taken: wifi_join_look does it all, awake. */
static int
wifi_ws_said(struct wifi_region *regions, const uint32_t *info, struct wifi_host_view *last, const struct wifi_join_state *j)
{
    uint64_t deadline;
    int agreed = 0, more;
    clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
    if (wifi_ring_view(regions, info, last, deadline)) return -1;
    if (last->d2h_count - wifi_d2h_parsed >= wifi_rings[2].items) return 2;
    more = (last->d2h_write[1] < wifi_rings[3].items && last->d2h_write[1] != j->tx_seen) ||
        (last->d2h_write[2] < wifi_rings[4].items && last->d2h_write[2] != j->rx_read);
    wifi_ring_flush(2, wifi_d2h_parsed % wifi_rings[2].items, last->d2h_count % wifi_rings[2].items);
    for (uint32_t k = wifi_d2h_parsed; k < last->d2h_count; k++) {
        const uint8_t *c = wifi_host + wifi_rings[2].offset + wifi_rings[2].size * (k % wifi_rings[2].items);
        if (c[0] == B2L_WS_D2H_MAILBOX && (wifi_le32(c + 12) & B2L_WS_CHIP_AGREES)) agreed = 1;
        else more = 1;
    }
    return agreed ? 1 + more : 0;
}

/* One sleep of the chip's, from "the host sleeps" to "the host is ready". 0: go on (*slept: ms), -1: the chip is lost. */
static int
wifi_nap(struct wifi_region *regions, const uint32_t *info, struct wifi_host_view *last, unsigned *next,
    const struct wifi_join_state *j, unsigned *slept)
{
    const struct b2l_ws_io io = { regions, wifi_ws_read, wifi_ws_write, wifi_ws_wait };
    const struct b2l_rest_io link = { regions, wifi_rest_read, wifi_rest_write, wifi_rest_wait };
    struct b2l_ws *const w = &wifi_ws;
    enum b2l_ws_why why = B2L_WS_BY_CLOCK;
    unsigned waited = 0, frames = 0;
    uint64_t deadline;
    int said = 0, down = 0, up, where = 0;

    *slept = 0;
    wifi_proved = 0;
    if (!w->power) {
        w->power = (uint16_t)b2l_ws_find(&io);
        if (!wifi_alive.mapped) wifi_alive.mapped = ml_io_map_unmappable(wifi_alive.physical, wifi_alive.size, VM_WIMG_IO);
        if (!w->power || !wifi_alive.mapped) {
            w->answer = B2L_WS_REFUSED;
            wifi_ws_over("it is not the chip this is for");
            return 0;
        }
        b2l_pins_rmw((volatile uint32_t *)wifi_alive.mapped, 0xfu << 28, 0);            /* the pin: an input, pulled down */
        b2l_pins_rmw((volatile uint32_t *)(wifi_alive.mapped + 8), 0xfu << 28, 1u << 28);
    }
    if (w->good == 2 && !wifi_link_low) {
        /* (the first two with the link in L1 alone: what goes wrong then is not the deeper rest's) */
        if (!wifi_sq.mapped) wifi_sq.mapped = ml_io_map_unmappable(wifi_sq.physical, wifi_sq.size, VM_WIMG_IO);
        wifi_link_low = wifi_sq.mapped && b2l_rest_prepare(&link) ? 1 : 2;
        if (wifi_link_low == 2) {
            if (wifi_sq.mapped) b2l_rest_undo(&link);
            wlog("mode 26: the PCIe link's own deeper rest is not to be had: its two ends are not as known, or did not take it\n");
        }
    }

    uint8_t *e = wifi_host + wifi_rings[0].offset + wifi_rings[0].size * (*next % wifi_rings[0].items);
    memset(e, 0, wifi_rings[0].size);
    e[0] = B2L_WS_H2D_MAILBOX;
    e[3] = (uint8_t)((254 + *next) % 253);
    wifi_put(e + 8, B2L_WS_HOST_SLEEPS, 4);
    CleanPoC_DcacheRegion((vm_offset_t)e, wifi_rings[0].size);
    const unsigned windex = ++*next % wifi_rings[0].items;
    clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
    if (wifi_tcm_set(regions, info[1], windex, deadline) ||
        wifi_bp_write(regions, WIFI_PCIE_CORE + WIFI_H2D_DB0, 0xff000000u | windex, deadline)) return -1;
    /* No doorbell from here on. The answer counts when it is seen twice: an index can be there before its item. */
    for (int before = 0; waited < B2L_WS_ANSWER_MS; waited++, before = said) {
        delay_for_interval(1, NSEC_PER_MSEC);
        said = wifi_ws_said(regions, info, last, j);
        if (said < 0) return -1;
        if (said && before) break;
    }
    if (!said) {
        if (b2l_ws_failed(w)) wifi_ws_over("it does not answer that the host sleeps; it stays awake from now on");
    } else if (said == 1) {
        if (!wifi_link_never) {
            wifi_link_rests = 1;
            if (!b2l_rest_listen(&link, 1)) wifi_link_never = 1;
        }
        down = b2l_ws_down(w, &io);
        if (down == 0 && b2l_ws_failed(w)) wifi_ws_over("it does not take D3hot; it stays awake from now on");
    }
    if (down > 0) {
        const unsigned began = wifi_ms(), most = b2l_ws_most(w);
        unsigned ms = 0;
        for (int looked = 0;;) {
            /* Round 171: until the pin rises, or somebody has something for the chip; not looked at 20 times a second (B2LWakePins.h).
             * Its first two looks are as they were, for the link's state. */
            (void)b2l_wake_pin_wait(7, !looked ? B2L_WS_LOOK_MS : B2L_WS_REST_MS);
            ms = wifi_ms() - began;
            if (!looked && ms >= 2 * B2L_WS_LOOK_MS) {
                looked = 1;
                where = b2l_rest_where(&link);
                wifi_found[where]++;
            }
            if (wifi_read(&wifi_alive, 4) >> 7 & 1u) why = B2L_WS_BY_CHIP;
            else if (!b2l_fb_display_is_off() || b2l_dark_drew_lately()) why = B2L_WS_BY_DISPLAY;
            else if (b2l_net_waiting()) why = B2L_WS_BY_FRAMES;
            else if (b2l_wifi_sta_pending()) why = B2L_WS_BY_IOS;
            else if (b2l_bt_linked()) why = B2L_WS_BY_LINK;
            else if (ms < most) continue;
            break;
        }
        *slept = ms;
    }
    up = down >= 0 && b2l_ws_up(w, &io);
    if (wifi_link_rests) {
        /* (the controller's own configuration wants it deaf again; and a chip that was not reached is asked once more like that) */
        (void)b2l_rest_listen(&link, 0);
        if (!up && w->down) {
            wifi_link_never = 1;
            up = b2l_ws_up(w, &io);
            wlog("mode 26: the chip was not reached over a link that rests: %s; the link stays awake from now on\n", up ? "it is now" : "nor over one that does not");
        }
        wifi_link_rests = 0;
    }
    if (!up) {
        w->answer = B2L_WS_LOST;
        wifi_ws_over("IT DID NOT COME BACK: no Wi-Fi until the phone starts again");
        return -1;
    }
    wifi_proved = 0;
    clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
    if (wifi_bp_write(regions, WIFI_PCIE_CORE + WIFI_H2D_DB1, B2L_WS_HOST_READY, deadline)) return -1;
    if (down <= 0) return 0;
    /* What it kept for us comes now. Its memory may still be on its way too: indices beyond the rings are no indices. */
    const uint32_t rx = j->rx_read;
    for (unsigned i = 0; i < 50; i++) {
        delay_for_interval(1, NSEC_PER_MSEC);
        clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
        if (wifi_ring_view(regions, info, last, deadline)) return -1;
        if (last->d2h_write[2] >= wifi_rings[4].items) continue;
        frames = (last->d2h_write[2] + wifi_rings[4].items - rx) % wifi_rings[4].items;
        if (frames || why == B2L_WS_BY_DISPLAY || why == B2L_WS_BY_FRAMES || (why == B2L_WS_BY_CLOCK && i >= 20)) break;
    }
    if (last->d2h_write[2] >= wifi_rings[4].items) {
        wlog("mode 26: the chip's memory is not there 50 ms after its sleep (index %#x)\n", last->d2h_write[2]);
        return -1;
    }
    if (w->times < 8)
        wlog("mode 26: the chip slept %u ms (its answer came after %u ms), its link %s, woken by %s; %u frames were waiting; %u registers of its "
            "configuration were lost and written again\n", *slept, waited, where == 2 ? "in L1.2" : where ? "in L1" : "awake", why == B2L_WS_BY_CHIP ? "its pin" : why == B2L_WS_BY_FRAMES ?
            "a frame of ours" : why == B2L_WS_BY_DISPLAY ? "the display" : why == B2L_WS_BY_IOS ? "iOS" : why == B2L_WS_BY_LINK ?
            "a Bluetooth link" : "the clock", frames, w->lost_registers);
    if (b2l_ws_ended(w, *slept, why, frames))
        wifi_ws_over(w->answer == B2L_WS_IN_FORCE ? "it goes and comes back: in force" :
            "its pin does not tell of what waits; it stays awake from now on");
    return 0;
}

/* Round 148: the radio may sleep between beacons (pm 2) or listens all the time (0). 0: go on, -1: a failed access. */
static int
wifi_doze_set(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next, struct b2l_wifi_doze *d, int pm)
{
    uint8_t value[4];
    int status = 0;
    wifi_put(value, (uint32_t)pm, 4);
    wifi_prompt = 1;
    const int r = wifi_join_set(regions, info, d2h_mb, last, next, 86, "WLC_SET_PM", value, 4, 0x400u, &status);
    wifi_prompt = 0;
    if (r < 0) return -1;
    if (r || status) {
        wlog("mode 26: the radio was told to %s and %s; it is left alone on this link\n", pm ? "sleep between beacons" :
            "listen all the time", r ? "did not answer" : "refused");
        d->off = 1;
        if (pm) return 0;
    }
    b2l_wifi_doze_told(d, wifi_ms(), pm);
    if (wifi_doze_said++ < 40) {
        if (pm)
            wlog("mode 26: %s and next to nothing passes: the radio may sleep between beacons (WLC_SET_PM 2)\n",
                b2l_fb_display_is_off() ? "the display is off" : "nobody touches the display");
        else
            wlog("mode 26: the radio listens all the time again (%u s of sleep on this link so far)\n", d->slept / 1000);
    }
    return 0;
}

/* One value asked of the firmware. 0: *v has it, 1: refused or no answer, -1: a failed access. */
static int
wifi_ask(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last, unsigned *next,
    unsigned cmd, const char *name, uint32_t *v)
{
    static const uint8_t zero[4];
    const uint8_t *answer = NULL;
    unsigned bytes = 0;
    int status = 0, r = wifi_host_repost(regions, info, last, *next, 11);
    if (r < 0) return -1;
    *next += (unsigned)r;
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 26", (*next)++, cmd, name, zero, 4, 4, WIFI_HOST_IOVAR_IN + 0x400u,
        &answer, &bytes, &status);
    if (r) return r;
    if (status || bytes < 4 || !answer) return 1;
    *v = wifi_le32(answer);
    return 0;
}

/*
 * Round 171: what the stock driver tells the chip once it is on a network, one thing a pass, a few seconds after the link: a word every
 * half a minute to a network that forgets who is silent; twelve tries for a frame at the edge of its reach; frames in a row where they
 * wait (not beside Bluetooth, which wants its turn). Three more are only asked and told: they want the radio down to be changed.
 * 0: go on, -1: a failed access.
 */
#define WIFI_MANNERS            6u
#define WIFI_MANNERS_MS         3000u
static int
wifi_manners(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last, unsigned *next, unsigned step)
{
    static const struct { const char *name; uint16_t ask, tell; uint8_t want; } list[WIFI_MANNERS] = {
        { "mkeep_alive", 0, 263, 0 }, { "WLC_SET_LRL", 33, 34, 12 }, { "WLC_SET_FAKEFRAG", 218, 219, 1 },
        { "lpc", 262, 0, 0 }, { "txbf", 262, 0, 0 }, { "vht_features", 262, 0, 0 },
    };
    static const uint8_t alive[11] = { 1, 0, 11, 0, 0x30, 0x75, 0, 0, 0, 0, 0 };        /* version 1, 11 bytes, 30000 ms, an empty frame, number 0 */
    static unsigned said;
    uint32_t had = 0;
    uint8_t value[4];
    int status = 0, asked = 0, r = 0;
    if (step >= WIFI_MANNERS || (list[step].tell == 219 && b2l_bt_linked())) return 0;
    if (list[step].ask) asked = wifi_ask(regions, info, d2h_mb, last, next, list[step].ask, list[step].name, &had);
    if (asked < 0) return -1;
    if (list[step].tell && (list[step].tell == 263 || (!asked && had != list[step].want))) {
        wifi_put(value, list[step].want, 4);
        r = wifi_join_set(regions, info, d2h_mb, last, next, list[step].tell, list[step].name, list[step].tell == 263 ? alive : value,
            list[step].tell == 263 ? sizeof(alive) : 4, 0x400u, &status);
        if (r < 0) return -1;
    }
    if (said++ < 2 * WIFI_MANNERS)
        wlog("mode 26: %s: was %#x%s%s\n", list[step].name, had, asked ? " (not said)" : "", !list[step].tell ? "" : r ? ", no answer" :
            status ? ", refused" : list[step].tell == 263 || (!asked && had != list[step].want) ? ", told" : "");
    return 0;
}

/* Round 171: beacons left out from now on, or not any more (b2l_wifi_beacons.h). 0: go on, -1: a failed access. */
static int
wifi_skip_set(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next, int on)
{
    uint32_t beacon = 0, dtim = 0, apart = 0;
    uint8_t value[4];
    int status = 0, r = 0;
    wifi_prompt = 1;
    if (on) {
        r = wifi_ask(regions, info, d2h_mb, last, next, 75, "WLC_GET_BCNPRD", &beacon);
        if (!r) r = wifi_ask(regions, info, d2h_mb, last, next, 77, "WLC_GET_DTIMPRD", &dtim);
        apart = r ? 0 : b2l_wifi_dtims_apart(beacon, dtim);
    }
    if (r >= 0 && (apart > 1 || !on)) {
        wifi_put(value, apart, 4);
        r = wifi_join_set(regions, info, d2h_mb, last, next, 263, "bcn_li_dtim", value, 4, 0x400u, &status);
        if (r >= 0 && ((!r && !status) || !on)) {
            /* (every beacon, or only the ones that announce something) */
            wifi_put(value, on ? 0 : 1, 4);
            r = wifi_join_set(regions, info, d2h_mb, last, next, 263, "bcn_li_bcn", value, 4, 0x400u, &status);
        }
    }
    wifi_prompt = 0;
    if (r < 0) return -1;
    wifi_skipping = (uint8_t)on;
    if (on && (r || status || apart < 2)) {
        wifi_skip_off = 1;                              /* nothing gained, or not its word: not again on this link */
        if (apart < 2) wifi_skipping = 0;               /* (nothing was told; else the way back says it again) */
    }
    static unsigned said;
    if (said++ < 12)
        wlog("mode 26: beacons every %u units, one in %u for everybody: the radio hears one in %u of those now: %s\n", beacon, dtim,
            on ? apart : 1, r ? "no answer" : status ? "refused" : on && apart < 2 ? "nothing to leave out" : "taken");
    return 0;
}

/* Round 171: how the chip itself says it rested, since it was started. 0: go on, -1: a failed access. */
static int
wifi_account(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last, unsigned *next)
{
    static const uint8_t query[4] = { 1, 0, 6, 0 };
    struct b2l_wifi_rest_account a;
    const uint8_t *answer = NULL;
    unsigned bytes = 0;
    int status = 0, r = wifi_host_repost(regions, info, last, *next, 11);
    if (r < 0) return -1;
    *next += (unsigned)r;
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 26", (*next)++, 262, "pwrstats", query, 4, 512, WIFI_HOST_IOVAR_IN + 0x400u,
        &answer, &bytes, &status);
    if (r < 0) return -1;
    if (r || status || !b2l_wifi_rest_read(answer, bytes, &a)) {
        wifi_account_said = 100;
        wlog("mode 26: the chip does not say how it rested (%s, %u bytes)\n", r ? "no answer" : status ? "refused" : "another shape", bytes);
        return 0;
    }
    wlog("mode 26: the chip's own account: deep sleep %u times, %u s in all; its link in L1.2 %u s, in L1 %u s, awake %u s; put to sleep "
        "by us %u s, up %u s\n", a.sleeps, a.asleep_ms / 1000, a.l12_ms / 1000, a.l1_ms / 1000, a.l0_ms / 1000, a.d3_ms / 1000,
        a.active_ms / 1000);
    return 0;
}

static int
wifi_service(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next, struct wifi_join_state *j, const struct wifi_scan *s)
{
    static uint8_t frame[1536];
    static const uint8_t none[6] = { 0 };
    uint8_t one[4];
    int status = 0, r;
    wifi_put(one, 1, 4);
    r = wifi_join_set(regions, info, d2h_mb, last, next, 263, "allmulti", one, 4, 0x400u, &status);
    if (r) return r < 0 ? -1 : 0;
    wlog("mode 25: allmulti 1 (multicast passes, for IPv6 and mDNS): status %d\n", status);
    if (wifi_sta_mode) {
        /* Round 115: WLC_SET_PM 0, the radio always listens (ios-b1lte's setting too); in the dark: b2l_wifi_doze.h. */
        wifi_put(one, 0, 4);
        r = wifi_join_set(regions, info, d2h_mb, last, next, 86, "WLC_SET_PM", one, 4, 0x400u, &status);
        if (r) return r < 0 ? -1 : 0;
        wlog("mode 26: the radio's power saving off (WLC_SET_PM 0): status %d\n", status);
    }
    if (b2l_net_attach(j->spa)) {
        wlog("mode 25: en0 could not be made; the link is not served\n");
        return 0;
    }
    wifi_serving = 1;
    b2l_net_link(1);
    wlog("mode 25: en0 is up: the link is iOS's now (shown as %s)\n", wifi_sta_mode ? "Wi-Fi" : "wired Ethernet");
    if (wifi_sta_mode) {
        /* Mode 26: the join iOS asked for is done; its answer goes back now, the link served after it. */
        wifi_sta_answered = 1;
        b2l_wifi_sta_joined(j->aa, s->target_ssid, s->target_ssid_len, s->target_channel, s->target_rssi);
    }
    unsigned ms = 0, reported = 0, lively = WIFI_LIVELY, sent = 0, unsent = 0, asked = 0, quiet = 0, stuck = 0, step = 0;
    const unsigned rx_start = j->rx_cmplt;
    /* Round 136 (boot 139): while 565 MB came in within a minute this loop sent about 630 frames a second and a
     * third of the phone's own were dropped in en0's queue. Counted between two reports: the passes and the longest
     * one's work (`ms` only adds the sleeps), the most frames one pass sent, and how often frames were left waiting
     * because the chip had its fill in flight or because the next slot of the ring was still out. */
    unsigned passes = 0, longest = 0, most = 0, held_window = 0, held_slot = 0, real_start = wifi_ms();
    unsigned dark_looks = 0, dark_group = j->rx_group;          /* round 144 */
    struct wifi_signal_state signal = { .off = !wifi_sta_mode || !wifi_signal_on, .failed = j->tx_bad, .heard = j->rx_cmplt };
    struct b2l_wifi_doze doze = { .off = !wifi_sta_mode || !wifi_doze_on };
    wifi_skip_off = !wifi_skip_on;
    wifi_arp_off = !wifi_arp_on;
    unsigned manners = wifi_sta_mode && wifi_manners_on ? 0 : WIFI_MANNERS;
    /* The frames of the last second, both ways, for a scan with the network joined (b2l_wifi_air.h). */
    const unsigned joined = real_start;
    unsigned second = real_start, second_at = j->rx_cmplt + j->tx_w, frames = 0;
    unsigned moved = real_start;                        /* round 164: the last frame of this phone's own */
    for (;;) {
        const unsigned began = wifi_ms();
        unsigned pass_sent = 0;
        const unsigned rx_before = j->rx_cmplt, tx_before = j->tx_w, done_before = j->tx_done;
        const unsigned group_before = j->rx_group;
        r = wifi_join_look(regions, info, d2h_mb, last, next, j);
        if (r) break;
        quiet = j->tx_done != done_before || !j->tx_busy ? 0 : quiet + step;
        if (!quiet) {
            stuck = 0;
        } else if (quiet >= 500) {
            r = wifi_tx_unanswered(regions, info, last, j);
            if (r < 0) break;
            quiet = 0;
            stuck = r ? 0 : stuck + 1;
            r = 0;
            if (stuck >= 20) break;     /* 10 s: the firmware takes nothing; the link is given up, then joined again */
        }
        if (j->eapol_len) {
            r = wifi_join_handshake(regions, info, j);
            j->eapol_len = 0;
            if (r) break;
        }
        if (j->gtk_pending) {
            j->gtk_pending = 0;
            if (j->gtk_len == 32) {             /* TKIP: the two MIC keys change places for a station */
                uint8_t t[8];
                memcpy(t, j->gtk + 24, 8);
                memcpy(j->gtk + 24, j->gtk + 16, 8);
                memcpy(j->gtk + 16, t, 8);
                memset(t, 0, sizeof(t));
            }
            r = wifi_join_key(regions, info, d2h_mb, last, next, j->gtk_id, j->gtk, j->gtk_len,
                j->gtk_len == 32 ? 2 : 4, 0, j->gtk_rsc, none, &status);
            if (r) break;
            j->group_keys++;
            wlog("mode 25: group key (id %u, %u bytes) set: status %d\n", j->gtk_id, j->gtk_len, status);
        }
        /* Round 144: the renewed pairwise key goes in once message 4 is out, which still goes under the old one. en0's
         * frames wait for it (at most the 500 ms after which a frame without a completion counts as gone). */
        if (j->ptk_after && !(j->tx_busy >> ((j->ptk_after - 1) % WIFI_TX_ITEMS) & 1u)) {
            j->ptk_pending = j->ptk_after = 0;
            r = wifi_join_key(regions, info, d2h_mb, last, next, 0, j->ptk + 32, 16, 4, 2, NULL, j->aa, &status);
            if (r) break;
            j->pair_keys++;
            wlog("mode 25: pairwise key renewed by the network (%u so far): status %d\n", j->pair_keys, status);
        }
        /* Round 144: never while a key waits for its turn (what a renewed key asks for comes first) */
        if (!signal.off && !j->ptk_after && !j->ptk_pending &&
            b2l_wifi_signal_due(&signal.pace, wifi_ms(), lively != 0, b2l_fb_display_is_off())) {
            r = wifi_signal_look(regions, info, d2h_mb, last, next, &signal, sent, j->tx_bad, j->rx_cmplt);
            if (r < 0) break;
            if (r) {
                wlog("mode 26: the chip did not say how the network is heard; it is not asked again on this link\n");
                signal.off = 1;
                r = 0;
            }
        }
        if (j->deauth || j->link == -1) break;
        if (wifi_sta_mode && b2l_wifi_sta_pending()) {
            asked = 1;                  /* mode 26: iOS asks for something else (a leave, another network, off) */
            break;
        }
        if (began - second >= 1000u) {
            frames = (unsigned)((uint64_t)(j->rx_cmplt + j->tx_w - second_at) * 1000u / (began - second));
            second = began;
            second_at = j->rx_cmplt + j->tx_w;
        }
        if (wifi_sta_mode) {
            /* (the second under way counts as soon as it has more than the one before) */
            const unsigned so_far = j->rx_cmplt + j->tx_w - second_at;
            r = wifi_air_step(regions, info, d2h_mb, last, next, joined, so_far > frames ? so_far : frames);
            if (r) break;
            if (manners < WIFI_MANNERS && !wifi_air.running && !j->ptk_after && !j->ptk_pending && wifi_ms() - real_start >= WIFI_MANNERS_MS &&
                (r = wifi_manners(regions, info, d2h_mb, last, next, manners++)) != 0) break;
            if (!wifi_air.running && !j->ptk_after && !j->ptk_pending) {
                const int off = b2l_fb_display_is_off();
                const int quiet = b2l_wifi_doze_quiet(off, off && b2l_dark_drew_lately(), !off && wifi_doze_on > 1,
                    off ? 0 : b2l_touched_ms_ago(), b2l_bt_linked(), b2l_mfc_encoded_ms_ago());
                const int pm = b2l_wifi_doze_step(&doze, wifi_ms(), quiet, so_far > frames ? so_far : frames, wifi_doze_losses);
                if (pm >= 0 && (r = wifi_doze_set(regions, info, d2h_mb, last, next, &doze, pm)) != 0) break;
                /* (round 164; with a car or headphones linked everything passes, as with the display on) */
                const int sleeps = quiet == 1 && doze.on && b2l_wifi_sleep_asked && wifi_ws.answer < B2L_WS_REFUSED && !b2l_bt_linked();
                if (sleeps != wifi_filtered && (r = wifi_filter_set(regions, info, d2h_mb, last, next, sleeps)) != 0) break;
                const int skips = quiet == 1 && doze.on && !b2l_bt_linked();
                if (skips != wifi_skipping && !(skips && wifi_skip_off) &&
                    (r = wifi_skip_set(regions, info, d2h_mb, last, next, skips)) != 0) break;
            }
        }
        /* Round 144: every frame of the pass goes on the ring, then one write index and one doorbell for them all, as
         * DHD does. They lie in two windows, so a pair for each frame took about 0.15 ms of it (boot 150: up to 33
         * frames in a pass, the longest pass 4 to 6 ms), and what was coming in waited meanwhile. */
        const unsigned put_from = j->tx_w;
        while (!j->ptk_after && (unsigned)__builtin_popcountll(j->tx_busy) < wifi_txbufs - 1 &&
            !(j->tx_busy >> (j->tx_w % WIFI_TX_ITEMS) & 1u)) {
            const unsigned len = b2l_net_dequeue(frame, sizeof(frame));
            if (len < 14) break;
            const int put = wifi_tx_put(j, frame, (unsigned)(frame[12] << 8 | frame[13]), frame + 14, len - 14);
            if (put) unsent++;
            else sent++;
            pass_sent++;
            if (!wifi_light && !put && (r = wifi_tx_ring(regions, info, j)) != 0) break;
        }
        if (wifi_light && j->tx_w != put_from) r = wifi_tx_ring(regions, info, j);
        if (r) break;
        const unsigned waiting = b2l_net_waiting();
        if (waiting != 0) {
            if ((unsigned)__builtin_popcountll(j->tx_busy) >= wifi_txbufs - 1) held_window++;
            else held_slot++;
        }
        if (pass_sent > most) most = pass_sent;
        passes++;
        if (wifi_ms() - began > longest) longest = wifi_ms() - began;
        const int dark = wifi_dark_ms > 10 && !wifi_air.running && b2l_fb_display_is_off();
        lively = wifi_lively(lively, j->rx_cmplt - rx_before, j->rx_group - group_before, j->tx_w != tx_before, dark);
        step = lively ? 2 : 10;
        if (!lively && dark) {
            static int said_dark;
            step = wifi_dark_ms;
            dark_looks++;
            if (!said_dark) {
                said_dark = 1;
                wlog("mode 25: the display is off and nothing moves: the link is looked at every %u ms until a frame "
                    "comes or goes (b2l_wifi_dark_ms)\n", step);
            }
        }
        if (lively == WIFI_LIVELY) moved = wifi_ms();
        if (wifi_filtered && dark && !lively && !j->tx_busy && !j->eapol_len && !j->gtk_pending && !j->ptk_pending && !j->ptk_after &&
            wifi_ms() - moved >= B2L_WS_QUIET_MS && !waiting && !b2l_dark_drew_lately() && wifi_ws.answer < B2L_WS_REFUSED) {
            unsigned slept = 0;
            if ((r = wifi_nap(regions, info, last, next, j, &slept)) != 0) break;
            ms += slept;
            if (slept) step = 0;        /* (what it kept for us is looked at now) */
        }
        if (step) delay_for_interval(step, NSEC_PER_MSEC);
        ms += step;
        /* (round 135: a link's first report after 15 s, for the links that last less than a minute: a car's) */
        if (ms - reported >= (reported ? b2l_report_apart(60) * 1000u : 15000u)) {
            reported = ms;
            wlog("mode 25: after about %u s: %u frames received, %u sent (%u not sent, %u in flight, %u completed, %u "
                "given up on, %u completions not ok); group keys renewed %u\n", ms / 1000, j->rx_cmplt - rx_start, sent,
                unsent, (unsigned)__builtin_popcountll(j->tx_busy), j->tx_done, j->tx_lost, j->tx_bad, j->group_keys);
            wlog("mode 25: sending: %u passes in %u ms by the clock, the longest %u ms of work; at most %u frames in one "
                "pass; frames left waiting %u times for the chip's fill (%u in flight) and %u times for a slot still out\n",
                passes, wifi_ms() - real_start, longest, most, held_window, wifi_txbufs - 1, held_slot);
            if (dark_looks)
                wlog("mode 25: %u of those passes came %u ms after the one before, the display off; %u of all frames "
                    "received since the last account were for a group, not for this phone\n", dark_looks, wifi_dark_ms,
                    j->rx_group - dark_group);
            if (doze.ever)
                wlog("mode 26: the radio may have slept %u s on this link\n", b2l_wifi_doze_ms(&doze, wifi_ms()) / 1000);
            if (wifi_ws.times)
                wlog("mode 26: the chip slept %u times since the start, %u s in all; woken by its pin %u, frames of ours %u, the display %u, "
                    "iOS %u, the clock %u, a Bluetooth link %u; the link was in L1.2 %u times, L1 %u, awake %u; %u failures\n",
                    wifi_ws.times, wifi_ws.asleep_ms / 1000, wifi_ws.by[B2L_WS_BY_CHIP], wifi_ws.by[B2L_WS_BY_FRAMES],
                    wifi_ws.by[B2L_WS_BY_DISPLAY], wifi_ws.by[B2L_WS_BY_IOS], wifi_ws.by[B2L_WS_BY_CLOCK], wifi_ws.by[B2L_WS_BY_LINK],
                    wifi_found[2], wifi_found[1], wifi_found[0], wifi_ws.fails);
            /* (after a night, and with the display on: a question would wake it) */
            if (doze.ever && !dark && wifi_account_said < 12) {
                static uint32_t rested;
                if (doze.slept + wifi_ws.asleep_ms - rested >= 600000u) {
                    rested = doze.slept + wifi_ws.asleep_ms;
                    wifi_account_said++;
                    if ((r = wifi_account(regions, info, d2h_mb, last, next)) != 0) break;
                }
            }
            dark_looks = 0;
            dark_group = j->rx_group;
            passes = longest = most = held_window = held_slot = 0;
            real_start = wifi_ms();
            b2l_net_report();
        }
    }
    if (wifi_filtered && r >= 0 && wifi_filter_set(regions, info, d2h_mb, last, next, 0)) r = -1;     /* the next network's DHCP is for everybody */
    if (wifi_skipping && r >= 0 && wifi_skip_set(regions, info, d2h_mb, last, next, 0)) r = -1;
    if (asked && doze.on) {                             /* what comes next, a join or a scan, finds it awake */
        r = wifi_doze_set(regions, info, d2h_mb, last, next, &doze, 0);
    } else if (!asked && !j->goes && b2l_wifi_doze_blamed(&doze, wifi_ms())) {
        wifi_doze_losses++;
        wlog("mode 26: the link ended while the radio could sleep (%u of them)%s\n", wifi_doze_losses,
            wifi_doze_losses >= B2L_DOZE_LOSSES ? ": it listens all the time from now on, until the phone starts again" : "");
    }
    if (wifi_sta_mode) {
        b2l_wifi_sta_ending();
        r = wifi_air_end(regions, info, d2h_mb, last, next, j, r, !asked && !j->goes);
    }
    wifi_serving = 0;
    b2l_net_link(0);
    /* (left for the trial of Apple's direct link: iOS did not ask, and is told that the link was lost) */
    if (wifi_sta_mode) wifi_sta_lost = asked && !b2l_wifi_sta_cell_wanted() ? 0 : r ? WIFI_EIO : WIFI_ECONNRESET;
    if (r)
        wlog("mode 25: the service stopped after about %u s: a ring access failed\n", ms / 1000);
    else if (asked)
        wlog("mode 26: the link was left after about %u s, as iOS asked; %u frames received, %u sent; group keys "
            "renewed %u\n", ms / 1000, j->rx_cmplt - rx_start, sent, j->group_keys);
    else if (stuck >= 20)
        wlog("mode 26: the link is given up after about %u s: the firmware takes no more frames; %u frames received, "
            "%u sent\n", ms / 1000, j->rx_cmplt - rx_start, sent);
    else
        wlog("mode 25: the link ended after about %u s: %s (reason %u); %u frames received, %u sent; group keys "
            "renewed %u\n", ms / 1000, j->deauth ? "the network let us go" : "the link went down",
            j->deauth ? (unsigned)j->deauth - 1 : 0, j->rx_cmplt - rx_start, sent, j->group_keys);
    b2l_net_report();
    return r < 0 ? -1 : 0;
}

/* An IPv4 header's checksum. */
static unsigned
wifi_ip_sum(const uint8_t *h, unsigned n)
{
    uint32_t sum = 0;
    for (unsigned i = 0; i + 1 < n; i += 2) sum += (uint32_t)(h[i] << 8 | h[i + 1]);
    while (sum >> 16) sum = (sum & 0xffffu) + (sum >> 16);
    return ~sum & 0xffffu;
}

/*
 * Leave as a station leaves: WLC_DISASSOC with reason 3 (deauthenticated, leaving). Round 115, mode 26: also when the
 * network let us go, as DHD does: the firmware keeps the network and tries to join it again by itself (boot 114: its
 * own reassociation ran into our next join). Then, in mode 26, flow ring 2 goes.
 */
static int
wifi_join_end(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next, struct wifi_join_state *j)
{
    int status = 0, r;
    if ((j->set_ssid == 1 && !j->deauth) || (wifi_sta_mode && (j->set_ssid == 1 || j->link || j->deauth))) {
        uint8_t scb[12];
        memset(scb, 0, sizeof(scb));
        wifi_put(scb, 3, 4);
        memcpy(scb + 4, j->aa, 6);
        r = wifi_join_set(regions, info, d2h_mb, last, next, 52, "WLC_DISASSOC", scb, sizeof(scb), 0x400u, &status);
        if (r) return r;
        for (unsigned waited = 0; waited < 1000 && j->link != -1; waited += 20) {
            r = wifi_join_look(regions, info, d2h_mb, last, next, j);
            if (r) return r;
            delay_for_interval(20, NSEC_PER_MSEC);
        }
        wlog("mode 23: WLC_DISASSOC: status %d; link %s\n", status, j->link == -1 ? "down" : "not reported down");
    }
    if (wifi_sta_mode && j->flow_asked) return wifi_join_flow_delete(regions, info, d2h_mb, last, next, j);
    return 0;
}

static int
wifi_host_join(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next, const struct wifi_scan *s)
{
    static struct wifi_join_state j;
    int status = 0, r = 0;
    if (!wifi_join) {
        wlog("mode 23: no join record in the private attachment; no join\n");
        return 0;
    }
    wifi_sta_error = WIFI_EIO;
    if (!wifi_rx_ready) {
        wlog("mode 23: the receive path is not ready (mode 22); no join\n");
        return 0;
    }
    if (!s->target) {
        wifi_sta_error = WIFI_ENOENT;
        if (s->directed)
            wlog("mode 23: the network the private record names was not heard, not even asked by name; no join\n");
        else
            wlog("mode 23: the network the private record names was not heard in the three passes; no join\n");
        return 0;
    }
    memset(&j, 0, sizeof(j));
    memcpy(j.aa, s->target_bssid, 6);
    if (!wifi_chosen_mac(j.spa)) {
        wlog("mode 23: no station address in /chosen; no join\n");
        return 0;
    }
    /* The network's RSN element, from its beacon or probe response. */
    const uint8_t *ie = s->target_rsn;
    const unsigned n = s->target_rsn_len, channel = s->target_channel;
    unsigned group = 0, ccmp = 0, psk = 0, psk256 = 0, sae = 0, caps = 0;
    const int rsn = n >= 8 && ie[0] == 48 && (ie[2] | ie[3] << 8) == 1;
    if (rsn) {
        unsigned p = 4;
        if (p + 4 <= n && ie[p] == 0 && ie[p + 1] == 0x0f && ie[p + 2] == 0xac) group = ie[p + 3];
        p += 4;
        const unsigned pairwise = p + 2 <= n ? (unsigned)(ie[p] | ie[p + 1] << 8) : 0;
        p += 2;
        for (unsigned i = 0; i < pairwise && p + 4 <= n; i++, p += 4)
            if (ie[p] == 0 && ie[p + 1] == 0x0f && ie[p + 2] == 0xac && ie[p + 3] == 4) ccmp = 1;
        const unsigned akms = p + 2 <= n ? (unsigned)(ie[p] | ie[p + 1] << 8) : 0;
        p += 2;
        for (unsigned i = 0; i < akms && p + 4 <= n; i++, p += 4) {
            if (ie[p] || ie[p + 1] != 0x0f || ie[p + 2] != 0xac) continue;
            psk |= ie[p + 3] == 2;
            psk256 |= ie[p + 3] == 6;
            sae |= ie[p + 3] == 8;
        }
        if (p + 2 <= n) caps = ie[p] | ie[p + 1] << 8;
    }
    wlog("mode 23: the network the private record names: channel %u (%s GHz), RSSI %d dBm; RSN %s: group "
        "cipher %u, pairwise CCMP %s, AKM PSK %s, PSK-SHA256 %s, SAE %s; protected management frames %s\n", channel,
        (s->target_chanspec & 0xc000u) == 0 ? "2.4" : "5/6", s->target_rssi, rsn ? "present" : "absent", group,
        ccmp ? "yes" : "no", psk ? "yes" : "no", psk256 ? "yes" : "no", sae ? "yes" : "no",
        (caps & 0x40u) ? "required" : (caps & 0x80u) ? "capable" : "off");
    j.open = wifi_join[9] == 0;
    if (j.open && n != 0) {
        wlog("mode 23: asked without a key, and the network has a security element: no join\n");
        wifi_sta_error = WIFI_EOPNOTSUPP;
        return 0;
    }
    if (!j.open && (!rsn || !ccmp || !psk || (group != 4 && group != 2) || (caps & 0x40u))) {
        wlog("mode 23: not a WPA2-PSK network with CCMP that lets a station go without PMF; no join\n");
        wifi_sta_error = WIFI_EOPNOTSUPP;
        return 0;
    }
    /* Round 115: each setting waited 2 s for its answer, which came in 20 ms: a join took 35 s, and after WLC_SET_SSID
     * the network's message 1 waited so long that it had let us go before message 2 went out (boot 114, join 2). */
    wifi_quick = wifi_sta_mode != 0;
    /* The PMK: 64 hex digits as they are, else PBKDF2 of the passphrase with the name. */
    uint8_t ssid[32], pass[64];
    const unsigned sl = s->target_ssid_len, pl = wifi_join[9];
    memcpy(ssid, s->target_ssid, sl);
    if (!s->target_exact)
        wlog("mode 23: the network's name equals the record's only ignoring letter case; its own spelling is used "
            "for the join and the PMK\n");
    memcpy(pass, wifi_join + 44, pl);
    uint64_t t0 = mach_absolute_time(), ns = 0;
    if (pl == 64) {
        for (unsigned i = 0; i < 32; i++) {
            unsigned v = 0;
            for (unsigned h = 0; h < 2; h++) {
                const unsigned c = pass[2 * i + h];
                v = v << 4 | (c <= '9' ? c - '0' : (c | 0x20u) - 'a' + 10);
            }
            j.pmk[i] = (uint8_t)v;
        }
    } else if (!j.open) {
        b2l_pbkdf2_sha1(pass, pl, ssid, sl, 4096, j.pmk, 32);
    }
    memset(pass, 0, sizeof(pass));
    absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
    wlog("mode 23: PMK %s in %llu ms\n", j.open ? "none, an open network," : pl == 64 ? "given as 64 hex digits" :
        "derived from the passphrase (PBKDF2-HMAC-SHA1, 4096 rounds)", ns / 1000000);
    /* Ours: version 1, the network's group cipher, CCMP, PSK, no capabilities. */
    static const uint8_t base[22] = { 48, 20, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 2,
                                      0, 0 };
    memcpy(j.ie, base, sizeof(base));
    j.ie[7] = (uint8_t)group;
    j.ie_len = j.open ? 0 : sizeof(base);
    j.group = group;
    /* The firmware's security, as brcmfmac sets it for a host supplicant.
     * Round 116 (boot 115): "roam_off" 1. After 46 s the firmware moved by
     * itself to another access point of the same network (event 9, a
     * reassociation); the new one's message 1 came from another address, was
     * not taken for ours, and the network let us go (reason 15). The firmware
     * no longer moves on its own: a lost link is joined again by iOS. */
    static const struct { unsigned cmd; const char *name; } sets[7] = {
        { 20, "WLC_SET_INFRA" }, { 22, "WLC_SET_AUTH" }, { 263, "wsec" }, { 263, "wpa_auth" }, { 263, "mfp" },
        { 263, "roam_off" }, { 263, "assoc_listen" },   /* round 171: what is for us is to be kept for so many beacons */
    };
    /* (an open network: no cipher, no key management, and no element of ours: an empty one takes the last join's away) */
    const uint32_t values[7] = { 1, 0, j.open ? 0 : group == 2 ? 6u : 4u, j.open ? 0 : 0x80u, 0, 1, 10 };
    for (unsigned i = 0; i < 7; i++) {
        uint8_t v[4];
        wifi_put(v, values[i], 4);
        r = wifi_join_set(regions, info, d2h_mb, last, next, sets[i].cmd, sets[i].name, v, 4, 0x400u, &status);
        if (r) goto out;
        wlog("mode 23: %s %#x: status %d\n", sets[i].name, values[i], status);
    }
    r = wifi_join_set(regions, info, d2h_mb, last, next, 263, "wpaie", j.ie, j.ie_len, 0x400u, &status);
    if (r) goto out;
    wlog("mode 23: wpaie (our RSN element, %u bytes): status %d\n", j.ie_len, status);
    if (wifi_band_pref)
        wlog("mode 24: band preference b2l_wifi_band=%u: the network chosen is on %s\n", wifi_band_pref,
            (wifi_band_pref == 5) == (s->target_channel > 14) ? "that band" : "the other band (none heard on it)");
    /* Rounds 103-104 set msglevel; the firmware answered -14, then -37: dropped. */
    /* Round 102: boot 101's counters after the join had 4 data frames, all
     * "undecryptable" (likely the network's four copies of message 1); the
     * same counters before the join tell what the join itself brought. */
    if (wifi_brcmfmac && !wifi_sta_mode) {
        wifi_join_counters(regions, info, d2h_mb, last, next, "before the join");
        wifi_rx_scan("before the join");
    }
    /* The join: brcmf_join_params, the name, the network's address and its channel. */
    uint8_t join[52];
    unsigned waited = 0, tries = 0, msg2_at = 0;
    memset(ssid, 0, sizeof(ssid));
    j.rx_read = last->d2h_write[2] < wifi_rings[4].items ? last->d2h_write[2] : 0;
    j.tx_seen = last->d2h_write[1] < wifi_rings[3].items ? last->d2h_write[1] : 0;
    wifi_cpl_skip(0, j.tx_seen);
    wifi_cpl_skip(1, j.rx_read);
    j.rx_next = wifi_rx_posted ? wifi_rx_posted : wifi_rxbufs;      /* mode 26: where the last join left the ring */
    wifi_joining = &j;
again:
    /* Round 115, mode 26: up to three tries, the first on the channel the scan heard the network on, the others on
     * all of them (boot 114, joins 3 and 4: SET_SSID status 3, no network, though just heard). */
    tries++;
    memset(join, 0, sizeof(join));
    wifi_put(join, sl, 4);
    memcpy(join + 4, s->target_ssid, sl);
    memcpy(join + 36, j.aa, 6);
    if (tries == 1) {
        wifi_put(join + 44, 1, 4);
        wifi_put(join + 48, s->target_chanspec, 2);
    }
    r = wifi_join_set(regions, info, d2h_mb, last, next, 26, "WLC_SET_SSID", join, sizeof(join), 0x600u, &status);
    memset(join, 0, sizeof(join));
    memset(wifi_host + WIFI_HOST_IOVAR_IN + 0x600u, 0, 0x200u);     /* the name leaves the DMA input too */
    CleanPoC_DcacheRegion((vm_offset_t)wifi_host + WIFI_HOST_IOVAR_IN + 0x600u, 0x200u);
    if (r) goto out;
    wlog("mode 23: WLC_SET_SSID (the name, address and channel; none logged): status %d\n", status);
    if (status) goto out;
    /* Up to 10 s: association, the flow ring, the 4-way handshake as its messages come. */
    msg2_at = 0;
    for (waited = 0; waited < 10000; waited += 20) {
        r = wifi_join_look(regions, info, d2h_mb, last, next, &j);
        if (r) goto out;
        if (j.link == 1 && !j.flow_asked) {
            r = wifi_join_flow(regions, info, next, &j);
            if (r) goto out;
        }
        if (j.flow_done && !j.flow_ok) {
            j.flow_ok = j.flow_status == 0;
            wlog("mode 23: flow ring 2 created: status %u\n", j.flow_status);
            if (!j.flow_ok) break;
            j.flow_done = 2;
        }
        if (j.open && j.set_ssid == 1 && j.link == 1 && j.flow_ok && !j.deauth) break;  /* that is all there is to it */
        if (wifi_brcmfmac && !j.open && j.flow_ok && !j.eapol_len && (!wifi_hostcap || waited - msg2_at >= 600))
            wifi_join_sniff(&j);                /* round 109: frames written without a completion */
        if (j.eapol_len && j.flow_ok) {
            r = wifi_join_handshake(regions, info, &j);
            j.eapol_len = 0;
            if (r) goto out;
            if (j.msg2 && !msg2_at) msg2_at = waited;
        }
        if (j.msg4 && j.tx_done >= j.msg4_tx) break;
        if (j.deauth || j.set_ssid > 1 || j.link == -1) break;
        if (waited % 500 == 0 && waited <= 6000) {
            /* boot 97: what the rings do while the network should be sending message 1 */
            uint32_t rx_taken = 0;
            uint64_t now_deadline;
            clock_interval_to_deadline(2000, NSEC_PER_MSEC, &now_deadline);
            if (wifi_bp_read(regions, info[2] + 4, &rx_taken, now_deadline)) goto out;
            wlog("mode 23: at %u ms: link %s; completion writes %u %u %u; receive buffers taken %u of %u posted; "
                "receive completions read %u (%u of them frames)\n", waited, j.link == 1 ? "up" : j.link ? "down" :
                "not reported", last->d2h_write[0], last->d2h_write[1], last->d2h_write[2], rx_taken,
                j.rx_next % wifi_rings[1].items, j.rx_items, j.rx_cmplt);
        }
        delay_for_interval(20, NSEC_PER_MSEC);
    }
    wlog("mode 23: after %u ms: SET_SSID %s, link %s; 4-way messages 1 x%u, 2 x%u, 3 x%u (MIC failures %u), "
        "4 x%u; transmit completions %u (%u not ok); other EAPOL %u; %u events; %s\n", waited,
        j.set_ssid == 1 ? "succeeded" : j.set_ssid ? "failed" : "not reported", j.link == 1 ? "up" :
        j.link ? "down" : "not reported", j.msg1, j.msg2, j.msg3, j.mic_bad, j.msg4, j.tx_done, j.tx_bad,
        j.eapol_other, j.events, j.deauth ? "the network let us go" : "still associated");
    /*
     * Mode 26: a join that ends here is answered so: no message 3 in the half second after our message 2, or a bad
     * MIC, is a wrong passphrase. Let go sooner than that, the network had stopped waiting for us (round 115).
     */
    const int refused = j.mic_bad || (j.msg1 && !j.msg3 && waited >= msg2_at + 500);
    const int in = !j.deauth && (j.open ? j.set_ssid == 1 && j.link == 1 && j.flow_ok : j.msg4 != 0);
    wifi_sta_error = in ? WIFI_EIO : refused ? WIFI_EAUTH : WIFI_ETIMEDOUT;
    if (wifi_sta_mode && tries < 3 && !refused && !in) {
        wlog("mode 26: try %u of 3 did not come through (%s): once more, on every channel\n", tries, j.deauth ?
            "the network let us go" : j.set_ssid > 1 ? "the firmware did not find it" : "no answer");
        r = wifi_join_end(regions, info, d2h_mb, last, next, &j);
        if (r) goto out;
        delay_for_interval(200, NSEC_PER_MSEC);
        r = wifi_join_look(regions, info, d2h_mb, last, next, &j);      /* what the last try still had to say */
        if (r) goto out;
        j.set_ssid = j.link = j.deauth = 0;
        j.goes = 0;
        j.msg1 = j.msg2 = j.msg3 = j.msg4 = j.msg4_tx = j.mic_bad = j.eapol_other = j.eapol_len = j.events = 0;
        j.have_ptk = j.have_snonce = j.gtk_len = j.gtk_id = j.gtk_pending = 0;
        j.flow_asked = j.flow_done = j.flow_status = j.flow_ok = 0;
        j.tx_w = j.tx_done = j.tx_bad = 0;
        j.tx_busy = 0;
        goto again;
    }
    if (wifi_brcmfmac && !wifi_sta_mode) {
        wlog("mode 24: EAPOL-Key frames read from the receive buffers without a completion: %u\n", j.sniffed);
        wifi_join_counters(regions, info, d2h_mb, last, next, "after the join");
        wifi_rx_scan("after the join");
        static const char *const dumps[] = { "pktpool", "pcie", "pciedev", "rxlfrag" };
        for (unsigned d = 0; d < sizeof(dumps) / sizeof(dumps[0]); d++)
            wifi_join_dump(regions, info, d2h_mb, last, next, dumps[d], s->target_ssid, s->target_ssid_len);
    }
    if (in) {
        static const uint8_t none[6] = { 0 };
        int pairwise = 0, group_status = 0;
        if (!j.open)
            r = wifi_join_key(regions, info, d2h_mb, last, next, 0, j.ptk + 32, 16, 4, 2, NULL, j.aa, &pairwise);
        if (r) goto out;
        if (j.gtk_len == 32) {                  /* TKIP: the two MIC keys change places for a station */
            uint8_t t[8];
            memcpy(t, j.gtk + 24, 8);
            memcpy(j.gtk + 24, j.gtk + 16, 8);
            memcpy(j.gtk + 16, t, 8);
            memset(t, 0, sizeof(t));
        }
        if (j.gtk_len) {
            r = wifi_join_key(regions, info, d2h_mb, last, next, j.gtk_id, j.gtk, j.gtk_len, j.gtk_len == 32 ? 2 : 4,
                0, j.gtk_rsc, none, &group_status);
            if (r) goto out;
        }
        if (j.open) wlog("mode 23: an open network: no key to set\n");
        else wlog("mode 23: pairwise key (CCMP) set: status %d; group key (id %u, %u bytes) %s: status %d\n", pairwise,
            j.gtk_id, j.gtk_len, j.gtk_len ? "set" : "not given", group_status);
        j.keyed = pairwise == 0;
        if (j.keyed && wifi_service_mode) {
            /* round 110: the link stays, for en0 */
            r = wifi_service(regions, info, d2h_mb, last, next, &j, s);
            if (r) goto out;
        } else if (j.keyed) {
            /* The data path both ways: a DHCP discover, broadcast, and what comes back in 3 s. */
            static const uint8_t broadcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
            uint8_t d[20 + 8 + 249];
            memset(d, 0, sizeof(d));
            read_frandom(&j.xid, sizeof(j.xid));
            uint8_t *ip = d, *udp = d + 20, *b = d + 28;
            ip[0] = 0x45;
            ip[2] = (uint8_t)(sizeof(d) >> 8);
            ip[3] = (uint8_t)sizeof(d);
            ip[8] = 64;
            ip[9] = 17;
            memset(ip + 16, 0xff, 4);
            const unsigned sum = wifi_ip_sum(ip, 20);
            ip[10] = (uint8_t)(sum >> 8);
            ip[11] = (uint8_t)sum;
            udp[1] = 68;
            udp[3] = 67;
            udp[4] = (uint8_t)((8 + 249) >> 8);
            udp[5] = (uint8_t)(8 + 249);
            b[0] = 1;
            b[1] = 1;
            b[2] = 6;
            b[4] = (uint8_t)(j.xid >> 24);
            b[5] = (uint8_t)(j.xid >> 16);
            b[6] = (uint8_t)(j.xid >> 8);
            b[7] = (uint8_t)j.xid;
            b[10] = 0x80;                       /* broadcast the reply */
            memcpy(b + 28, j.spa, 6);
            b[236] = 0x63;
            b[237] = 0x82;
            b[238] = 0x53;
            b[239] = 0x63;
            static const uint8_t options[9] = { 53, 1, 1, 55, 3, 1, 3, 6, 255 };
            memcpy(b + 240, options, sizeof(options));
            r = wifi_join_send(regions, info, &j, broadcast, 0x0800u, d, sizeof(d));
            if (r < 0) goto out;
            for (waited = 0; waited < 3000 && !j.offer && !j.deauth; waited += 20) {
                r = wifi_join_look(regions, info, d2h_mb, last, next, &j);
                if (r) goto out;
                delay_for_interval(20, NSEC_PER_MSEC);
            }
            wlog("mode 23: DHCP discover %s; within %u ms: %u frames (%u ARP, %u IPv4, %u IPv6, %u other), "
                "DHCP offers %u (no address logged)%s\n", r == 0 ? "sent" : "not sent", waited, j.frames, j.arp,
                j.ipv4, j.ipv6, j.other, j.offer, j.offer ? ": the link carries data both ways" : "");
            if (wifi_brcmfmac)
                wifi_rx_scan("after the DHCP discover");
        }
    }
    r = wifi_join_end(regions, info, d2h_mb, last, next, &j);
out:
    wifi_quick = wifi_quick_base;
    wifi_joining = NULL;
    if (j.rx_next) wifi_rx_posted = j.rx_next;
    memset(&j, 0, sizeof(j));
    return r < 0 ? -1 : 0;
}

/*
 * S10 port, mode 22 (boots 90-91: the active scan heard 4 networks; the
 * firmware has no supplicant of its own, sup_wpa -23): what a join through a
 * host supplicant needs first, with nothing sent to the air. The association
 * events go on in event_msgs and are read back: SET_SSID, JOIN, AUTH,
 * DEAUTH, DEAUTH_IND, ASSOC, REASSOC, DISASSOC, DISASSOC_IND, LINK and
 * PSK_SUP. "wsec" and "wpa_auth" are read as they are. Then the receive
 * path: 32 buffers of 2 KiB on the H2D rx post ring (host_rxbuf_post_t, as
 * dhd_prot_rxbuf_post), and how many the firmware takes. Before a join it
 * receives nothing into them.
 */
/* The receive buffers: request ids from 0x100, apart from the control
 * buffers' 1 to 12; the epoch counts from 1, as the control ring's. */
static unsigned wifi_rx_early;          /* mode 24: posted at start, before WLC_UP */
static int
wifi_rx_post(struct wifi_region *regions, const uint32_t *info, const char *tag)
{
    uint64_t deadline;
    for (unsigned k = 0; k < wifi_rxbufs; k++) {
        uint8_t *e = wifi_host + wifi_rings[1].offset + wifi_rings[1].size * k;
        const uint64_t pa = wifi_host_pa + wifi_rxbuf_off + (uint64_t)WIFI_RXBUF_BYTES * k;
        memset(e, 0, wifi_rings[1].size);
        if (wifi_brcmfmac)                      /* round 108: what the device writes shows */
            memset(wifi_host + wifi_rxbuf_off + (size_t)WIFI_RXBUF_BYTES * k, WIFI_RX_FILL, WIFI_RXBUF_BYTES);
        e[0] = 0x11;                            /* MSG_TYPE_RXBUF_POST */
        e[3] = (uint8_t)((1 + k) % 253);
        wifi_put(e + 4, 0x100u + k, 4);
        wifi_put(e + 10, wifi_rxbuf_len, 2);    /* data_buf_len; no metadata buffer */
        wifi_put(e + 24, (uint32_t)pa, 4);
        wifi_put(e + 28, (uint32_t)(pa >> 32), 4);
    }
    CleanPoC_DcacheRegion((vm_offset_t)wifi_host + wifi_rxbuf_off, wifi_rxbufs * WIFI_RXBUF_BYTES);
    CleanPoC_DcacheRegion((vm_offset_t)wifi_host + wifi_rings[1].offset, wifi_rxbufs * wifi_rings[1].size);
    clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
    if (wifi_tcm_set(regions, info[1] + 4, wifi_rxbufs, deadline) ||
        wifi_bp_write(regions, WIFI_PCIE_CORE + WIFI_H2D_DB0, 0xff000000u | wifi_rxbufs, deadline)) {
        wlog("%s: rx post write index or DB0 failed\n", tag);
        return -1;
    }
    wlog("mode 22: %u receive buffers of %u bytes posted on the rx post ring, write index %u, DB0 %#x\n",
        wifi_rxbufs, wifi_rxbuf_len, wifi_rxbufs, 0xff000000u | wifi_rxbufs);
    return 0;
}

static int
wifi_host_datapath(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next)
{
    /* bits 0 1 3 5 6 7, 9 11 12, 16, 46 */
    static const uint8_t assoc[16] = { 0xeb, 0x1a, 0x01, 0, 0, 0x40 };
    const uint8_t *answer = NULL;
    unsigned bytes = 0, had = 0;
    int status = 0, r;
    uint64_t deadline;
    wifi_rx_ready = 0;
    r = wifi_host_repost(regions, info, last, *next, 11);
    if (r < 0) return -1;
    *next += (unsigned)r;
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 22", (*next)++, 262, "event_msgs", NULL, 0, 32,
        WIFI_HOST_IOVAR_IN + 0xe00u, &answer, &bytes, &status);
    if (r) return r < 0 ? -1 : 0;
    if (status != 0 || bytes < 16) {
        wlog("mode 22: event_msgs (status %d, %u bytes): not read; left as it is\n", status, bytes);
        return 0;
    }
    uint8_t mask[16];
    memcpy(mask, answer, 16);
    for (unsigned k = 0; k < 16; k++) {
        had += (unsigned)__builtin_popcount(mask[k] & assoc[k]);
        mask[k] |= assoc[k];
    }
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 22", (*next)++, 263, "event_msgs", mask, 16, 27,
        WIFI_HOST_IOVAR_IN, &answer, &bytes, &status);
    if (r) return r < 0 ? -1 : 0;
    wlog("mode 22: association events (SET_SSID JOIN AUTH DEAUTH DEAUTH_IND ASSOC REASSOC DISASSOC DISASSOC_IND "
        "LINK PSK_SUP): %u of 11 were on; set: status %d\n", had, status);
    r = wifi_host_repost(regions, info, last, *next, 11);
    if (r < 0) return -1;
    *next += (unsigned)r;
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 22", (*next)++, 262, "event_msgs", NULL, 0, 32,
        WIFI_HOST_IOVAR_IN + 0xe00u, &answer, &bytes, &status);
    if (r) return r < 0 ? -1 : 0;
    unsigned on = 0;
    for (unsigned k = 0; status == 0 && bytes >= 16 && k < 16; k++)
        on += (unsigned)__builtin_popcount(answer[k] & assoc[k]);
    wlog("mode 22: event_msgs read back (status %d): %u of the 11 association events on\n", status, on);
    static const char *const vars[2] = { "wsec", "wpa_auth" };
    for (unsigned v = 0; v < 2; v++) {
        r = wifi_host_repost(regions, info, last, *next, 11);
        if (r < 0) return -1;
        *next += (unsigned)r;
        r = wifi_host_var(regions, info, d2h_mb, last, "mode 22", (*next)++, 262, vars[v], NULL, 0, 32,
            WIFI_HOST_IOVAR_IN + 0x800u + 0x200u * v, &answer, &bytes, &status);
        if (r) return r < 0 ? -1 : 0;
        if (status == 0 && bytes >= 4) wlog("mode 22: %s (status 0): %#x\n", vars[v], wifi_le32(answer));
        else wlog("mode 22: %s (status %d, %u bytes): not given\n", vars[v], status, bytes);
    }
    if (wifi_brcmfmac) {
        /* Boot 98: DHD asks the firmware what size its receive buffers must be. */
        r = wifi_host_repost(regions, info, last, *next, 11);
        if (r < 0) return -1;
        *next += (unsigned)r;
        r = wifi_host_var(regions, info, d2h_mb, last, "mode 24", (*next)++, 262, "rxbufpost_sz", NULL, 0, 32,
            WIFI_HOST_IOVAR_IN + 0xc00u, &answer, &bytes, &status);
        if (r) return r < 0 ? -1 : 0;
        const unsigned want = status == 0 && bytes >= 2 ? (unsigned)(answer[0] | answer[1] << 8) : 0;
        wifi_rxbuf_len = want >= 256 && want <= WIFI_RXBUF_BYTES ? want : WIFI_RXBUF_BYTES;
        if (status == 0 && bytes >= 2)
            wlog("mode 24: rxbufpost_sz (status 0): %u bytes; the receive buffers are posted with %u, as DHD does\n",
                want, wifi_rxbuf_len);
        else
            wlog("mode 24: rxbufpost_sz (status %d, %u bytes): not given; the receive buffers are posted with %u\n",
                status, bytes, wifi_rxbuf_len);
    }
    if (wifi_rx_early) {
        wlog("mode 24: the %u receive buffers were posted at start, before WLC_UP, as DHD and brcmfmac post them\n",
            wifi_rxbufs);
    } else if (wifi_rx_post(regions, info, "mode 22")) {
        return -1;
    }
    uint32_t taken = 0;
    unsigned waited = 0;
    for (; waited < 1000; waited += 100) {
        delay_for_interval(100, NSEC_PER_MSEC);
        clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
        if (wifi_bp_read(regions, info[2] + 4, &taken, deadline)) return -1;
        if (taken == wifi_rxbufs) break;
    }
    clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
    if (wifi_host_view(regions, info, d2h_mb, last, deadline)) return -1;
    wlog("mode 22: the firmware took %u of the %u receive buffers within %u ms; rx completions written %u "
        "(none expected before a join)\n", taken, wifi_rxbufs, waited + 100, last->d2h_write[2]);
    wifi_rx_ready = taken != 0;
    return 0;
}

/*
 * Mode 26: one escan pass for iOS, active unless asked passive, directed when a name is given (it leaves the
 * parameters and the DMA input as soon as the request is sent); its results go into *s and, through
 * wifi_scan_event, into what the station side heard. what: the log's words, NULL for none. 0: done; 1: refused or
 * not answered; -1: a failed access.
 *
 * Round 134: nchans chanspecs (WIFI_PLAN_MOST at most; params has room for them after its `size` bytes) are the
 * only channels scanned, dwell ms of an active scan on each (0: the firmware's own); 0 chanspecs is every channel,
 * as before. The count goes where the parameters end (channel_num, its low half) and the list right after them,
 * in whole words; both leave the parameters with the request. *refused (NULL: not wanted): the firmware's own no.
 */
static int
wifi_sta_pass(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next, struct wifi_scan *s, uint32_t *at, uint8_t *params, unsigned size, unsigned ssid, unsigned q,
    int v2, const uint8_t *name, unsigned name_len, int passive, const char *what, const uint16_t *chans,
    unsigned nchans, unsigned dwell, int *refused)
{
    int status = 0, r;
    uint64_t deadline;
    if (refused) *refused = 0;
    if (nchans > WIFI_PLAN_MOST) return 1;
    /* What a join or an earlier pass read and gave back is not read again: the scan starts where they stopped. */
    *at = wifi_d2h_parsed;
    clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
    if (wifi_host_view(regions, info, d2h_mb, last, deadline)) return -1;
    r = wifi_escan_send(regions, info, d2h_mb, last, next, params, size, ssid, q, v2, name, name_len, passive, chans, nchans,
        dwell, &status);
    if (r) return r < 0 ? -1 : 1;
    if (status) {
        if (what) wlog("mode 26: %s: escan refused, status %d\n", what, status);
        if (refused) *refused = 1;
        return 1;
    }
    const unsigned results = s->results, networks = s->networks;
    unsigned ms = 0;
    s->done = 0;
    s->final_status = 0;
    if (wifi_scan_wait(regions, info, d2h_mb, last, next, s, at, &ms)) return -1;
    if (what)
        wlog("mode 26: %s: escan %s after about %u ms (final status %u): %u results, %u networks new to it\n", what,
            s->done ? "finished" : "not finished", ms, s->final_status, s->results - results, s->networks - networks);
    return s->done ? 0 : 1;
}

/*
 * Round 115. Boot 114: after the link was lost the scans heard 3 to 5 networks or none by turns, and none at all in
 * the last two minutes, each one running its full time and ending well. Three scans of every channel in a row that
 * hear nothing: the firmware's own account of its packets goes to the log (the first time), then the radio is
 * taken down and up (WLC_DOWN, WLC_UP), ten times a boot at most. Nothing is joined at that moment.
 */
static int
wifi_sta_heard_any(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next, unsigned networks)
{
    static unsigned silent, restarts;
    static const struct { unsigned cmd; const char *name; } steps[2] = { { 3, "WLC_DOWN" }, { 2, "WLC_UP" } };
    const uint8_t zero[4] = { 0 };
    int status[2] = { 0, 0 }, r;
    silent = networks ? 0 : silent + 1;
    if (silent < 3 || restarts >= 10) return 0;
    silent = 0;
    wifi_quick = 1;
    if (!restarts++) {
        wifi_join_dump(regions, info, d2h_mb, last, next, "pktpool", NULL, 0);
        wifi_join_counters(regions, info, d2h_mb, last, next, "with nothing heard");
    }
    for (unsigned i = 0; i < 2; i++) {
        r = wifi_join_set(regions, info, d2h_mb, last, next, steps[i].cmd, steps[i].name, zero, 4, 0x400u, &status[i]);
        if (r) break;
    }
    wifi_quick = wifi_quick_base;
    wlog("mode 26: three scans in a row heard nothing: the radio taken down and up (%u of 10): status %d, %d%s\n",
        restarts, status[0], status[1], r ? ", NOT answered" : "");
    return r < 0 ? -1 : 0;
}

/* ---- round 182: the trial of Apple's direct link (b2l_wifi_cell.h; "airdrop" on the USB console) ---- */

static int
wifi_cell_get(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last, unsigned *next,
    unsigned cmd, const char *name, const uint8_t *value, unsigned value_bytes, unsigned length, const uint8_t **answer, unsigned *bytes,
    int *status)
{
    int r = wifi_host_repost(regions, info, last, *next, 11);
    if (r < 0) return -1;
    *next += (unsigned)r;
    *answer = NULL;
    *bytes = 0;
    *status = 0;
    return wifi_host_var(regions, info, d2h_mb, last, "the trial", (*next)++, cmd, name, value, value_bytes, length,
        WIFI_HOST_IOVAR_IN + 0x400u, answer, bytes, status);
}

/* What the firmware says it can do. Questions alone: nothing is changed by one (the stock driver asks "interface_create" so for its version). */
static int
wifi_cell_ask(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last, unsigned *next)
{
    static const struct { uint16_t cmd, zeroes, length; const char *name, *of; } asks[] = {
        { 262, 0, 32, "actframe_ver", "the form of an action frame to send (1, 6, 2: the one known here)" },
        { 262, 0, 32, "aibss", "its own ad-hoc mode" }, { 262, 0, 32, "ibss_coalesce_allowed", "ad-hoc cells of one name becoming one" },
        { 262, 20, 40, "interface_create", "more than one station, and the form to ask for one" }, { 262, 0, 32, "mchan", "two channels by turns" },
        { 262, 0, 32, "rsdb_mode", "two radios at a time" }, { 262, 0, 32, "mpc", "off when nothing is joined" }, { 262, 0, 32, "nan", "Wi-Fi Aware" },
        { 19, 4, 4, "WLC_GET_INFRA", "1: networks, 0: ad-hoc" }, { 75, 4, 4, "WLC_GET_BCNPRD", "from one beacon to the next" },
        { 107, 4, 4, "WLC_GET_MONITOR", "hears everything" },
    };
    static const uint8_t zero[20];
    for (unsigned i = 0; i < sizeof(asks) / sizeof(asks[0]); i++) {
        const uint8_t *answer;
        unsigned bytes;
        int status, r = wifi_cell_get(regions, info, d2h_mb, last, next, asks[i].cmd, asks[i].name, asks[i].zeroes ? zero : NULL,
            asks[i].zeroes, asks[i].length, &answer, &bytes, &status);
        if (r < 0) return -1;
        if (r || status || !answer) wlog("airdrop: %s: %s: %s (%d)\n", asks[i].name, asks[i].of, r ? "no answer" : "refused", status);
        else wlog("airdrop: %s: %s: %#x %#x (%u bytes)\n", asks[i].name, asks[i].of, bytes >= 4 ? wifi_le32(answer) : 0,
            bytes >= 8 ? wifi_le32(answer + 4) : 0, bytes);
    }
    return 0;
}

/*
 * The trial. An ad-hoc cell of our own on the link's fixed address, on one channel, for some seconds: what is heard of Apple's frames is
 * counted, and nine times a second we say who we are, as its master. Or (B2L_CELL_LISTEN) no cell: only our frames, each staying on the
 * channel for a tenth of a second, in case a cell is refused and the firmware passes on what it hears meanwhile. At the end
 * everything set here is as it was. Nothing is joined when it starts (the service has ended); a Bluetooth link, which may be a car's, ends it
 * at once. 0: go on, whatever came of it; -1: a failed access.
 */
static int
wifi_cell_trial(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last, unsigned *next)
{
    static struct wifi_join_state j;
    static const char name[] = "b2l-cell";
    const uint8_t *answer;
    uint8_t v[4], mask[16], had[16], spa[6], join[52], frame[B2L_CELL_ACTION_HEAD + B2L_CELL_FRAME_MOST];
    unsigned channel = 0, seconds = 0, bytes, opened = 0, masked = 0, dwell = 100, refused = 0, frames = 0, taken = 0, said = 0;
    uint32_t pm = 0, mpc = 0;
    int status = 0, r, pm_had, mpc_had = 1;             /* 0: known, and put back at the end */
    const unsigned what = b2l_wifi_sta_cell_take(&channel, &seconds);

    if (!what || !wifi_chosen_mac(spa) || b2l_bt_linked()) {
        wlog("airdrop: not now%s\n", what ? ": a Bluetooth link" : "");
        return 0;
    }
    wifi_quick = 1;
    r = what & B2L_CELL_ASK ? wifi_cell_ask(regions, info, d2h_mb, last, next) : 0;
    if (r || !(what & (B2L_CELL_OPEN | B2L_CELL_LISTEN)) || !b2l_cell_chanspec(channel)) {
        wifi_quick = wifi_quick_base;
        return r;
    }
    memset(&j, 0, sizeof(j));
    memset(&wifi_cell, 0, sizeof(wifi_cell));
    memcpy(wifi_cell.self, spa, 6);
    wifi_cell.channel = channel;
    wifi_cell_sent = wifi_cell_not_sent = wifi_cell_last = 0;
    j.rx_read = last->d2h_write[2] < wifi_rings[4].items ? last->d2h_write[2] : 0;      /* as a join begins (wifi_host_join) */
    j.tx_seen = last->d2h_write[1] < wifi_rings[3].items ? last->d2h_write[1] : 0;
    wifi_cpl_skip(0, j.tx_seen);
    wifi_cpl_skip(1, j.rx_read);
    j.rx_next = wifi_rx_posted ? wifi_rx_posted : wifi_rxbufs;
    wifi_joining = &j;
    wifi_cell_on = 1;
    pm_had = wifi_ask(regions, info, d2h_mb, last, next, 85, "WLC_GET_PM", &pm);
    if (pm_had < 0) { r = -1; goto out; }
    r = wifi_cell_get(regions, info, d2h_mb, last, next, 262, "mpc", NULL, 0, 32, &answer, &bytes, &status);
    if (r < 0) goto out;
    if (!r && !status && bytes >= 4) { mpc = wifi_le32(answer); mpc_had = 0; }
    r = wifi_cell_get(regions, info, d2h_mb, last, next, 262, "event_msgs", NULL, 0, 32, &answer, &bytes, &status);
    if (r < 0) goto out;
    if (!r && !status && bytes >= 16) {
        static const uint8_t on[4] = { 59, 60, 70, 75 };
        memcpy(had, answer, 16);
        memcpy(mask, had, 16);
        for (unsigned i = 0; i < 4; i++) mask[on[i] / 8] |= (uint8_t)(1u << on[i] % 8);
        r = wifi_join_set(regions, info, d2h_mb, last, next, 263, "event_msgs", mask, 16, 0x400u, &status);
        masked = !r;
        if (r) goto out;
        wlog("airdrop: the firmware is to tell of action frames: status %d\n", status);
    }
    static const struct { uint16_t cmd; const char *name; uint32_t value; int cell; } sets[] = {
        { 86, "WLC_SET_PM", 0, 0 }, { 263, "mpc", 0, 0 }, { 20, "WLC_SET_INFRA", 0, 1 }, { 22, "WLC_SET_AUTH", 0, 1 }, { 263, "wsec", 0, 1 },
        { 263, "wpa_auth", 0, 1 }, { 76, "WLC_SET_BCNPRD", 10000, 1 },
    };
    for (unsigned i = 0; i < sizeof(sets) / sizeof(sets[0]); i++) {
        if (sets[i].cell && !(what & B2L_CELL_OPEN)) continue;
        wifi_put(v, sets[i].value, 4);
        r = wifi_join_set(regions, info, d2h_mb, last, next, sets[i].cmd, sets[i].name, v, 4, 0x400u, &status);
        if (r) goto out;
        if (status) wlog("airdrop: %s %u: refused, status %d\n", sets[i].name, sets[i].value, status);
    }
    if (what & B2L_CELL_OPEN) {
        opened = 1;
        r = wifi_join_set(regions, info, d2h_mb, last, next, 282, "WLC_SET_DESIRED_BSSID", b2l_cell_bssid, 6, 0x400u, &status);
        if (r) goto out;
        wlog("airdrop: the cell's address asked for: status %d\n", status);
        memset(join, 0, sizeof(join));
        wifi_put(join, sizeof(name) - 1, 4);
        memcpy(join + 4, name, sizeof(name) - 1);
        memcpy(join + 36, b2l_cell_bssid, 6);
        wifi_put(join + 44, 1, 4);
        wifi_put(join + 48, b2l_cell_chanspec(channel), 2);
        r = wifi_join_set(regions, info, d2h_mb, last, next, 26, "WLC_SET_SSID", join, sizeof(join), 0x600u, &status);
        if (r) goto out;
        wlog("airdrop: a cell on channel %u asked for: status %d\n", channel, status);
        unsigned waited = 0;
        for (; !status && waited < 6000 && !(j.set_ssid && j.link) && j.set_ssid < 2; waited += 10) {
            r = wifi_join_look(regions, info, d2h_mb, last, next, &j);
            if (r) goto out;
            delay_for_interval(10, NSEC_PER_MSEC);
        }
        r = wifi_cell_get(regions, info, d2h_mb, last, next, 23, "WLC_GET_BSSID", NULL, 0, 6, &answer, &bytes, &status);
        if (r < 0) goto out;
        const int in = !r && !status && bytes >= 6, ours = in && !memcmp(answer, b2l_cell_bssid, 6);
        wlog("airdrop: after %u ms: the firmware %s, the link %s; the cell's address is %s (status %d)\n", waited, j.set_ssid == 1 ?
            "made it" : j.set_ssid ? "could not" : "said nothing", j.link == 1 ? "up" : j.link ? "down" : "not said", ours ?
            "THE ONE ASKED FOR" : in ? "another" : "none", status);
        if (in) dwell = 0;                      /* the radio is on the channel by itself; without a cell each frame keeps it there */
    }
    const uint64_t began = mach_absolute_time();
    uint64_t due = 0;
    for (;;) {
        uint64_t us = 0;
        absolutetime_to_nanoseconds(mach_absolute_time() - began, &us);
        us /= 1000;
        if (us >= (uint64_t)seconds * 1000000u || b2l_bt_linked()) break;
        r = wifi_join_look(regions, info, d2h_mb, last, next, &j);
        if (r) goto out;
        if ((what & B2L_CELL_SEND) && us >= due && refused < 6) {
            const unsigned n = b2l_cell_frame(frame + B2L_CELL_ACTION_HEAD, B2L_CELL_FRAME_MOST, spa, channel, us, frames % 4 == 0,
                b2l_wifi_country);
            b2l_cell_action_head(frame, channel, dwell, ++frames, n);
            r = wifi_join_set(regions, info, d2h_mb, last, next, 263, "actframe", frame, B2L_CELL_ACTION_HEAD + n, 0x600u, &status);
            if (r < 0) goto out;
            if (r || status) {
                if (refused++ < 2) wlog("airdrop: a frame of %u bytes, %u ms on the channel: refused, status %d\n", n, dwell, r ? 0 : status);
                if (!dwell) dwell = 10;
            } else if (!taken++) {
                wlog("airdrop: the first frame (%u bytes) is taken\n", n);
            }
            due = us + B2L_CELL_EVERY_US;
        }
        if (us / 5000000u > said) {
            said = (unsigned)(us / 5000000u);
            wlog("airdrop: %u s: heard %u action frames: %u short, %u long, %u not Apple's, %u not read; %u stations; of ours %u taken, %u "
                "sent, %u not (%u), %u refused; %u data frames\n", said * 5, wifi_cell.action, wifi_cell.psf, wifi_cell.mif, wifi_cell.others,
                wifi_cell.malformed, wifi_cell.peers, taken, wifi_cell_sent, wifi_cell_not_sent, wifi_cell_last, refused, j.rx_cmplt);
        }
        delay_for_interval(3, NSEC_PER_MSEC);
    }
    r = 0;
    for (unsigned k = 0; k < wifi_cell.peers; k++) {
        const struct b2l_cell_peer *p = &wifi_cell.peer[k];
        wlog("airdrop: station %u: kind %u (1 Mac, 2 iPhone), version %u.%u, %u frames (%u long), %d dBm, here in %u slots of 16, metric %u, "
            "%s\n", k + 1, p->device, p->version >> 4, p->version & 15, p->frames, p->mif, p->rssi, p->slots, p->metric,
            p->follows ? "FOLLOWS US" : "follows another");
    }
    wlog("airdrop: over: %u stations heard, %u frames of others\n", wifi_cell.peers, wifi_cell.crowd);
out:
    if (r >= 0) {
        /* everything as it was; what does not answer is left */
        static const uint8_t all[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
        int e = 0;
        if (opened) {
            uint8_t scb[12];
            memset(scb, 0, sizeof(scb));
            wifi_put(scb, 3, 4);
            memcpy(scb + 4, b2l_cell_bssid, 6);
            e = wifi_join_set(regions, info, d2h_mb, last, next, 52, "WLC_DISASSOC", scb, sizeof(scb), 0x400u, &status);
            if (e >= 0) e = wifi_join_set(regions, info, d2h_mb, last, next, 282, "WLC_SET_DESIRED_BSSID", all, 6, 0x400u, &status);
            wifi_put(v, 1, 4);
            if (e >= 0) e = wifi_join_set(regions, info, d2h_mb, last, next, 20, "WLC_SET_INFRA", v, 4, 0x400u, &status);
            wifi_put(v, 100, 4);
            if (e >= 0) e = wifi_join_set(regions, info, d2h_mb, last, next, 76, "WLC_SET_BCNPRD", v, 4, 0x400u, &status);
        }
        if (e >= 0 && masked) e = wifi_join_set(regions, info, d2h_mb, last, next, 263, "event_msgs", had, 16, 0x400u, &status);
        wifi_put(v, pm, 4);
        if (e >= 0 && !pm_had) e = wifi_join_set(regions, info, d2h_mb, last, next, 86, "WLC_SET_PM", v, 4, 0x400u, &status);
        wifi_put(v, mpc, 4);
        if (e >= 0 && !mpc_had) e = wifi_join_set(regions, info, d2h_mb, last, next, 263, "mpc", v, 4, 0x400u, &status);
        if (e >= 0) e = wifi_join_look(regions, info, d2h_mb, last, next, &j);          /* what the cell's end still had to say */
        if (e < 0) r = -1;
        wlog("airdrop: the radio is iOS's again%s\n", e ? ", but it did not answer everything" : "");
    }
    wifi_cell_on = 0;
    wifi_joining = NULL;
    if (j.rx_next) wifi_rx_posted = j.rx_next;
    memset(&j, 0, sizeof(j));
    wifi_quick = wifi_quick_base;
    return r < 0 ? -1 : 0;
}

/*
 * Mode 26: the radio given to iOS. en0 is made as a Wi-Fi interface with its link down, the station side starts
 * (the private record's network, if any, is the standing one, asked for first) and this thread then does what it
 * is asked, one request at a time, for as long as the kernel runs: a scan (what is heard goes to iOS's list), a
 * join (scans for the network asked for, then mode 23's join and mode 25's service until something else is asked
 * or the network lets us go; flow ring 2 is deleted after each link) or a leave. Logged: counts, verdicts and
 * status codes; never a network's name or address, a passphrase or a key.
 */
static int
wifi_sta_radio(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next, uint32_t *at, uint8_t *params, unsigned size, unsigned ssid, unsigned q, int v2)
{
    static uint8_t name[32], pass[64];
    uint8_t spa[6];
    unsigned name_len = 0, pass_len = 0, flags = 0, scans = 0, joins = 0, leaves = 0;
    if (!wifi_rx_ready) {
        wlog("mode 26: the receive path is not ready (mode 22); Wi-Fi is not given to iOS\n");
        return 0;
    }
    if (!wifi_chosen_mac(spa)) {
        wlog("mode 26: no station address in /chosen; Wi-Fi is not given to iOS\n");
        return 0;
    }
    if (b2l_net_attach_wireless(spa)) {
        wlog("mode 26: en0 could not be made; Wi-Fi is not given to iOS\n");
        return 0;
    }
    /* What a scan is asked with, for the service loop too (wifi_air_step); b2l_wifi_air=0: never there. */
    uint32_t air_on = 1;
    PE_parse_boot_argn("b2l_wifi_air", &air_on, sizeof(air_on));
    memset(&wifi_air, 0, sizeof(wifi_air));
    if (air_on) wifi_air.params = params;
    wifi_air.size = size;
    wifi_air.ssid = ssid;
    wifi_air.q = q;
    wifi_air.v2 = v2;
    wifi_air.again = 1;
    PE_parse_boot_argn("b2l_air_again", &wifi_air.again, sizeof(wifi_air.again));
    /* Round 135: the record's network is the kernel's own only with b2l_wifi_home=1 (see wifi_home). */
    const uint8_t *const own = wifi_home ? wifi_join : NULL;
    b2l_wifi_sta_start(spa, own ? own + 12 : NULL, own ? own[8] : 0, own ? own + 44 : NULL, own ? own[9] : 0);
    wlog("mode 26: en0 is a Wi-Fi interface (link down); the radio takes iOS's requests now%s; %u ms after the "
        "kernel started\n", own ? ", the private record's network asked for first (b2l_wifi_home=1)" : wifi_join ?
        ", and the kernel joins nothing by itself: the private record's network is iOS's to ask for (Settings)" :
        ", no private record", wifi_ms());
    for (;;) {
        const int kind = b2l_wifi_sta_next(5000, name, &name_len, pass, &pass_len, &flags);
        if (kind < 0) break;                    /* the station side is gone */
        if (b2l_wifi_sta_cell_wanted()) {       /* (what iOS asked waits for it: 60 s at most) */
            if (wifi_cell_trial(regions, info, d2h_mb, last, next)) return -1;
            *at = wifi_d2h_parsed;
            if (kind == 0) continue;
        }
        if (kind == 0) continue;
        if (kind == 1) {
            /* A scan: iOS's list is what this one hears. */
            struct wifi_scan s;
            memset(&s, 0, sizeof(s));
            s.rssi_min = 1000;
            s.rssi_max = -1000;
            s.logged = 12;                      /* no line per result ... */
            s.compared = 16;                    /* ... nor per network */
            s.others = 4;
            b2l_wifi_sta_heard_reset();
            /* Round 134: the channels iOS named and its time on each; none: every channel, as before. */
            uint16_t chans[WIFI_PLAN_MOST] = { 0 };
            unsigned dwell = 0, listed_ms = 0;
            int no = 0;
            const unsigned nchans = b2l_wifi_sta_scan_plan(chans, WIFI_PLAN_MOST, &dwell);
            uint64_t began = mach_absolute_time(), ended = 0;
            int r = wifi_sta_pass(regions, info, d2h_mb, last, next, &s, at, params, size, ssid, q, v2,
                name_len ? name : NULL, name_len, (flags & 1u) != 0, NULL, chans, nchans, dwell, &no);
            absolutetime_to_nanoseconds(mach_absolute_time() - began, &ended);
            listed_ms = (unsigned)(ended / 1000000u);
            /* ... and once more on every channel when the firmware would not take the list, or when a list heard
             * nothing and no list has heard anything yet in this boot (the station side decides). */
            const int again = nchans != 0 && r >= 0 && b2l_wifi_sta_scan_planned(nchans, no, r ? 0 : s.networks);
            if (again)
                r = wifi_sta_pass(regions, info, d2h_mb, last, next, &s, at, params, size, ssid, q, v2,
                    name_len ? name : NULL, name_len, (flags & 1u) != 0, NULL, NULL, 0, 0, NULL);
            memset(name, 0, sizeof(name));
            if (r < 0) {
                b2l_wifi_sta_done(WIFI_EIO);
                return -1;
            }
            scans++;
            if (nchans && (scans <= 40 || scans % 50 == 0))
                wlog("mode 26: scan %u for iOS: a list of %u channels, %u ms on each (0: the firmware's own): about "
                    "%u ms%s%s\n", scans, nchans, dwell, listed_ms, no ? ", refused by the firmware" : "",
                    again ? "; done once more on every channel" : "");
            if (scans <= 20 || scans % 50 == 0)
                wlog("mode 26: scan %u for iOS (%s%s): %s; %u networks (%u on 5 GHz, %u named, %u hidden, %u wider "
                    "than 20 MHz); answered at %u ms\n", scans, (flags & 1u) ? "passive" : "active",
                    name_len ? ", directed" : "", r ? "not done" : "done", s.networks, s.networks_5g, s.named,
                    s.hidden, s.wide, wifi_ms());
            if (s.two_minds && scans <= 20)
                wlog("mode 26: scan %u: %u results whose own primary-channel byte names another channel than their "
                    "chanspec does\n", scans, s.two_minds);
            b2l_wifi_sta_done(r ? WIFI_EIO : 0);
            /* (three scans that hear nothing: scans of every channel only, a list may well be of empty ones) */
            if (!r && !name_len && (!nchans || again) &&
                wifi_sta_heard_any(regions, info, d2h_mb, last, next, s.networks)) return -1;
        } else if (kind == 2) {
            /* A join: the network asked for becomes the join record mode 23 reads, in memory only. */
            joins++;
            wifi_sta_answered = 0;
            wifi_sta_error = WIFI_EIO;
            wifi_sta_lost = 0;
            memset(wifi_sta_record, 0, sizeof(wifi_sta_record));
            memcpy(wifi_sta_record, "B2LJOIN1", 8);
            wifi_sta_record[8] = (uint8_t)name_len;
            wifi_sta_record[9] = (uint8_t)pass_len;
            memcpy(wifi_sta_record + 12, name, name_len);
            memcpy(wifi_sta_record + 44, pass, pass_len);
            memset(name, 0, sizeof(name));
            memset(pass, 0, sizeof(pass));
            const uint8_t *file = wifi_join;
            wifi_join = wifi_sta_record;
            wlog("mode 26: join %u asked by iOS (%s%s) at %u ms\n", joins, pass_len == 0 ? "an open network" : pass_len == 64 ? "a key" : "a passphrase",
                (flags & 2u) ? "; the station side's own, the standing network" : "", wifi_ms());
            struct wifi_scan s;
            memset(&s, 0, sizeof(s));
            s.rssi_min = 1000;
            s.rssi_max = -1000;
            s.logged = 12;
            if (joins > 3) s.compared = 16;
            /*
             * Round 135. Boot 137: iOS found the car's network in 0.1 s, on the one channel the car had named, and
             * asked to join it; the join then began with a pass of every channel, 2.3 s, to find it again. Where the
             * last scans heard the network is known (the station side's list): that is looked at first, by name, 100
             * ms a channel. Not there any more, or refused: the pass of every channel, as before.
             */
            uint16_t on[WIFI_JOIN_ON] = { 0 };
            const unsigned on_n = b2l_wifi_sta_heard_on(wifi_sta_record + 12, wifi_sta_record[8], on, WIFI_JOIN_ON);
            int r = 0;
            if (on_n) {
                r = wifi_sta_pass(regions, info, d2h_mb, last, next, &s, at, params, size, ssid, q, v2,
                    wifi_sta_record + 12, wifi_sta_record[8], 0, "the join's pass where the network was last heard", on,
                    on_n, 100, NULL);
                if (r > 0) r = 0;       /* refused, or not finished: the pass of every channel decides */
            }
            if (r == 0 && !s.target) {
                r = wifi_sta_pass(regions, info, d2h_mb, last, next, &s, at, params, size, ssid, q, v2, NULL, 0, 0,
                    "the join's active pass", NULL, 0, 0, NULL);
                if (r == 0 && wifi_sta_heard_any(regions, info, d2h_mb, last, next, s.networks)) r = -1;
            }
            /* Round 134: a join the station side asked for by itself (the standing network, again), the network not
             * heard, and somebody waits for the radio: it ends here, not heard, and the other goes first. */
            const int gives_way = r >= 0 && !s.target && (flags & 2u) && b2l_wifi_sta_gives_way();
            if (gives_way) {
                wifi_sta_error = WIFI_ENOENT;
                wlog("mode 26: join %u is the station side's own and the network was not heard: the directed pass "
                    "is left out, somebody waits for the radio\n", joins);
            } else if (r >= 0 && !s.target) {
                r = wifi_sta_pass(regions, info, d2h_mb, last, next, &s, at, params, size, ssid, q, v2,
                    wifi_sta_record + 12, wifi_sta_record[8], 0, "the join's directed pass", NULL, 0, 0, NULL);
                s.directed = r == 0;
            }
            if (r >= 0 && !gives_way) r = wifi_host_join(regions, info, d2h_mb, last, next, &s);
            wifi_join = file;
            memset(wifi_sta_record, 0, sizeof(wifi_sta_record));
            memset(&s, 0, sizeof(s));           /* the network's name and address */
            if (!wifi_sta_answered) b2l_wifi_sta_done(r < 0 ? WIFI_EIO : wifi_sta_error);
            else b2l_wifi_sta_left(r < 0 ? WIFI_EIO : wifi_sta_lost);
            wlog("mode 26: join %u: %s; ended at %u ms\n", joins, !wifi_sta_answered ? (wifi_sta_error == WIFI_ENOENT ?
                "not done, the network was not heard" : wifi_sta_error == WIFI_EAUTH ? "not done, the passphrase "
                "looks wrong (no message 3)" : wifi_sta_error == WIFI_ETIMEDOUT ? "not done, timed out" :
                wifi_sta_error == WIFI_EOPNOTSUPP ? "not done, a protection not built" : "not done") :
                wifi_sta_lost ? "joined, then the network let us go" : "joined, then left as iOS asked", wifi_ms());
            if (r < 0) return -1;
        } else {
            /* A leave: any link has already ended (the service stops when anything is asked). */
            leaves++;
            b2l_wifi_sta_done(0);
            if (leaves <= 20) wlog("mode 26: leave %u asked by iOS: nothing joined now\n", leaves);
        }
    }
    return 0;
}

static int
wifi_host_scan(struct wifi_region *regions, const uint32_t *info, uint32_t d2h_mb, struct wifi_host_view *last,
    unsigned *next, unsigned mode)
{
    const uint8_t *answer = NULL;
    unsigned bytes = 0;
    int status = 0, r;
    uint64_t deadline;
    static const unsigned pairs[3] = { 9, 11, 7 };     /* 9 and 10, 11 and 12, then 7 and 8 */
    for (unsigned k = 0; k < 3; k++) {
        r = wifi_host_repost(regions, info, last, *next, pairs[k]);
        if (r < 0) return -1;
        *next += (unsigned)r;
    }
    uint32_t at = last->d2h_count;
    unsigned given = 0;
    for (unsigned id = 3; id <= 6; id++) {
        if (!(wifi_events_held & (1u << id))) {
            wifi_host_event_post((*next)++, id);
            given++;
        }
    }
    wlog("mode 18: completion read index %u given back; ioctl-response buffers 7 to 12 posted again, "
        "%u used event buffers given back\n", last->d2h_write[0], given);
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 18", (*next)++, 262, "scan_ver", NULL, 0, 32,
        WIFI_HOST_IOVAR_IN + 0xc00u, &answer, &bytes, &status);
    if (r) return r < 0 ? -1 : 0;
    /* wl_scan_version_t: version, length, scan_ver_major. Boot 79: 1, 6, 2,
     * and escan version 1 was refused with BCME_VERSION (-37). */
    const unsigned major = status == 0 && bytes >= 6 ? (unsigned)(answer[4] | answer[5] << 8) : 0;
    const int v2 = major >= 2;
    if (status == 0 && bytes >= 6)
        wlog("mode 18: scan_ver (status 0, %u bytes): version %u, length %u, major %u; escan version %u sent\n", bytes,
            answer[0] | answer[1] << 8, answer[2] | answer[3] << 8, major, v2 ? 2u : 1u);
    else
        wlog("mode 18: scan_ver (status %d, %u bytes): not given; escan version 1 sent\n", status, bytes);
    /* Boot 80: the escan v2 was refused with BCME_EPERM (-26). What the
     * firmware holds that a scan depends on: its CLM (regulatory) data, its
     * country and its power-saving mode, read only. */
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 18", (*next)++, 262, "clmver", NULL, 0, 512,
        WIFI_HOST_IOVAR_IN + 0x400u, &answer, &bytes, &status);
    if (r) return r < 0 ? -1 : 0;
    char clm[200];
    unsigned clm_n = 0;
    for (unsigned k = 0; status == 0 && k < bytes && answer[k] && clm_n + 4 < sizeof(clm); k++) {
        if (answer[k] == '\n') {
            if (k + 1 < bytes && answer[k + 1]) { clm[clm_n++] = ' '; clm[clm_n++] = '|'; clm[clm_n++] = ' '; }
        } else {
            clm[clm_n++] = answer[k] >= 0x20 && answer[k] <= 0x7e ? (char)answer[k] : '.';
        }
    }
    clm[clm_n] = 0;
    wlog("mode 18: clmver (status %d, %u bytes): %s\n", status, bytes, clm_n ? clm : "(none)");
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 18", (*next)++, 262, "country", NULL, 0, 32,
        WIFI_HOST_IOVAR_IN + 0x600u, &answer, &bytes, &status);
    if (r) return r < 0 ? -1 : 0;
    if (status == 0 && bytes >= 12) {
        /* wl_country_t: country_abbrev[4], rev, ccode[4] */
        char abbrev[5], ccode[5];
        for (unsigned k = 0; k < 4; k++) {
            abbrev[k] = answer[k] >= 0x20 && answer[k] <= 0x7e ? (char)answer[k] : 0;
            ccode[k] = answer[8 + k] >= 0x20 && answer[8 + k] <= 0x7e ? (char)answer[8 + k] : 0;
        }
        abbrev[4] = ccode[4] = 0;
        wlog("mode 18: country (status 0, %u bytes): %s rev %d, ccode %s\n", bytes, abbrev, (int)wifi_le32(answer + 4),
            ccode);
    } else {
        wlog("mode 18: country (status %d, %u bytes): not given\n", status, bytes);
    }
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 18", (*next)++, 262, "mpc", NULL, 0, 32,
        WIFI_HOST_IOVAR_IN + 0x800u, &answer, &bytes, &status);
    if (r) return r < 0 ? -1 : 0;
    if (status == 0 && bytes >= 4) wlog("mode 18: mpc (status 0, %u bytes): %u\n", bytes, wifi_le32(answer));
    else wlog("mode 18: mpc (status %d, %u bytes): not given\n", status, bytes);
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 18", (*next)++, 262, "event_msgs", NULL, 0, 32,
        WIFI_HOST_IOVAR_IN + 0xe00u, &answer, &bytes, &status);
    if (r) return r < 0 ? -1 : 0;
    if (status == 0 && bytes >= 16) {
        uint8_t mask[16];
        memcpy(mask, answer, 16);
        wlog("mode 18: event_msgs (status 0, %u bytes): ESCAN_RESULT %s\n", bytes, mask[8] & 0x20u ? "on" : "off");
        mask[8] |= 0x20u;               /* setbit(mask, WLC_E_ESCAN_RESULT) */
        r = wifi_host_var(regions, info, d2h_mb, last, "mode 18", (*next)++, 263, "event_msgs", mask, 16, 27,
            WIFI_HOST_IOVAR_IN, &answer, &bytes, &status);
        if (r) return r < 0 ? -1 : 0;
        wlog("mode 18: event_msgs set with ESCAN_RESULT: status %d\n", status);
    } else {
        wlog("mode 18: event_msgs (status %d, %u bytes): mask not read, left as it is\n", status, bytes);
    }
    if (mode >= 20) {
        /* Boot 83: with the country IT the scan heard only 2 weak networks on
         * channel 2. Mode 20: the channels the firmware allows now, ioctl
         * WLC_GET_VALID_CHANNELS (217): a wl_uint32_list_t, count then the
         * channels; in, the room for them (64). */
        static const uint8_t room[4] = { 64, 0, 0, 0 };
        r = wifi_host_repost(regions, info, last, *next, 11);
        if (r < 0) return -1;
        *next += (unsigned)r;
        r = wifi_host_var(regions, info, d2h_mb, last, "mode 20", (*next)++, 217, "WLC_GET_VALID_CHANNELS", room, 4,
            260, WIFI_HOST_IOVAR_IN + 0x400u, &answer, &bytes, &status);
        if (r) return r < 0 ? -1 : 0;
        const unsigned count = status == 0 && bytes >= 4 ? wifi_le32(answer) : 0;
        uint32_t allowed[8] = { 0 };
        unsigned in_24 = 0, in_5 = 0;
        for (unsigned k = 0; k < count && 4u + 4u * (k + 1) <= bytes; k++) {
            const unsigned ch = wifi_le32(answer + 4 + 4 * k);
            if (ch == 0 || ch > 255) continue;
            allowed[ch / 32] |= 1u << (ch % 32);
            if (ch <= 14) in_24++;
            else in_5++;
        }
        char list[200];
        wifi_channel_list(allowed, list, sizeof(list));
        wlog("mode 20: valid channels (status %d, %u bytes): %u (%u on 2.4 GHz, %u on 5 GHz):%s\n", status, bytes,
            count, in_24, in_5, count ? list : " none");
    }
    if (mode >= 21) {
        /* Mode 21: what the firmware can do ("cap", a list of words) and
         * whether its own WPA supplicant is on ("sup_wpa"), which decides how
         * a join can be done: with an in-firmware supplicant ("idsup") the
         * passphrase goes to the firmware and it does the 4-way handshake. */
        r = wifi_host_repost(regions, info, last, *next, 9);
        if (r < 0) return -1;
        *next += (unsigned)r;
        r = wifi_host_var(regions, info, d2h_mb, last, "mode 21", (*next)++, 262, "cap", NULL, 0, 2048,
            WIFI_HOST_IOVAR_IN + 0x600u, &answer, &bytes, &status);
        if (r) return r < 0 ? -1 : 0;
        char caps[601];    /* the first 600 characters; boot 90: 512 bytes were too short for the answer */
        unsigned cn = 0;
        int idsup = 0;
        for (unsigned k = 0; status == 0 && k < bytes && answer[k] && cn + 1 < sizeof(caps); k++)
            caps[cn++] = answer[k] >= 0x20 && answer[k] <= 0x7e ? (char)answer[k] : ' ';
        caps[cn] = 0;
        for (unsigned k = 0; k + 5 <= cn; k++)
            if (!memcmp(caps + k, "idsup", 5) && (k == 0 || caps[k - 1] == ' ')) idsup = 1;
        /* Round 177: the kernel's log cuts a line at 255 characters, and the words at the end (Wi-Fi Aware's) were never seen. */
        wlog("mode 21: cap (status %d, %u bytes): %.180s\n", status, bytes, cn ? caps : "(none)");
        for (unsigned k = 180; k < cn; k += 180) wlog("mode 21: cap goes on: %.180s\n", caps + k);
        r = wifi_host_var(regions, info, d2h_mb, last, "mode 21", (*next)++, 262, "sup_wpa", NULL, 0, 32,
            WIFI_HOST_IOVAR_IN + 0x800u, &answer, &bytes, &status);
        if (r) return r < 0 ? -1 : 0;
        wlog("mode 21: in-firmware supplicant: %s; sup_wpa (status %d): %u\n", idsup ? "listed (idsup)" : "not listed",
            status, status == 0 && bytes >= 4 ? wifi_le32(answer) : 0);
    }
    /* wl_escan_params_t (ESCAN_REQ_VERSION 1) or wl_escan_params_v2_t (2):
     * version, action, sync_id, then the scan parameters at 8. Version 1's
     * wl_scan_params_t: SSID at 0, BSSID at 36, bss_type at 42, scan_type
     * (a byte) at 43, nprobes, active, passive and home times at 44 to 56,
     * channel_num at 60. wl_scan_params_v2_t: its own version (2) and length
     * (sizeof, 76) first, SSID at 4, BSSID at 40, bss_type at 46, scan_type
     * (a word) at 48, the times at 52 to 64, channel_num at 68. */
    uint8_t params[80 + 2 * WIFI_PLAN_MOST];    /* (round 134: room for a list of channels after the parameters) */
    const unsigned q = 8, ssid = v2 ? q + 4 : q, times = v2 ? q + 52 : q + 44, size = v2 ? 80u : 72u;
    memset(params, 0, sizeof(params));
    wifi_put(params, v2 ? 2u : 1u, 4);          /* ESCAN_REQ_VERSION(_V2) */
    wifi_put(params + 4, 1, 2);                 /* WL_SCAN_ACTION_START */
    wifi_put(params + 6, 0x5318, 2);            /* sync_id */
    if (v2) {
        wifi_put(params + q, 2, 2);             /* WL_SCAN_PARAMS_VERSION_V2 */
        wifi_put(params + q + 2, 76, 2);        /* sizeof(wl_scan_params_v2_t) */
    }
    memset(params + ssid + 36, 0xff, 6);        /* no SSID, the broadcast BSSID */
    params[ssid + 42] = 2;                      /* DOT11_BSSTYPE_ANY */
    if (v2) wifi_put(params + q + 48, 1, 4);    /* WL_SCANFLAGS_PASSIVE */
    else params[q + 43] = 1;
    wifi_put(params + times, 0xffffffffu, 4);   /* nprobes: the firmware's */
    wifi_put(params + times + 4, 0xffffffffu, 4);       /* active_time: the firmware's */
    wifi_put(params + times + 8, 110, 4);       /* passive_time, ms per channel */
    wifi_put(params + times + 12, 0xffffffffu, 4);      /* home_time: the firmware's */
    wifi_put(params + times + 16, 0, 4);        /* no channel list: every channel it has */
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 18", (*next)++, 263, "escan", params, size, size + 6,
        WIFI_HOST_IOVAR_IN + 0x200u, &answer, &bytes, &status);
    if (r) return r < 0 ? -1 : 0;
    wlog("mode 18: escan v%u (passive, every channel, 110 ms each) set: status %d\n", v2 ? 2u : 1u, status);
    if (status == -26) {
        /* BCME_EPERM, which DHD takes as "not permitted at this time": once
         * more, 1 s later, with ioctl-response buffers 11 and 12 again. */
        delay_for_interval(1000, NSEC_PER_MSEC);
        clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
        if (wifi_host_view(regions, info, d2h_mb, last, deadline)) return -1;
        r = wifi_host_repost(regions, info, last, *next, 11);
        if (r < 0) return -1;
        *next += (unsigned)r;
        r = wifi_host_var(regions, info, d2h_mb, last, "mode 18", (*next)++, 263, "escan", params, size, size + 6,
            WIFI_HOST_IOVAR_IN + 0xa00u, &answer, &bytes, &status);
        if (r) return r < 0 ? -1 : 0;
        wlog("mode 18: escan v%u once more after 1 s: status %d\n", v2 ? 2u : 1u, status);
    }
    struct wifi_scan s;
    memset(&s, 0, sizeof(s));
    s.rssi_min = 1000;
    s.rssi_max = -1000;
    if (status) {
        /* Round 135, mode 26: the commands come one right after the other now, and a scan the firmware will not
         * start yet must not cost the boot its Wi-Fi: iOS asks for scans of its own, and three that hear nothing
         * take the radio down and up (round 115). */
        if (!wifi_brisk) return 0;
        wlog("mode 26: the bring-up's scan was refused (status %d); the radio is given to iOS without it\n", status);
        goto heard;
    }
    unsigned ms = wifi_quick ? 0 : 2000;        /* the escan's own 2 s of polling, when it was watched */
    if (wifi_scan_wait(regions, info, d2h_mb, last, next, &s, &at, &ms)) return -1;
    char list[120];
    wifi_channel_list(s.channels, list, sizeof(list));
    if (s.done)
        wlog("mode 18: escan finished after about %u ms, final status %u\n", ms, s.final_status);
    else
        wlog("mode 18: escan not finished after about %u ms\n", ms);
    wlog("mode 18: %u results, %u networks (%u on 2.4 GHz, %u on 5/6 GHz), RSSI %d to %d dBm; %u other events, "
        "%u malformed; %u event buffers given back\n", s.results, s.networks,
        s.networks - s.networks_5g, s.networks_5g, s.results ? s.rssi_min : 0, s.results ? s.rssi_max : 0, s.others,
        s.malformed, s.given);
    wlog("mode 18: channels heard:%s\n", list[0] ? list : " none");
    /* Round 135, mode 26: this pass was the radio's proof that it hears, finished or not; the second, the active
     * one and the one for the record's network are left to iOS, which scans as soon as the radio is its own. */
    if (wifi_brisk) goto heard;
    if (mode < 20 || !s.done) return 0;
    /* Mode 20: a second pass, the same escan 1 s later, so that one missed
     * beacon does not decide what is heard; networks are counted once over
     * both passes. Still listening only. */
    delay_for_interval(1000, NSEC_PER_MSEC);
    clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
    if (wifi_host_view(regions, info, d2h_mb, last, deadline)) return -1;
    r = wifi_host_repost(regions, info, last, *next, 9);
    if (r < 0) return -1;
    *next += (unsigned)r;
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 20", (*next)++, 263, "escan", params, size, size + 6,
        WIFI_HOST_IOVAR_IN + 0x200u, &answer, &bytes, &status);
    if (r) return r < 0 ? -1 : 0;
    wlog("mode 20: second escan set: status %d\n", status);
    if (status) return 0;
    const unsigned results = s.results, networks = s.networks;
    s.done = 0;
    s.final_status = 0;
    ms = 2000;
    if (wifi_scan_wait(regions, info, d2h_mb, last, next, &s, &at, &ms)) return -1;
    wifi_channel_list(s.channels, list, sizeof(list));
    wlog("mode 20: second escan %s after about %u ms (final status %u): %u results, %u networks not heard in the "
        "first\n", s.done ? "finished" : "not finished", ms, s.final_status, s.results - results, s.networks - networks);
    wlog("mode 20: both passes: %u networks (%u on 2.4 GHz, %u on 5/6 GHz, %u of them new in the second), RSSI %d "
        "to %d dBm; channels heard:%s\n", s.networks, s.networks - s.networks_5g, s.networks_5g,
        (s.networks - networks), s.results ? s.rssi_min : 0, s.results ? s.rssi_max : 0, list[0] ? list : " none");
    if (mode < 21 || !s.done) return 0;
    /*
     * Mode 21: the radio's first transmission. The same escan, active: the
     * firmware sends probe requests where the CLM lets it for the country
     * (IT) and listens elsewhere, and access points answer, hidden ones
     * included. Networks are counted once over all three passes; of each,
     * only whether it has a name is noted, never the name or address.
     */
    delay_for_interval(1000, NSEC_PER_MSEC);
    clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
    if (wifi_host_view(regions, info, d2h_mb, last, deadline)) return -1;
    r = wifi_host_repost(regions, info, last, *next, 11);
    if (r < 0) return -1;
    *next += (unsigned)r;
    if (v2) wifi_put(params + q + 48, 0, 4);     /* scan_type 0: active */
    else params[q + 43] = 0;
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 21", (*next)++, 263, "escan", params, size, size + 6,
        WIFI_HOST_IOVAR_IN + 0x200u, &answer, &bytes, &status);
    if (r) return r < 0 ? -1 : 0;
    wlog("mode 21: active escan (probe requests where the CLM allows them) set: status %d\n", status);
    if (status) return 0;
    const unsigned passive_results = s.results, passive_networks = s.networks;
    s.done = 0;
    s.final_status = 0;
    ms = 2000;
    if (wifi_scan_wait(regions, info, d2h_mb, last, next, &s, &at, &ms)) return -1;
    wifi_channel_list(s.channels, list, sizeof(list));
    wlog("mode 21: active escan %s after about %u ms (final status %u): %u results, %u networks not heard "
        "passively\n", s.done ? "finished" : "not finished", ms, s.final_status, s.results - passive_results,
        s.networks - passive_networks);
    wlog("mode 21: all three passes: %u networks (%u on 2.4 GHz, %u on 5/6 GHz; %u with a name, %u hidden), RSSI %d "
        "to %d dBm; channels heard:%s\n", s.networks, s.networks - s.networks_5g, s.networks_5g, s.named, s.hidden,
        s.results ? s.rssi_min : 0, s.results ? s.rssi_max : 0, list[0] ? list : " none");
    if (mode >= 23 && wifi_join && !s.target && s.done) {
        /*
         * Boot 94: the record's network was not among the six heard (two of
         * them hidden). One more escan, active and directed, with the
         * record's name in the probe requests, as DHD scans for a network it
         * was told to join: an access point that hides its name answers
         * that, and one heard weakly gets one more chance. The name leaves
         * the parameters as soon as the request is sent. Only whether the
         * network answered is logged, never its name or address.
         */
        delay_for_interval(1000, NSEC_PER_MSEC);
        clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
        if (wifi_host_view(regions, info, d2h_mb, last, deadline)) return -1;
        r = wifi_host_repost(regions, info, last, *next, 11);
        if (r < 0) return -1;
        *next += (unsigned)r;
        wifi_put(params + ssid, wifi_join[8], 4);       /* wlc_ssid_t: SSID_len, then the name */
        memcpy(params + ssid + 4, wifi_join + 12, wifi_join[8]);
        r = wifi_host_var(regions, info, d2h_mb, last, "mode 23", (*next)++, 263, "escan", params, size, size + 6,
            WIFI_HOST_IOVAR_IN + 0x200u, &answer, &bytes, &status);
        memset(params + ssid, 0, 36);
        if (r) return r < 0 ? -1 : 0;
        s.directed = status == 0;
        wlog("mode 23: directed active escan for the record's network (its name in the probe requests, never in "
            "the log) set: status %d\n", status);
        if (status == 0) {
            const unsigned seen_results = s.results, seen_networks = s.networks;
            s.done = 0;
            s.final_status = 0;
            ms = 2000;
            if (wifi_scan_wait(regions, info, d2h_mb, last, next, &s, &at, &ms)) return -1;
            wlog("mode 23: directed escan %s after about %u ms (final status %u): %u results, %u networks not heard "
                "before; the record's network %s\n", s.done ? "finished" : "not finished", ms, s.final_status,
                s.results - seen_results, s.networks - seen_networks, s.target ? "answered" : "did not answer");
        }
    }
heard:
    r = mode >= 22 ? wifi_host_datapath(regions, info, d2h_mb, last, next) : 0;
    if (r || mode < 23) return r;
    if (wifi_sta_mode) {
        r = wifi_sta_radio(regions, info, d2h_mb, last, next, &at, params, size, ssid, q, v2);
        b2l_wifi_sta_gone();
        return r;
    }
    return wifi_host_join(regions, info, d2h_mb, last, next, &s);
}

/*
 * S10 port, mode 15: what dhd_sync_with_dongle asks first, one at a time:
 * WLC_GET_VAR "ver" (logged) and "cur_etheraddr" (compared with the NVRAM's
 * macaddr, never logged). Mode 16: the address in the private attachment
 * (/chosen mac-address-wifi0) is the one Samsung's DHD gives the chip; when
 * the chip's differs, WLC_SET_VAR "cur_etheraddr" with it, then read it back.
 * Only verdicts are logged, never an address.
 */
static int
wifi_host_hello(struct wifi_region *regions, uint32_t mode, const uint32_t *info, uint32_t d2h_mb,
    struct wifi_host_view *last)
{
    const uint8_t *answer = NULL;
    unsigned bytes = 0;
    int status = 0, r;
    uint8_t chip[6], nvram[6];
    if (last->h2d_read != 7 || last->d2h_write[0] < 2) {
        wlog("mode 15: the ioctl was not answered (read %u, completions %u); no iovars sent\n", last->h2d_read,
            last->d2h_write[0]);
        return 0;
    }
    if (wifi_host_repost(regions, info, last, 7, 7) != 2) return -1;
    wlog("mode 15: completion read index %u given back; two more ioctl-response buffers posted\n",
        last->d2h_write[0]);
    if (wifi_brisk) {
        wifi_quick = wifi_quick_base = 1;
        wlog("mode 26: from here every command is waited for until its answer only (b2l_wifi_slow=1: 2 s each, "
            "three more scans and the pauses, as before round 135)\n");
    }
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 15", 9, 262, "ver", NULL, 0, 256, WIFI_HOST_IOVAR_IN,
        &answer, &bytes, &status);
    if (r) return r < 0 ? -1 : 0;
    char text[200];
    unsigned n = 0;
    for (; n < bytes && n < sizeof(text) - 1 && answer[n]; n++)
        text[n] = answer[n] >= 0x20 && answer[n] <= 0x7e ? (char)answer[n] : ' ';
    text[n] = 0;
    wlog("mode 15: ver (status %d, %u bytes): %s\n", status, bytes, text);
    r = wifi_host_var(regions, info, d2h_mb, last, "mode 15", 10, 262, "cur_etheraddr", NULL, 0, 32,
        WIFI_HOST_IOVAR_IN + 0x200u, &answer, &bytes, &status);
    if (r) return r < 0 ? -1 : 0;
    if (bytes >= 6) memcpy(chip, answer, 6);
    int have_nvram = wifi_nvram_mac(nvram);
    wlog("mode 15: cur_etheraddr (status %d, %u bytes): %s\n", status, bytes,
        bytes < 6 ? "too short" : !have_nvram ? "no NVRAM macaddr to compare" :
        memcmp(chip, nvram, 6) ? "DIFFERS from the NVRAM macaddr" : "matches the NVRAM macaddr");
    if (mode < 16 || bytes < 6) return 0;
    unsigned next = 11;
    r = wifi_host_mac(regions, info, d2h_mb, last, chip, &next);
    if (r) return r < 0 ? -1 : 0;
    if (mode < 17) return 0;
    if (mode >= 19) {
        r = wifi_host_clm(regions, info, d2h_mb, last, &next);
        if (r) return r < 0 ? -1 : 0;
    }
    r = wifi_host_up(regions, info, d2h_mb, last, &next);
    if (r) return r < 0 ? -1 : 0;   /* unanswered, or WLC_UP refused: no scan */
    return mode >= 18 && wifi_host_scan(regions, info, d2h_mb, last, &next, mode) < 0 ? -1 : 0;
}

/*
 * dhd_prot_init's dongle writes for this firmware (flags: IPC 7, hostready,
 * xorcsum, no DMA indices, 4-byte indices, no IDMA/IFRM/DAR): per common
 * ring base, max items and item size, indices zero (dhd_prot_ring_init),
 * the scratch buffer and its length, host_cap (dhd_set_host_cap: version 7,
 * HOSTCAP_H2D_ENABLE_HOSTRDY, HOSTCAP_DS_NO_OOB_DW, HOSTCAP_UR_FW_NO_TRAP;
 * not EXTENDED_TRAP_DATA, which needs a trap buffer), then dhd_bus_hostready
 * (0x12345678 to DB1). Then dhd_prot_rxbufpost_ctrl twice for ioctl
 * responses and four times for events, one write index update and one DB0
 * with DHD_WRPTR_UPDATE_H2D_DB_MAGIC. Bus mastering stays on for the caller
 * to turn off after the R4 is halted.
 */
static void
wifi_host_start(struct wifi_region *regions, uint32_t mode, uint32_t shared, uint32_t console, uint32_t *console_index)
{
    uint32_t flags = 0, d2h_mb = 0, rings_info = 0, info[5];
    const uint32_t host_cap = 7u | 0x400u | 0x1000u | 0x800000u;
    if (!wifi_host) {
        wifi_brcmfmac = mode >= 24;
        wifi_service_mode = mode >= 25;
        wifi_sta_mode = mode >= 26;
        if (!wifi_sta_mode) wifi_hostcap = 0;
        wifi_tid = wifi_sta_mode ? 0 : 7;
        wifi_txbuf_off = wifi_service_mode ? WIFI_HOST_TXBUF_25 : WIFI_HOST_TXBUF;
        wifi_txbufs = wifi_service_mode ? WIFI_TXBUFS_25 : WIFI_TXBUFS;
        wifi_txbuf_bytes = wifi_service_mode ? WIFI_TXBUF_BYTES_25 : WIFI_TXBUF_BYTES;
        wifi_rxbuf_len = WIFI_RXBUF_BYTES;      /* until mode 24 asks rxbufpost_sz */
        wifi_host_bytes = wifi_brcmfmac ? WIFI_HOST_BYTES_24 : WIFI_HOST_BYTES;
        wifi_rxbufs = wifi_brcmfmac ? WIFI_RXBUFS_24 : WIFI_RXBUFS;
        wifi_rxbuf_off = wifi_brcmfmac ? WIFI_HOST_RXBUF_24 : WIFI_HOST_RXBUF;
        wifi_event_off = wifi_brcmfmac ? WIFI_HOST_EVENT_24 : WIFI_HOST_EVENT;
        if (wifi_brcmfmac)
            wlog("mode 24: the event buffers at host +%#x and the receive buffers at +%#x (a test: does the "
                "device write above 0x20000?)\n", wifi_event_off, wifi_rxbuf_off);
    }
    uint64_t deadline, scratch;
    struct wifi_host_view last;
    clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
    if (wifi_bp_read(regions, shared, &flags, deadline) || wifi_bp_read(regions, shared + 44, &d2h_mb, deadline) ||
        wifi_bp_read(regions, shared + 48, &rings_info, deadline)) {
        wlog("mode 13: shared area unreadable; host side not started\n");
        return;
    }
    if ((flags & 0xffu) != 7 || !(flags & 0x10000000u) || !(flags & 0x40000u) ||
        (flags & (0x10000u | 0x100000u | 0x400000u | 0x1000000u | 0x80000000u))) {
        wlog("mode 13: flags %#x are not IPC 7 with hostready and xorcsum, without DMA or 2-byte indices, "
            "IDMA, IFRM or DAR; host side not started\n", flags);
        return;
    }
    for (unsigned i = 0; i < 5; i++) {
        if (!wifi_in_ram(rings_info, sizeof(info)) || wifi_bp_read(regions, rings_info + 4 * i, &info[i], deadline)) {
            wlog("mode 13: rings_info %#x unreadable; host side not started\n", rings_info);
            return;
        }
    }
    if (!wifi_in_ram(info[0], 80) || !wifi_in_ram(info[1], 8) || !wifi_in_ram(info[2], 8) ||
        !wifi_in_ram(info[3], 12) || !wifi_in_ram(info[4], 12)) {
        wlog("mode 13: ring_info pointers outside RAM; host side not started\n");
        return;
    }
    if (wifi_host_memory()) return;
    wifi_d2h_count = wifi_d2h_ring = wifi_d2h_parsed = 0;
    wifi_events_held = wifi_ioctls_held = 0;
    wifi_rx_posted = 0;
    wifi_quick = wifi_quick_base = 0;   /* (the posts and mode 14's one ioctl are watched for their 2 s) */
    wifi_cpl_seq[0] = wifi_cpl_seq[1] = wifi_cpl_at[0] = wifi_cpl_at[1] = 0;
    wifi_cpl_torn[0] = wifi_cpl_torn[1] = wifi_cpl_odd = 0;
    CleanPoC_DcacheRegion((vm_offset_t)wifi_host, wifi_host_bytes);
    for (unsigned r = 0; r < 5; r++) {
        uint64_t pa = wifi_host_pa + wifi_rings[r].offset;
        uint32_t at = info[0] + 16 * r;
        if (wifi_tcm_set(regions, at + 4, wifi_rings[r].items | (uint32_t)wifi_rings[r].size << 16, deadline) ||
            wifi_tcm_set(regions, at + 8, (uint32_t)pa, deadline) ||
            wifi_tcm_set(regions, at + 12, (uint32_t)(pa >> 32), deadline)) goto stopped;
    }
    for (unsigned i = 0; i < 3; i++) {
        if ((i < 2 && (wifi_tcm_set(regions, info[1] + 4 * i, 0, deadline) ||
                       wifi_tcm_set(regions, info[2] + 4 * i, 0, deadline))) ||
            wifi_tcm_set(regions, info[3] + 4 * i, 0, deadline) ||
            wifi_tcm_set(regions, info[4] + 4 * i, 0, deadline)) goto stopped;
    }
    scratch = wifi_host_pa + WIFI_HOST_SCRATCH;
    if (wifi_tcm_set(regions, shared + 56, (uint32_t)scratch, deadline) ||
        wifi_tcm_set(regions, shared + 60, (uint32_t)(scratch >> 32), deadline) ||
        wifi_tcm_set(regions, shared + 52, 8, deadline) ||
        ((!wifi_brcmfmac || wifi_hostcap) && wifi_tcm_set(regions, shared + 84, host_cap, deadline))) goto stopped;
    if (wifi_brcmfmac && !wifi_hostcap)
        wlog("mode 13: five common rings at pa %#llx, indices zero, scratch at %#llx (8 bytes), host_cap left as "
            "the firmware has it (Linux brcmfmac's way, mode 24): written and read back\n",
            (unsigned long long)wifi_host_pa, (unsigned long long)scratch);
    else
        wlog("mode 13: five common rings at pa %#llx, indices zero, scratch at %#llx (8 bytes), host_cap %#x: "
            "written and read back\n", (unsigned long long)wifi_host_pa, (unsigned long long)scratch, host_cap);
    if (wifi_master_set(regions, 4, deadline)) {
        /* Half on (the root port only) would fail every later guard: off now. */
        int off = wifi_master_set(regions, 0, deadline);
        wlog("mode 13: bus mastering did not come on; nothing rung; off again %s\n", off ? "NOT confirmed" : "verified");
        return;
    }
    wlog("mode 13: bus mastering on: root port, then endpoint\n");
    if (wifi_bp_write(regions, WIFI_PCIE_CORE + WIFI_H2D_DB1, 0x12345678u, deadline)) {
        wlog("mode 13: hostready doorbell write failed\n");
        return;
    }
    wlog("mode 13: hostready doorbell DB1 rung\n");
    delay_for_interval(200, NSEC_PER_MSEC);
    clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
    if (wifi_host_view(regions, info, d2h_mb, &last, deadline)) {
        wlog("mode 13: state after hostready unreadable\n");
        return;
    }
    wifi_log_view("after hostready", 6, &last);
    wifi_log_console(regions, console, deadline, console_index);
    /* dhd_prot_rxbufpost_ctrl: msg_type, if_id 0, flags 0 (no H2D phase),
     * epoch from seqnum H2D_EPOCH_INIT_VAL (254) modulo 253, a request id,
     * the buffer length and its address. */
    for (unsigned i = 0; i < 6; i++) {
        uint8_t *item = wifi_host + wifi_rings[0].offset + wifi_rings[0].size * i;
        uint64_t pa = wifi_host_pa + (i < 2 ? WIFI_HOST_IOCTL + 0x2000u * i : wifi_event_off + 0x800u * (i - 2));
        item[0] = i < 2 ? 0x0b : 0x0d;  /* MSG_TYPE_IOCTLRESP_BUF_POST, MSG_TYPE_EVENT_BUF_POST */
        item[3] = (uint8_t)((254 + i) % 253);
        wifi_put(item + 4, 1 + i, 4);
        wifi_put(item + 8, i < 2 ? 0x2000u : 0x800u, 2);
        wifi_put(item + 16, (uint32_t)pa, 4);
        wifi_put(item + 20, (uint32_t)(pa >> 32), 4);
    }
    CleanPoC_DcacheRegion((vm_offset_t)wifi_host + wifi_rings[0].offset, 6u * wifi_rings[0].size);
    if (wifi_tcm_set(regions, info[1], 6, deadline) ||
        wifi_bp_write(regions, WIFI_PCIE_CORE + WIFI_H2D_DB0, 0xff000006u, deadline)) {
        wlog("mode 13: control submission write index or DB0 failed\n");
        return;
    }
    wifi_ioctls_held = 0x6u;            /* request ids 1 and 2 */
    wifi_events_held = 0x78u;           /* 3 to 6 */
    wlog("mode 13: 2 ioctl-response and 4 event buffers posted, control submission write index 6, DB0 %#x\n",
        0xff000006u);
    if (wifi_host_poll(regions, info, d2h_mb, 6, "posts", &last)) return;
    /* Rounds 100-103 posted the receive buffers here in mode 24; boot 103
     * showed the length matters, not the moment, and DHD asks rxbufpost_sz
     * first (dhd_sync_with_dongle). They are posted after that now. */
    wifi_rx_early = 0;
    if (mode >= 14 && wifi_host_ioctl(regions, info, d2h_mb, &last)) return;
    if (mode >= 15 && wifi_host_hello(regions, mode, info, d2h_mb, &last)) return;
    wifi_log_host_writes(&last, mode < 15);
    clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
    wifi_log_console(regions, console, deadline, console_index);
    return;
stopped:
    wlog("mode 13: host side stopped before bus mastering; nothing rung\n");
}

static int
wifi_firmware_boot(struct wifi_region *regions, uint32_t mode)
{
    const uint32_t top = WIFI_RAM_END - 4, varsize = wifi_nvram_bytes, varaddr = top - varsize;
    const uint32_t token = (~(varsize / 4) << 16) | ((varsize / 4) & 0xffffu);
    const uint32_t seed_meta = varaddr - 8, seed_addr = seed_meta - 128;
    const uint32_t vector = wifi_firmware_word(0);
    uint8_t seed[128], meta[8], token_bytes[4];
    uint32_t before = 0, got = 0, shared = 0, words[8] = { 0 }, console_index = 0;
    unsigned polls = 0, released = 0;
    uint64_t deadline;
    clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
    wlog("firmware boot begin: NVRAM %u bytes at %#x, token %#x at %#x, seed at %#x; %s\n",
        varsize, varaddr, token, top, seed_addr,
        mode >= 13 ? "IRQs stay off; DMA/BME only for mode 13's rings" : "DMA/BME/IRQs stay off");
    for (unsigned i = 0; i < 4; i++) token_bytes[i] = (uint8_t)(token >> (8 * i));
    for (unsigned i = 0; i < 4; i++) {
        meta[i] = (uint8_t)(0xfeedc0deu >> (8 * i));
        meta[4 + i] = (uint8_t)(128u >> (8 * i));
    }
    read_frandom(seed, sizeof(seed));
    if (!wifi_firmware_halted(regions, deadline) ||
        wifi_bp_block(regions, varaddr, wifi_nvram, varsize, deadline) ||
        wifi_bp_block(regions, top, token_bytes, 4, deadline) ||
        wifi_bp_block(regions, seed_meta, meta, 8, deadline) ||
        wifi_bp_block(regions, seed_addr, seed, sizeof(seed), deadline)) {
        wlog("firmware boot stopped: NVRAM/token/seed not written; R4 stays halted\n");
        return 0;
    }
    /* dhdpcie_bus_download_state: the image's first word goes to backplane
     * address 0; all ones there means a secured vector needing a signature. */
    if (wifi_bp_read(regions, 0, &before, deadline) || before == UINT32_MAX ||
        wifi_bp_write(regions, 0, vector, deadline) ||
        wifi_bp_read(regions, 0, &got, deadline) || got != vector ||
        !wifi_firmware_halted(regions, deadline)) {
        wlog("firmware boot stopped: reset vector before=%#x got=%#x want=%#x; R4 stays halted\n", before, got, vector);
        return 0;
    }
    if (wifi_brisk) {
        wlog("NVRAM, token, seed and reset vector written and read back (address 0 held %#x); the R4 runs now, "
            "%u ms after the kernel started\n", before, wifi_ms());
    } else {
        wlog("NVRAM, token, seed and reset vector written and read back (address 0 held %#x); "
            "pausing 6 s so these lines reach the disk before the R4 runs\n", before);
        delay_for_interval(6000, NSEC_PER_MSEC);
    }
    clock_interval_to_deadline(5000, NSEC_PER_MSEC, &deadline);
    if (wifi_r4_reset(regions, 0, deadline)) {
        wlog("R4 release failed; halting it again\n");
        goto halt;
    }
    released = 1;
    wlog("R4 released: firmware running; waiting up to 2 s for its shared area\n");
    /* dhdpcie_readshared: the last RAM word changes from the token to the
     * address of pciedev_shared_t. */
    for (; polls < 100; polls++) {
        if (wifi_bp_read(regions, top, &shared, deadline)) {
            wlog("shared poll lost the link/BAR guard after %u polls\n", polls);
            goto halt;
        }
        if (shared != 0 && shared != token) break;
        delay_for_interval(20, NSEC_PER_MSEC);
    }
    if (shared == 0 || shared == token || shared == UINT32_MAX || shared < WIFI_RAM_BASE || shared > top - 32) {
        wlog("shared area not published: last word=%#x after %u polls\n", shared, polls);
        goto halt;
    }
    /* Let the firmware finish its start-up messages, then read only. */
    for (unsigned i = 0; i < 5; i++) delay_for_interval(200, NSEC_PER_MSEC);
    for (unsigned i = 0; i < 8; i++) {
        if (wifi_bp_read(regions, shared + 4 * i, &words[i], deadline)) {
            wlog("shared area read failed at word %u\n", i);
            goto halt;
        }
    }
    wlog("shared at %#x after %u polls: flags=%#x version=%u trap=%#x assert_exp=%#x assert_file=%#x "
        "assert_line=%u console=%#x msgtrace=%#x fwid=%#x\n", shared, polls, words[0], words[0] & 0xffu,
        words[1], words[2], words[3], words[4], words[5], words[6], words[7]);
    wifi_log_console(regions, words[5], deadline, &console_index);
    if (words[0] & 0x200u) {
        wifi_log_string(regions, "assert file", words[3], deadline);
        wifi_log_string(regions, "assert expression", words[2], deadline);
    }
    if ((words[0] & 0x400u) && words[1] >= WIFI_RAM_BASE && words[1] <= top - 80) {
        uint32_t trap[20];
        for (unsigned i = 0; i < 20; i++)
            if (wifi_bp_read(regions, words[1] + 4 * i, &trap[i], deadline)) goto halt;
        wlog("firmware trap: type=%#x epc=%#x cpsr=%#x spsr=%#x\n", trap[0], trap[1], trap[2], trap[3]);
        for (unsigned i = 0; i < 16; i += 4)
            wlog("firmware trap: r%u=%#x r%u=%#x r%u=%#x r%u=%#x\n", i, trap[4 + i], i + 1, trap[5 + i],
                i + 2, trap[6 + i], i + 3, trap[7 + i]);
    }
    if (mode >= 12) {
        /* S10 port, mode 12: the host-side layout, then 2 s more of the
         * firmware on its own and what it printed meanwhile. */
        clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
        wifi_log_rings(regions, shared, deadline);
        for (unsigned i = 0; i < (wifi_brisk ? 0u : 10u); i++) delay_for_interval(200, NSEC_PER_MSEC);
        clock_interval_to_deadline(2000, NSEC_PER_MSEC, &deadline);
        uint32_t flags = 0;
        if (!wifi_bp_read(regions, shared, &flags, deadline))
            wlog("%s: shared flags %#x%s%s\n", wifi_brisk ? "after the layout" : "after 2 s more", flags,
                (flags & 0x400u) ? " TRAP" : "", (flags & 0x200u) ? " ASSERT" : "");
        wifi_log_console(regions, words[5], deadline, &console_index);
    }
    if (mode >= 13) wifi_host_start(regions, mode, shared, words[5], &console_index);
halt:
    /* dhdpcie_bus_download_state(enter): halt the ARM and remove reset. */
    clock_interval_to_deadline(100, NSEC_PER_MSEC, &deadline);
    int halted = !wifi_r4_reset(regions, 0x20, deadline) && wifi_firmware_halted(regions, deadline);
    if (wifi_master) {
        /* S10 port, mode 13: the R4 first, so nothing new is queued, then
         * bus mastering off; the power-off follows either way. */
        clock_interval_to_deadline(100, NSEC_PER_MSEC, &deadline);
        if (wifi_master_set(regions, 0, deadline)) {
            wlog("mode 13: bus mastering could NOT be confirmed off; power-off follows\n");
            wifi_master = 0;
            halted = 0;
        } else {
            wlog("mode 13: bus mastering off again (endpoint, then root port); host memory kept, never reused\n");
        }
    }
    if (!halted) {
        wlog("firmware boot end: R4 was %s and could NOT be halted again; power-off follows\n",
            released ? "released" : "not released");
        return -1;
    }
    wlog("firmware boot end: R4 %s, halted again; power-off follows\n",
        released ? "ran" : "never ran");
    return 0;
}

static int
wifi_chipcommon_probe(struct wifi_region *regions, uint32_t mode)
{
    const struct wifi_region *dbi = &regions[8], *cfg = &regions[9], *bar = &regions[10];
    static const struct { unsigned off; uint32_t value; } descriptor[] = {
        { 0x90c, 0x14400000 }, { 0x910, 0 }, { 0x914, 0x14400fff },
        { 0x918, 0x14400000 }, { 0x91c, 0 }, { 0x904, 0 },
    };
    static const unsigned offsets[] = { 0, 4, 0xfc };
    uint32_t words[3] = { 0 }, low = 0, high = 0, window = 0, command = 0;
    int atu_owned = 0, ep_changed = 0, cleanup_failed = 0, cfg_selected = 0;
    unsigned erom_words = 0, target_signature = 0;
    uint32_t r4_cap = 0;
    unsigned r4_halted = 0;
    unsigned measured_tcm = 0;
    const char *stage = "initial-state";
    uint64_t deadline;
    clock_interval_to_deadline(100, NSEC_PER_MSEC, &deadline);
    if (!wifi_cfg_ready(regions, deadline)) {
        wlog("chipcommon probe skipped: configuration prerequisites\n");
        return 0;
    }
    /* Cached recovery resources establish BAR0 as a 64 KiB 64-bit aperture at
     * 0x14400000. Do not size-probe BARs or touch BAR2's dongle RAM aperture. */
    static const unsigned config_offsets[] = { 0x04, 0x10, 0x14, 0x80 };
    uint32_t saved[4];
    for (unsigned i = 0; i < sizeof(config_offsets) / sizeof(config_offsets[0]); i++) {
        if (!wifi_cfg_ready(regions, deadline)) {
            wlog("chipcommon probe skipped before config +%#x: prerequisites\n", config_offsets[i]);
            return 0;
        }
        saved[i] = wifi_read(cfg, 0x2000 + config_offsets[i]);
    }
    command = saved[0]; low = saved[1]; high = saved[2]; window = saved[3];
    if (command == UINT32_MAX || (command & 7u) || high != 0 ||
        (low != 4 && low != 0x14400004) || window == UINT32_MAX) {
        wlog("chipcommon probe skipped: command=%#x BAR0=%#x:%#x window=%#x\n",
            command, high, low, window);
        return 0;
    }
    wlog("chipcommon probe begin: BAR0 first 4 KiB only; no chip writes, RAM, DMA or firmware\n");
    if (wifi_bits(dbi, 0x900, UINT32_MAX, 0)) goto out;
    uint32_t control = wifi_read(dbi, 0x908);
    if (control != 0) {
        wlog("chipcommon probe skipped: outbound ATU0 control=%#x is not inactive zero\n", control);
        goto out;
    }
    atu_owned = 1;
    stage = "bar0-route";
    for (unsigned i = 0; i < sizeof(descriptor) / sizeof(descriptor[0]); i++) {
        wifi_write(dbi, descriptor[i].off, descriptor[i].value);
        if (wifi_read(dbi, descriptor[i].off) != descriptor[i].value) goto out;
    }
    if (wifi_atu_enable(dbi, 0) ||
        wifi_bits(dbi, 0x900, UINT32_MAX, 1)) goto out;
    stage = "bar0-config";
    ep_changed = 1;
    if (wifi_cfg_write_checked(regions, 0x14, 0, deadline) ||
        wifi_cfg_write_checked(regions, 0x10, 0x14400004, deadline) ||
        wifi_cfg_write_checked(regions, 0x80, 0x18000000, deadline) ||
        wifi_ep_memory_command(regions, 2, deadline)) goto out;
    stage = "chipcommon-reads";
    for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
        if (!wifi_bar_ready(regions, 0x18000000, deadline)) goto out;
        words[i] = wifi_read(bar, offsets[i]);
        wlog("chipcommon +%#x raw=%#x\n", offsets[i], words[i]);
        if (words[i] == UINT32_MAX || (i == 0 && (words[i] & 0xffffu) != 0x4375)) goto out;
    }
    wlog("chipcommon identity verified: chip=%#x revision=%u package=%u interconnect=%u; EROM=%#x not followed\n",
        words[0] & 0xffffu, (words[0] >> 16) & 15u, (words[0] >> 20) & 15u,
        words[0] >> 28, words[2]);
    if (mode >= 7) {
        stage = "erom-prerequisites";
        if (words[0] != 0x10054375 || words[2] != 0x18111000) {
            wlog("EROM capture skipped: chip identity/pointer differs from measured baseline\n");
            goto out;
        }
        stage = "erom-window";
        if (wifi_ep_memory_command(regions, 0, deadline) ||
            wifi_cfg_write_checked(regions, 0x80, 0x18111000, deadline) ||
            wifi_ep_memory_command(regions, 2, deadline)) goto out;
        stage = "erom-capture";
        if (wifi_erom_capture(regions, &erom_words, &target_signature)) goto out;
        if (mode >= 8) {
            stage = "core-prerequisites";
            if (erom_words != 133 || target_signature != 0xff) {
                wlog("core snapshot skipped: measured EROM witnesses/count differ words=%u signature=%#x\n",
                    erom_words, target_signature);
                goto out;
            }
            stage = "core-snapshot";
            if (wifi_core_snapshot(regions, &r4_cap, &r4_halted)) goto out;
            if (mode >= 9) {
                stage = "tcm-prerequisites";
                if (!r4_halted || r4_cap != 0x351585) {
                    wlog("TCM inventory skipped: measured halted-R4/capability prerequisites absent cap=%#x halted=%u\n",
                        r4_cap, r4_halted);
                    goto out;
                }
                stage = "tcm-inventory";
                if (wifi_tcm_inventory(regions, &cleanup_failed, &measured_tcm)) goto out;
                if (mode >= 10) {
                    stage = "firmware-prerequisites";
                    if (!measured_tcm || !wifi_firmware || (mode >= 11 && !wifi_nvram)) {
                        wlog("firmware download skipped: measured TCM/input prerequisites absent\n");
                        goto out;
                    }
                    stage = "firmware-download";
                    if (wifi_firmware_download(regions)) goto out;
                    if (mode >= 11) {
                        stage = "firmware-boot";
                        if (wifi_firmware_boot(regions, mode)) {
                            cleanup_failed = -1;
                            goto out;
                        }
                    }
                }
            }
        }
    }
    stage = "complete";
out:
    /* Disable memory decoding before restoring BARs. PCI status W1C bits are
     * written as zero; bus mastering was never enabled, or (mode 13) is off
     * again since the R4 was halted. If the link is lost,
     * do not issue more config requests; caller still asserts PERST/power off. */
    cfg_selected = !wifi_restore_bits(dbi, 0x900, UINT32_MAX, 1);
    if (!cfg_selected) cleanup_failed = -1;
    if (ep_changed) {
        int disabled = 0;
        for (unsigned attempt = 0; cfg_selected && attempt < 3; attempt++) {
            if (!wifi_ep_memory_command(regions, 0, UINT64_MAX)) {
                disabled = 1; break;
            }
            delay_for_interval(1, NSEC_PER_MSEC);
        }
        if (!disabled) cleanup_failed = -1;
        else {
            cleanup_failed |= wifi_cfg_restore(regions, 0x80, window);
            cleanup_failed |= wifi_cfg_restore(regions, 0x14, high);
            cleanup_failed |= wifi_cfg_restore(regions, 0x10, low);
        }
    }
    if (atu_owned) {
        if (wifi_restore_bits(dbi, 0x900, UINT32_MAX, 0)) cleanup_failed = -1;
        else cleanup_failed |= wifi_restore_bits(dbi, 0x908, UINT32_MAX, 0);
    }
    cleanup_failed |= wifi_restore_bits(dbi, 0x900, UINT32_MAX, 1);
    wlog("chipcommon probe end: stage=%s cleanup=%s; BAR0 decoding and owned ATU0 disable requested\n",
        stage, cleanup_failed ? "FAILED" : "verified");
    return cleanup_failed;
}

/* Samsung uses outbound viewport 1 for CFG0, bus 1/device 0/function 0.
 * The live DT's 0x14ffe000/0x2000 config resource is split into two 4 KiB
 * CFG0/CFG1 halves. Map a 16 KiB aligned envelope but read only four words
 * in CFG0. Never map a BAR, program a memory/inbound region or write the EP. */
static int
wifi_endpoint_identity(struct wifi_region *regions, uint32_t mode)
{
    const struct wifi_region *elbi = &regions[4], *dbi = &regions[8], *cfg = &regions[9];
    static const unsigned offsets[] = { 0x00, 0x04, 0x08, 0x2c };
    static const struct { unsigned off; uint32_t value; } descriptor[] = {
        { 0x90c, 0x14ffe000 }, { 0x910, 0 }, { 0x914, 0x14ffefff },
        { 0x918, 0x01000000 }, { 0x91c, 0 }, { 0x904, 4 },
    };
    uint32_t words[4] = { 0 }, viewport = wifi_read(dbi, 0x900);
    uint32_t buses = wifi_read(dbi, 0x18);
    uint32_t header = wifi_read(dbi, 0x0c), initial_command = wifi_read(dbi, 0x04);
    int viewport_changed = 0, buses_changed = 0, atu_owned = 0, cleanup_failed = 0;
    const char *stage = "initial-state";
    if (viewport == UINT32_MAX || buses == UINT32_MAX || header == UINT32_MAX ||
        ((header >> 16) & 0x7fu) != 1 || initial_command == UINT32_MAX ||
        (initial_command & 0x147u) != 2) {
        wlog("endpoint probe skipped: invalid viewport/bus/header/root-command state\n");
        return 0;
    }
    wlog("endpoint probe begin: CFG0 01:00.0, four read-only words; root BME stays off\n");
    viewport_changed = 1;
    if (wifi_bits(dbi, 0x900, UINT32_MAX, 1)) goto out;
    uint32_t control = wifi_read(dbi, 0x908);
    if (control == UINT32_MAX || control != 0) {
        wlog("endpoint probe skipped: outbound ATU1 control=%#x is not inactive zero\n", control);
        goto out;
    }
    atu_owned = 1;
    buses_changed = 1;
    stage = "cfg0-programming";
    if (wifi_bits(dbi, 0x18, 0xffffff, 0x010100)) goto out;
    /* Own all descriptor bits while disabled. Like Samsung, write full words;
     * an old address/limit of all ones is data, not a failed RMW prerequisite.
     * Every requested new word is non-all-ones and must read back exactly. */
    for (unsigned i = 0; i < sizeof(descriptor) / sizeof(descriptor[0]); i++) {
        wifi_write(dbi, descriptor[i].off, descriptor[i].value);
        uint32_t checked = wifi_read(dbi, descriptor[i].off);
        if (checked != descriptor[i].value) {
            wlog("endpoint ATU1 mismatch off=%#x got=%#x want=%#x\n",
                descriptor[i].off, checked, descriptor[i].value);
            goto out;
        }
    }
    /* DesignWare enable readback: one write and at most five 9 ms waits. */
    if (wifi_atu_enable(dbi, 1)) goto out;
    /* Conservative fixed readiness interval; no retry of endpoint requests. */
    delay_for_interval(100, NSEC_PER_MSEC);
    uint64_t deadline;
    clock_interval_to_deadline(100, NSEC_PER_MSEC, &deadline);
    stage = "identity-reads";
    for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
        uint32_t link = wifi_read(elbi, 0x74), status = wifi_read(dbi, 0x80);
        uint32_t command = wifi_read(dbi, 0x04), atu = wifi_read(dbi, 0x908);
        if (mach_absolute_time() >= deadline || link == UINT32_MAX ||
            (link & 31u) < 0x0d || (link & 31u) > 0x14 || status == UINT32_MAX ||
            ((status >> 16) & 15u) != 1 || ((status >> 20) & 63u) != 1 ||
            command == UINT32_MAX || (command & 0x147u) != 2 || atu != 0x80000000) {
            wlog("endpoint probe stopped before +%#x: link/root/ATU/deadline guard\n", offsets[i]);
            goto out;
        }
        words[i] = wifi_read(cfg, 0x2000 + offsets[i]);
        wlog("endpoint CFG0 +%#x raw=%#x\n", offsets[i], words[i]);
        if (words[i] == UINT32_MAX || (i == 0 && words[i] != 0x447514e4) ||
            (i == 1 && (words[i] & 7u)) || (i == 3 && words[i] != 0x437514e4)) {
            wlog("endpoint probe stopped: unexpected identity/command at +%#x\n", offsets[i]);
            goto out;
        }
    }
    wlog("endpoint identity verified: 14e4:4475 subsystem 14e4:4375 PCI revision=%u class=%#x; no BAR/DMA/firmware\n",
        words[2] & 255u, words[2] >> 8);
    stage = "complete";
    if (mode >= 6) cleanup_failed |= wifi_chipcommon_probe(regions, mode);
out:
    /* Leave our outbound descriptor disabled, retaining its programming bytes.
     * Restore root bus numbers and viewport selection before PHY shutdown. */
    if (atu_owned) {
        if (wifi_restore_bits(dbi, 0x900, UINT32_MAX, 1)) cleanup_failed = -1;
        else cleanup_failed |= wifi_restore_bits(dbi, 0x908, UINT32_MAX, 0);
    }
    if (buses_changed) cleanup_failed |= wifi_restore_bits(dbi, 0x18, 0xffffff, buses);
    if (viewport_changed) cleanup_failed |= wifi_restore_bits(dbi, 0x900, UINT32_MAX, viewport);
    wlog("endpoint probe end: stage=%s cleanup=%s; owned CFG0 disable requested; no firmware/networking\n",
        stage, cleanup_failed ? "FAILED" : "verified");
    return cleanup_failed;
}

static void
wifi_gen1_probe(struct wifi_region *regions, uint32_t mode)
{
    const struct wifi_region *gpio = &regions[2], *elbi = &regions[4];
    const struct wifi_region *phy = &regions[5], *pcs = &regions[6];
    const struct wifi_region *sysreg = &regions[7], *dbi = &regions[8];
    struct { unsigned off; uint32_t mask, value; } saved[] = {
        { 0x18, 2, 0 }, { 0xf4, 0x11, 0 }, { 0x1b8, 3, 0 }, { 0x2c8, 0xfff, 0 },
    };
    uint32_t clock_mux, clock_pull, hs, lane, idle;
    uint32_t ro_before = 0, link = 0, status = 0;
    int ro_changed = 0, dbi_ready = 0, trained = 0, cleanup_failed = 0;
    unsigned polls = 0;
    const char *stage = "pins-and-power";
    /* Accept the inactive controller/reset state verified in epoch 51. */
    if (wifi_read(elbi, 0x2c) != 0 || (wifi_read(elbi, 0x74) & 31u) != 0 ||
        wifi_read(elbi, 0x1d0) != 1 || wifi_read(elbi, 0x288) != 1 ||
        wifi_read(elbi, 0x28c) != 1 || wifi_read(elbi, 0x290) != 1) {
        wlog("Gen1 probe skipped: controller differs from verified idle baseline\n");
        return;
    }
    clock_mux = wifi_read(gpio, 0x20); clock_pull = wifi_read(gpio, 0x28);
    if (clock_mux == UINT32_MAX || clock_pull == UINT32_MAX || (clock_mux & 15u) != 0) {
        wlog("Gen1 probe skipped: CLKREQ pad differs from verified idle baseline\n");
        return;
    }
    hs = wifi_read(sysreg, 0x1044); lane = wifi_read(sysreg, 0x1050);
    idle = wifi_read(pcs, 0xec);
    if (hs == UINT32_MAX || lane == UINT32_MAX || idle == UINT32_MAX) {
        wlog("Gen1 probe skipped: controller/shared state differs from verified idle baseline\n");
        return;
    }
    for (unsigned i = 0; i < sizeof(saved) / sizeof(saved[0]); i++) {
        saved[i].value = wifi_read(elbi, saved[i].off);
        if (saved[i].value == UINT32_MAX) {
            wlog("Gen1 probe skipped: invalid ELBI control word\n");
            return;
        }
    }
    wlog("Gen1 probe begin: channel 0, 26 MHz PHY profile, x1; one 500 ms attempt\n");
    /* Keep all PCIe interrupt sources masked. There is no IRQ handler or DMA
     * client in this experiment. Do not restore an old interrupt-enable mask. */
    if (wifi_bits(elbi, 0x0c, UINT32_MAX, 0) || wifi_bits(elbi, 0x10, UINT32_MAX, 0) ||
        wifi_bits(elbi, 0x14, UINT32_MAX, 0) ||
        wifi_bits(gpio, 0x28, 15u, 3u) || wifi_bits(gpio, 0x20, 15u, 2u) ||
        wifi_bits(pcs, 0x100, 1u << 6, 0) || wifi_bits(pcs, 0x104, 1u << 7, 0))
        goto out;
    wifi_write(phy, 0x80, 0xc0); wifi_write(phy, 0x15c, 0x7e);
    if (wifi_bits(pcs, 0xec, 8u, 8u)) goto out; /* Ignore RX electrical idle for DBI access. */
    wifi_write(elbi, 0x1d0, 0); delay(20);
    if (wifi_bits(elbi, 0x1d0, 1, 1) || wifi_bits(gpio, 0x24, 4, 4)) goto out;
    delay_for_interval(20, NSEC_PER_MSEC);
    stage = "phy-calibration";
    if (wifi_bits(elbi, 0xf4, 0x11, 0x11) || wifi_bits(elbi, 0x1b8, 3, 2) ||
        wifi_bits(elbi, 0x2c8, 0xfff, 0) || wifi_bits(sysreg, 0x1044, 2, 2) ||
        wifi_phy_sysreg_profile(sysreg) ||
        wifi_bits(sysreg, 0x1050, 0x1000, 0x1000) || wifi_reset_pulse(elbi, 0x288, 10))
        goto out;
    for (unsigned i = 0; i < sizeof(b2l_wifi_cmn); i++) wifi_write(phy, i * 4, b2l_wifi_cmn[i]);
    for (unsigned i = 0; i < sizeof(b2l_wifi_trsv); i++) wifi_write(phy, 0xc0 + i * 4, b2l_wifi_trsv[i]);
    wifi_write(pcs, 0xf8, 0x70); wifi_write(pcs, 0x100, 0x87); wifi_write(pcs, 0x104, 0x50);
    if (wifi_bits(pcs, 0x0c, 0x12, 0x10) || wifi_reset_pulse(elbi, 0x290, 10) ||
        wifi_reset_pulse(elbi, 0x28c, 100)) goto out;
    uint32_t cdr = wifi_read(pcs, 0xd0);
    if (cdr == UINT32_MAX) { wlog("Gen1 CDR initial read invalid\n"); goto out; }
    wifi_write(pcs, 0xd0, cdr | 0xc0); delay(20);
    cdr = wifi_read(pcs, 0xd0);
    if (cdr == UINT32_MAX) { wlog("Gen1 CDR pulse read invalid\n"); goto out; }
    wifi_write(pcs, 0xd0, (cdr & ~0xc0u) | 0x80); wifi_write(pcs, 0xd0, cdr & ~0xc0u);
    if (wifi_bits(elbi, 0x18, 2, 0)) goto out; /* Enable bus-number handling; no ATU. */
    stage = "root-dbi";
    uint32_t root_id = wifi_read(dbi, 0);
    ro_before = wifi_read(dbi, 0x8bc);
    /* Samsung programs the root vendor/device IDs during full PCI bus setup;
     * zero can be an uninitialized root identity, not an absent endpoint. */
    if (root_id == UINT32_MAX || ro_before == UINT32_MAX) {
        wlog("Gen1 probe stopped: invalid root DBI identity/control\n");
        goto out;
    }
    wlog("Gen1 root DBI ID=%#x; endpoint remains unconfigured\n", root_id);
    dbi_ready = 1;
    stage = "root-policy";
    /* Root command: memory decoding only, never bus mastering. Status W1C
     * fields are written as zero. No endpoint configuration window is mapped. */
    if (wifi_control16(dbi, 0x04, 0x147, 2) || wifi_control16(dbi, 0x44, 0x103, 0)) goto out;
    ro_changed = 1;
    if (wifi_bits(dbi, 0x8bc, 1, 1) || wifi_bits(dbi, 0x710, 0x3f0000, 0x10000) ||
        wifi_bits(dbi, 0x80c, 0x1f00, 0x100) ||
        wifi_bits(dbi, 0x7c, 0x383ff, 0x38012) || wifi_bits(dbi, 0xb40, UINT32_MAX, 26) ||
        wifi_control16(dbi, 0xa0, 15, 1) || wifi_control16(dbi, 0x80, 3, 0) ||
        wifi_restore_bits(dbi, 0x8bc, 1, ro_before)) goto out;
    ro_changed = 0;
    uint32_t width = wifi_read(dbi, 0x80c), control = wifi_read(dbi, 0x80);
    if (width == UINT32_MAX || control == UINT32_MAX) goto out;
    wifi_write(dbi, 0x80c, width | (1u << 17));
    wifi_write(dbi, 0x80, (control & 0xffffu) | 0x20u);
    if (wifi_bits(elbi, 0x0c, UINT32_MAX, 0) || wifi_bits(elbi, 0x10, UINT32_MAX, 0) ||
        wifi_bits(elbi, 0x14, UINT32_MAX, 0) || wifi_bits(pcs, 0xec, 8, 0) ||
        wifi_bits(elbi, 0x2c, 1, 1)) goto out;
    stage = "link-training";
    uint64_t deadline;
    clock_interval_to_deadline(500, NSEC_PER_MSEC, &deadline);
    for (unsigned tick = 0; tick < 500 && mach_absolute_time() < deadline; tick++) {
        link = wifi_read(elbi, 0x74);
        polls++;
        if (link == UINT32_MAX) break;
        unsigned state = link & 31u;
        if (state >= 0x0d && state <= 0x14) {
            /* Like the vendor DBI accessor, avoid RX-idle clock gating while
             * sampling config, including a link that drops during the read. */
            if (wifi_bits(pcs, 0xec, 8, 8)) goto out;
            status = wifi_read(dbi, 0x80);
            if (wifi_bits(pcs, 0xec, 8, 0) || status == UINT32_MAX) goto out;
            unsigned speed = (status >> 16) & 15u, lanes = (status >> 20) & 63u;
            if (speed == 1 && lanes == 1) { trained = 1; break; }
            if (speed > 1 || lanes > 1) break;
        }
        delay_for_interval(1, NSEC_PER_MSEC);
    }
    wlog("Gen1 link %s: ELBI=%#x speed=%u lanes=%u; endpoint/DMA/firmware untouched\n",
        trained ? "up" : "not established", link, (status >> 16) & 15u, (status >> 20) & 63u);
    if (trained && mode >= 5) {
        if (wifi_bits(pcs, 0xec, 8, 8)) {
            wlog("endpoint probe skipped: DBI access prerequisite failed\n");
            goto out;
        }
        cleanup_failed |= wifi_endpoint_identity(regions, mode);
    }
out:
    if (!trained) wlog("Gen1 probe stopped: stage=%s polls=%u last_ELBI=%#x\n", stage, polls, link);
    /* Assert endpoint reset, stop training and force the vendor PHY power-down
     * state before the caller re-isolates and removes WLAN power. Internal
     * PHY/DBI programming is retained, not claimed to match S-Boot bytewise. */
    cleanup_failed |= wifi_restore_bits(gpio, 0x24, 4, 0);
    cleanup_failed |= wifi_restore_bits(elbi, 0x2c, 1, 0);
    cleanup_failed |= wifi_restore_bits(elbi, 0x0c, UINT32_MAX, 0);
    cleanup_failed |= wifi_restore_bits(elbi, 0x10, UINT32_MAX, 0);
    cleanup_failed |= wifi_restore_bits(elbi, 0x14, UINT32_MAX, 0);
    if (dbi_ready) {
        if (wifi_restore_bits(pcs, 0xec, 8, 8)) cleanup_failed = -1;
        else {
            int master_failed = -1;
            for (unsigned attempt = 0; attempt < 3; attempt++) {
                if (!wifi_control16(dbi, 0x04, 0x147, 2)) { master_failed = 0; break; }
                delay_for_interval(1, NSEC_PER_MSEC);
            }
            cleanup_failed |= master_failed;
            if (ro_changed) cleanup_failed |= wifi_restore_bits(dbi, 0x8bc, 1, ro_before);
        }
    }
    cleanup_failed |= wifi_restore_bits(phy, 0x15c, 0xff, 0xfe);
    cleanup_failed |= wifi_restore_bits(phy, 0x80, 0xff, 0xc1);
    cleanup_failed |= wifi_restore_bits(pcs, 0x100, 0x40, 0x40);
    cleanup_failed |= wifi_restore_bits(pcs, 0x104, 0x80, 0x80);
    cleanup_failed |= wifi_restore_bits(pcs, 0xec, 8, idle);
    cleanup_failed |= wifi_restore_bits(sysreg, 0x1044, 2, hs);
    cleanup_failed |= wifi_restore_bits(sysreg, 0x1050, 0x10fe, lane);
    cleanup_failed |= wifi_restore_bits(gpio, 0x20, 15, clock_mux);
    cleanup_failed |= wifi_restore_bits(gpio, 0x28, 15, clock_pull);
    for (unsigned i = 0; i < sizeof(saved) / sizeof(saved[0]); i++)
        cleanup_failed |= wifi_restore_bits(elbi, saved[i].off, saved[i].mask, saved[i].value);
    wlog("Gen1 quiesce %s; PHY power-down requested, PCIe IRQs stay masked\n",
        cleanup_failed ? "FAILED" : "verified");
}

static int
wifi_controller_snapshot(const struct wifi_region *elbi)
{
    static const unsigned offsets[] = { 0x02c, 0x074, 0x1d0, 0x288, 0x28c, 0x290 };
    wlog("ELBI snapshot begin: PERST held low, PHY bypass verified; read only\n");
    for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
        uint32_t value = wifi_read(elbi, offsets[i]);
        wlog("ELBI +%#x raw=%#x\n", offsets[i], value);
        if (value == UINT32_MAX) {
            wlog("ELBI snapshot failed: all-ones register; stopping controller reads\n");
            return -1;
        }
    }
    wlog("ELBI snapshot complete; no controller writes, link training or endpoint access\n");
    return 0;
}

static void
wifi_power_probe(struct wifi_region *regions, uint32_t mode)
{
    const uint32_t wlan_function = 15u << 20, wlan_level = 1u << 5;
    const uint32_t reset_function = 15u << 8, reset_level = 1u << 2;
    uint32_t phy = wifi_read(&regions[0], 0x71c);
    uint32_t wc = wifi_read(&regions[1], 0x80), wd = wifi_read(&regions[1], 0x84);
    uint32_t rc = wifi_read(&regions[2], 0x20), rd = wifi_read(&regions[2], 0x24);
    /* This first active trial accepts only the idle state measured in epoch 48.
     * Do not interrupt an already-owned pin, powered PHY or active endpoint. */
    if (phy == UINT32_MAX || wc == UINT32_MAX || wd == UINT32_MAX ||
        rc == UINT32_MAX || rd == UINT32_MAX || (phy & 1u) ||
        (wc & wlan_function) || (wd & wlan_level) ||
        (rc & reset_function) || (rd & reset_level)) {
        wlog("power probe skipped: shared state differs from verified idle baseline\n");
        return;
    }
    /* Exact observed clock words; this probe changes no clock setting. These
     * checks do not authorize accessing ELBI/DBI or training the link. */
    for (unsigned off = 0x2030; off <= 0x2044; off += 4) {
        if (wifi_read(&regions[3], off) != 0x200000) {
            wlog("power probe skipped: gate +%#x differs from baseline\n", off);
            return;
        }
    }
    for (unsigned off = 0x3034; off <= 0x3044; off += 4) {
        if (wifi_read(&regions[3], off) != 0x3f0002) {
            wlog("power probe skipped: QCH +%#x differs from baseline\n", off);
            return;
        }
    }
    wlog("power probe begin: hold PERST low; temporary WLAN power and PHY bypass\n");
    /* Program low latches before selecting output. Modes 2/3 hold reset; mode
     * 4..6 temporarily release/reassert it inside the separate link probe. */
    int failed = wifi_bits(&regions[2], 0x24, reset_level, 0) ||
        wifi_bits(&regions[2], 0x20, reset_function, 1u << 8) ||
        wifi_bits(&regions[1], 0x84, wlan_level, 0) ||
        wifi_bits(&regions[1], 0x80, wlan_function, 1u << 20) ||
        wifi_bits(&regions[1], 0x84, wlan_level, wlan_level);
    if (!failed) {
        delay_for_interval(200, NSEC_PER_MSEC); /* Samsung WIFI_TURNON_DELAY */
        failed = wifi_bits(&regions[0], 0x71c, 1u, 1u);
        if (!failed) {
            delay_for_interval(1, NSEC_PER_MSEC);
            failed = (wifi_read(&regions[2], 0x24) & reset_level) != 0 ||
                (wifi_read(&regions[1], 0x84) & wlan_level) == 0;
        }
    }
    wlog("power probe readback %s\n", failed ? "failed" : "passed");
    if (!failed && mode >= 3 && !wifi_controller_snapshot(&regions[4]) && mode >= 4)
        wifi_gen1_probe(regions, mode);
    /* Re-isolate before powering down. Restore data while pads are still
     * outputs, then restore mux fields. Attempt every restoration on failure. */
    int restore_failed = 0;
    restore_failed |= wifi_restore_bits(&regions[0], 0x71c, 1u, phy);
    restore_failed |= wifi_restore_bits(&regions[1], 0x84, wlan_level, wd);
    restore_failed |= wifi_restore_bits(&regions[2], 0x24, reset_level, rd);
    restore_failed |= wifi_restore_bits(&regions[1], 0x80, wlan_function, wc);
    restore_failed |= wifi_restore_bits(&regions[2], 0x20, reset_function, rc);
    wlog("power probe restore %s; no firmware or networking\n", restore_failed ? "FAILED" : "verified");
}

static void
wifi_diag_run(uint32_t mode)
{
    struct wifi_region regions[] = {
        { 0x15860000, 0, 0x4000 }, /* PMU: PCIe0 PHY isolation */
        { 0x10430000, 0, 0x4000 }, /* PERIC0 GPIO: GPG0-5 WLAN_REG_ON */
        { 0x13c40000, 0, 0x4000 }, /* FSYS1 GPIO: GPF2-0 CLKREQ, GPF2-2 PERST */
        { 0x13c00000, 0, 0x4000 }, /* CMU_FSYS1, shared with booted UFS */
        { 0x13ed0000, 0, 0x4000 }, /* PCIe0 ELBI, modes 3/4/5 */
        { 0x13ef0000, 0, 0x4000 }, /* PCIe0 PHY, modes 4/5 */
        { 0x13ee0000, 0, 0x4000 }, /* PCIe0 PCS */
        { 0x13c10000, 0, 0x4000 }, /* SYSREG_FSYS1, PCIe0 fields only */
        { 0x13f00000, 0, 0x4000 }, /* PCIe0 root DBI */
        { 0x14ffc000, 0, 0x4000 }, /* Modes 5/6: only CFG0 +0x2000 */
        { 0x14400000, 0, 0x4000 }, /* Mode 6: BAR0 first-page chipcommon reads */
    };
    static const unsigned gates[] = { 0x2030, 0x2034, 0x2038, 0x203c, 0x2040, 0x2044 };
    static const unsigned qch[] = { 0x3034, 0x3038, 0x303c, 0x3040, 0x3044 };
    unsigned count = 4;

    if (mode == 3) count = 5;
    if (mode == 4) count = 9;
    if (mode == 5) count = 10;
    if (mode >= 6) count = sizeof(regions) / sizeof(regions[0]);
    /* Map every shared block before reading any of them. Release all mappings
     * even when an allocation fails. Mode 3 also maps ELBI, but cannot read it
     * until the verified power/reset/isolation sequence has completed. */
    for (unsigned i = 0; i < count; i++) {
        regions[i].mapped = ml_io_map_unmappable(regions[i].physical,
            regions[i].size, VM_WIMG_IO);
        if (!regions[i].mapped) {
            wlog("shared-block map failed at %#lx; no registers sampled\n",
                (unsigned long)regions[i].physical);
            goto out;
        }
    }
    wlog("shared-block snapshot begin; no PCIe controller access\n");
    uint32_t phy = wifi_read(&regions[0], 0x71c);
    uint32_t wlan_con = wifi_read(&regions[1], 0x80);
    uint32_t wlan_dat = wifi_read(&regions[1], 0x84);
    uint32_t pcie_con = wifi_read(&regions[2], 0x20);
    uint32_t pcie_dat = wifi_read(&regions[2], 0x24);
    wlog("PMU PHY_CONTROL=%#x; GPG0 CON=%#x DAT=%#x; GPF2 CON=%#x DAT=%#x\n",
        phy, wlan_con, wlan_dat, pcie_con, pcie_dat);
    if (phy == UINT32_MAX || wlan_con == UINT32_MAX || wlan_dat == UINT32_MAX ||
        pcie_con == UINT32_MAX || pcie_dat == UINT32_MAX) {
        wlog("invalid all-ones shared register; pin state undecoded\n");
        goto out;
    }
    wlog("PHY isolation_bypass=%u; WLAN_REG_ON function=%u level=%u; "
        "PERST function=%u level=%u; CLKREQ function=%u level=%u\n",
        phy & 1u, (wlan_con >> 20) & 15u, (wlan_dat >> 5) & 1u,
        (pcie_con >> 8) & 15u, (pcie_dat >> 2) & 1u,
        pcie_con & 15u, pcie_dat & 1u);
    for (unsigned i = 0; i < sizeof(gates) / sizeof(gates[0]); i++) {
        uint32_t value = wifi_read(&regions[3], gates[i]);
        wlog("CMU gate +%#x raw=%#x\n", gates[i], value);
    }
    for (unsigned i = 0; i < sizeof(qch) / sizeof(qch[0]); i++) {
        uint32_t value = wifi_read(&regions[3], qch[i]);
        wlog("CMU QCH +%#x raw=%#x\n", qch[i], value);
    }
    wlog("snapshot complete; PCI identity, firmware and Wi-Fi remain unprobed\n");
    if (mode >= 2) wifi_power_probe(regions, mode);
out:
    for (unsigned i = count; i > 0; i--) {
        if (regions[i - 1].mapped)
            ml_io_unmap(regions[i - 1].mapped, regions[i - 1].size);
    }
}

/* S10 port, modes 11 and 12: the same sequence later, in its own kernel thread. */
static uint32_t wifi_deferred_mode;
/* Round 113: 1 from the firmware download on (the chip writes into memory over PCIe); B2LBluetooth.cpp waits for it. The
 * memory's clock no longer depends on it (round 147, iokit/Kernel/arm/B2LMali.cpp, displayMemory). */
volatile int b2l_wifi_dma_live;
/* Round 103: b2l_wifi_defer=S moves the deferred run (30 to 3600 s; the
 * user asked for 60, a minute after start). Without it: WIFI_DEFER_S. */
static uint32_t wifi_defer_s = WIFI_DEFER_S;

static void
wifi_deferred(void *argument, wait_result_t result)
{
    (void)argument;
    (void)result;
    delay_for_interval(wifi_defer_s, NSEC_PER_SEC);
    b2l_wifi_dma_live = 1;
    wlog("mode %u: deferred run begins, %u ms after the kernel started\n", wifi_deferred_mode, wifi_ms());
    wifi_diag_run(wifi_deferred_mode);
    wlog("mode %u: deferred run finished\n", wifi_deferred_mode);
}

void
b2l_wifi_diag_start(void)
{
    uint32_t mode = 0;
    if (!PE_parse_boot_argn("b2l_wifi_defer", &wifi_defer_s, sizeof(wifi_defer_s)) || wifi_defer_s < 30 ||
        wifi_defer_s > 3600)
        wifi_defer_s = WIFI_DEFER_S;
    if (!PE_parse_boot_argn("b2l_wifi_band", &wifi_band_pref, sizeof(wifi_band_pref)) ||
        (wifi_band_pref != 2 && wifi_band_pref != 5))
        wifi_band_pref = 0;
    wifi_hostcap = 1;
    PE_parse_boot_argn("b2l_wifi_hostcap", &wifi_hostcap, sizeof(wifi_hostcap));
    /* Round 135: see wifi_home. Anything but 1 is "not asked for". */
    if (!PE_parse_boot_argn("b2l_wifi_home", &wifi_home, sizeof(wifi_home)) || wifi_home != 1) wifi_home = 0;
    if (!PE_parse_boot_argn("b2l_wifi_slow", &wifi_slow, sizeof(wifi_slow)) || wifi_slow != 1) wifi_slow = 0;
    if (PE_parse_boot_argn("b2l_wifi_dark_ms", &wifi_dark_ms, sizeof(wifi_dark_ms)) && wifi_dark_ms > 200) wifi_dark_ms = 200;
    if (!PE_parse_boot_argn("b2l_wifi_signal", &wifi_signal_on, sizeof(wifi_signal_on)) || wifi_signal_on != 0) wifi_signal_on = 1;
    if (!PE_parse_boot_argn("b2l_wifi_skip", &wifi_skip_on, sizeof(wifi_skip_on))) wifi_skip_on = 1;
    if (!PE_parse_boot_argn("b2l_wifi_arp", &wifi_arp_on, sizeof(wifi_arp_on))) wifi_arp_on = 1;
    if (!PE_parse_boot_argn("b2l_wifi_manners", &wifi_manners_on, sizeof(wifi_manners_on))) wifi_manners_on = 1;
    if (!PE_parse_boot_argn("b2l_wifi_doze", &wifi_doze_on, sizeof(wifi_doze_on)) || wifi_doze_on > 2) wifi_doze_on = 2;
    if (!PE_parse_boot_argn("b2l_wifi_light", &wifi_light, sizeof(wifi_light)) || wifi_light != 0) wifi_light = 1;
    if (!PE_parse_boot_argn("b2l_wifi_diag", &mode, sizeof(mode)) || mode < 1 || mode > 26) {
        wlog("diagnostic disabled; no MMIO access\n");
        return;
    }
    wifi_brisk = mode >= 26 && !wifi_slow;
    if (mode >= 10 && wifi_firmware_input(mode)) {
        wlog("firmware input absent/invalid; no MMIO access\n");
        return;
    }
    if (mode >= 26) {
        /*
         * Boot 111: iOS joined (4-way right, the link up for 193 s, 277 frames in) but sent nothing, no DHCP: configd
         * makes network services once, when the registry is first quiet (its namer opened IONetworkStack at 20 s), for
         * the interfaces there then; en0 came at about 90 s, with the radio, and got none (preferences.plist without a
         * set or a service; NetworkInterfaces.plist with en0 as IEEE80211). So en0 is made here, before launchd, with
         * its link down; until the radio is up, the station side is absent (wifid's scans: EBUSY, tried again).
         */
        uint8_t spa[6];
        if (!wifi_chosen_mac(spa))
            wlog("mode 26: no station address in /chosen; en0 waits for the radio\n");
        else if (b2l_net_attach_wireless(spa))
            wlog("mode 26: en0 could not be made before launchd; it is made with the radio\n");
        else
            wlog("mode 26: en0 made before launchd (link down), so that configd gives it a network service\n");
    }
    if (mode >= 11) {
        thread_t thread;
        wifi_deferred_mode = mode;
        if (kernel_thread_start(wifi_deferred, NULL, &thread) != KERN_SUCCESS) {
            wlog("mode %u: thread start failed; no MMIO access\n", mode);
            return;
        }
        thread_set_thread_name(thread, "b2l wifi");
        thread_deallocate(thread);
        wlog("mode %u: firmware download and boot deferred %u s%s\n", mode, wifi_defer_s,
            wifi_defer_s >= WIFI_DEFER_S ? ", after the Metal test window" : " (b2l_wifi_defer)");
        return;
    }
    wifi_diag_run(mode);
}
