/* SPDX-License-Identifier: BSD-2-Clause */
#include "DeviceTree.h"
#include "b2l_secondary.h"
#include "b2l_cpu_topology.h"
struct writer { unsigned char *buf; b2l_size size, pos; int error; };
struct node { b2l_size offset; b2l_u32 properties, children; };
static void bytes(struct writer *w, const void *data, b2l_size length)
{
    b2l_size i;
    const unsigned char *p = data;
    if (w->error || length > w->size - w->pos) { w->error = 1; return; }
    for (i = 0; i < length; ++i) w->buf[w->pos++] = p ? p[i] : 0;
}
static void u32(struct writer *w, b2l_u32 value) { bytes(w, &value, sizeof(value)); }
static b2l_size string_size(const char *s)
{
    b2l_size n = 0;
    while (s[n]) ++n;
    return n + 1;
}
static void prop(struct writer *w, struct node *n, const char *name,
                 const void *data, b2l_u32 size)
{
    b2l_size length = string_size(name);
    if (length > 32) { w->error = 1; return; }
    bytes(w, name, length); bytes(w, 0, 32 - length);
    u32(w, size); bytes(w, data, size); bytes(w, 0, (4 - (size & 3)) & 3);
    ++n->properties;
}
static void text_prop(struct writer *w, struct node *n, const char *key, const char *value)
{ prop(w, n, key, value, (b2l_u32)string_size(value)); }
static struct node begin(struct writer *w, struct node *parent, const char *name)
{
    struct node n = { w->pos, 0, 0 };
    if (parent) ++parent->children;
    u32(w, 0); u32(w, 0);
    text_prop(w, &n, "name", name);
    return n;
}
static void end(struct writer *w, const struct node *n)
{
    b2l_size saved = w->pos;
    if (w->error) return;
    w->pos = n->offset; u32(w, n->properties); u32(w, n->children); w->pos = saved;
}
int b2l_build_device_tree(void *buffer, b2l_size capacity,
                         const struct b2l_dt_config *c, b2l_size *used)
{
    struct writer w = { buffer, capacity, 0, 0 };
    struct node root, chosen, memory_map, manifest, product, buttons, defaults, memory, cpus, cpu, arm_io, gic, aliases;
    b2l_u32 two = 2, one = 1, zero = 0, cpu_reg;
    b2l_u64 ranges[] = { 0, 0x10000000ULL, 0x20000000ULL };
    b2l_u64 gic_regs[] = { 0x101000, 0x1000, 0x102000, 0x1000 };
    b2l_u64 mem_regs[2];
    unsigned cpu_id;
    static const char *const cpu_names[] = {"cpu0","cpu1","cpu2","cpu3","cpu4","cpu5","cpu6","cpu7"};
    static const char region[32] = "QL/A";
    if (!buffer || !c || !used || !c->counter_frequency || capacity < 8 ||
        (c->has_boot_ufs_lun && c->boot_ufs_lun > 7) ||
        (c->has_wifi_mac && !b2l_wifi_mac_valid(c->wifi_mac))) return -1;
    cpu_reg = (b2l_u32)(c->mpidr & 0x0000ffffULL);
    /* This isolated SMP target only supports the proven boot MPIDR 0. */
    if (cpu_reg != 0) return -1;
    if ((c->secondary_base || c->secondary_size) &&
        (!b2l_secondary_address(c->secondary_base) || c->secondary_size!=B2L_SECONDARY_BYTES))return -1;
    if(c->ram_count&&b2l_ram_validate(c->ram,c->ram_count,c->memory_base,c->memory_size))return -1;
    if((c->wifi_firmware_base||c->wifi_firmware_size)&&
       (!b2l_wifi_attachment_valid(c->wifi_firmware_size)||(c->wifi_firmware_base&4095)||
        c->wifi_firmware_base<c->memory_base||c->wifi_firmware_base-c->memory_base>c->memory_size||
        c->wifi_firmware_size>c->memory_size-(c->wifi_firmware_base-c->memory_base)))return -1;
    mem_regs[0] = c->memory_base; mem_regs[1] = c->memory_size;
    root = begin(&w, 0, "device-tree");
    /* hw.product/hw.machine feed MobileGestalt ProductType and DeviceClass.
     * Keep Samsung compatible for the actual B2L driver match. */
    text_prop(&w, &root, "model", "iPhone17,2");
    /* UIKit builds EventTimingProfiles/<hw.targettype>.<kind>.plist.
     * Select the D94 resources actually shipped in this source image. The
     * Samsung driver-compatible property and physical hardware stay separate. */
    text_prop(&w, &root, "target-type", "D94");
    text_prop(&w, &root, "compatible", "samsung,beyond2lte");
    /* Round 153: where the phone was sold, 32 bytes as Apple's own root has
     * it. MobileGestalt splits it at the bar for the region code; without it
     * twenty programs asked again at every question (boot 163, 700 lines).
     * arm-io's soc-generation, asked for as often, stays out on purpose: any
     * answer would be an Apple chip's, and turn on what this one lacks. */
    prop(&w, &root, "region-info", region, sizeof(region));
    prop(&w, &root, "#address-cells", &two, 4);
    prop(&w, &root, "#size-cells", &two, 4);
    chosen = begin(&w, &root, "chosen");
    prop(&w, &chosen, "random-seed", c->random_seed, sizeof(c->random_seed));
    if(c->has_wifi_mac)
        prop(&w, &chosen, "mac-address-wifi0", c->wifi_mac, B2L_WIFI_MAC_BYTES);
    /* Round 127: MobileGestalt says "bluetooth" only when it finds an address
     * that is not zero, and looks here first (read in 24B156). In boot 127 the
     * radio worked but Settings had no Bluetooth and Control Centre's button
     * was crossed out. The address is the made-up, locally administered one
     * B2LBluetooth.cpp writes into the radio (bt_addr), not the phone's. */
    static const unsigned char bluetooth_mac[6] = { 0x02, 0x42, 0x32, 0x4c, 0x10, 0x02 };
    prop(&w, &chosen, "mac-address-bluetooth0", bluetooth_mac, sizeof(bluetooth_mac));
    /* dram-base/size span every owned RAM range (sorted, validated above), not
     * just the primary arena: XNU's pmap maps a write-combined page as Normal
     * Non-cacheable only when is_dram_addr() (this span) holds, else as Device
     * GRE, which faults on unaligned access and DC ZVA and is slow to write.
     * The GPU's buffer objects are write-combined pages from any range. The
     * span's holes are no MMIO on this SoC (devices sit below 0x80000000). */
    b2l_u64 dram_base = c->memory_base, dram_size = c->memory_size;
    if (c->ram_count) {
        dram_base = c->ram[0].base;
        dram_size = c->ram[c->ram_count - 1].base + c->ram[c->ram_count - 1].size - dram_base;
    }
    prop(&w, &chosen, "dram-base", &dram_base, 8);
    prop(&w, &chosen, "dram-size", &dram_size, 8);
    if(c->ram_count)prop(&w,&chosen,"b2l,owned-ram-v1",c->ram,c->ram_count*sizeof(c->ram[0]));
    prop(&w, &chosen, "debug-enabled", &one, 4);
    text_prop(&w, &chosen, "crypto-hash-method", "sha2-384");
    b2l_u32 display_scale = 3;
    prop(&w, &chosen, "display-scale", &display_scale, 4);
    /* Development-board tuple consumed by mobileactivationd's native local
     * Hactivation path. No activation record or device identity is supplied.
     * Verified against the iOS 26.6.2 DeviceType initializer. */
    prop(&w, &chosen, "certificate-production-status", &zero, 4);
    prop(&w, &chosen, "effective-production-status-ap", &zero, 4);
    prop(&w, &chosen, "certificate-security-mode", &one, 4);
    prop(&w, &chosen, "effective-security-mode-sep", &one, 4);
    /* Exynos does not provide Apple's CTRR. XNU requires an explicit native
     * int policy value, including zero, to initialize ml_unsafe_kernel_text. */
    prop(&w, &chosen, "kernel-ctrr-to-be-enabled", &zero, sizeof(zero));
    if(c->has_boot_ufs_lun)
        prop(&w, &chosen, "b2l,boot-ufs-lun", &c->boot_ufs_lun, sizeof(c->boot_ufs_lun));
    if(c->native_cache_size){
        b2l_u64 cache_range[2]={c->native_cache_base,c->native_cache_size};
        prop(&w,&chosen,"b2l,native-cache",cache_range,sizeof(cache_range));
    }
    if(c->wifi_firmware_size){
        b2l_u64 firmware_range[2]={c->wifi_firmware_base,c->wifi_firmware_size};
        prop(&w,&chosen,"b2l,wifi-firmware",firmware_range,sizeof(firmware_range));
    }
    if(c->secondary_size){
        b2l_u64 range[2]={c->secondary_base,c->secondary_size};
        prop(&w,&chosen,"b2l,secondary-trampoline",range,sizeof(range));
    }
    if(c->touch_status[0]==1)prop(&w,&chosen,"b2l,touch-status",c->touch_status,sizeof(c->touch_status));
    text_prop(&w, &chosen, "firmware-version", "beyond2lte-ios EFI loader");
    text_prop(&w, &chosen, "stdout-path", "/framebuffer");
    /* XNU requires this container even without a TrustCache or AuxKC.
     * Omit range properties unless an actual corresponding payload exists. */
    memory_map = begin(&w, &chosen, "memory-map");
    end(&w, &memory_map);
    /* libimage4 opens this registry container independently of its properties.
     * No Apple manifest, signed chip identity or trust value is fabricated. */
    manifest = begin(&w, &chosen, "manifest-properties");
    end(&w, &manifest);
    end(&w, &chosen);
    /* The board has a product node even though it is not an Apple product. */
    product = begin(&w, &root, "product");
    text_prop(&w, &product, "product-name", "iPhone 16 Pro Max");
    text_prop(&w, &product, "model", "iPhone17,2");
    text_prop(&w, &product, "board-config", "beyond2lte");
    /* Native MobileGestalt reads artwork traits from /product, independently
     * of hw.machine. Product/idiom/subtype/scale follow the source d94ap
     * asset profile; the physical framebuffer geometry remains c->video.
     * Our BGRA CPU path is sRGB and has no Apple Metal device. Select only
     * the source profile's oldest artwork fallback, not APPLE9 assets.
     * Artwork tags do not register a GPU or advertise API availability. */
    b2l_u32 artwork_subtype = 2868, artwork_scale = 3;
    text_prop(&w, &product, "product-description", "iPhone 16 Pro Max");
    text_prop(&w, &product, "artwork-device-idiom", "phone");
    prop(&w, &product, "artwork-device-subtype", &artwork_subtype, sizeof(artwork_subtype));
    prop(&w, &product, "artwork-scale-factor", &artwork_scale, sizeof(artwork_scale));
    text_prop(&w, &product, "artwork-display-gamut", "sRGB");
    text_prop(&w, &product, "graphics-featureset-class", "GLES2,0");
    text_prop(&w, &product, "graphics-featureset-fallbacks", "GLES2,0");
    /* S10 port: MobileGestalt's DeviceCornerRadius, in points, is this
     * 8-byte CFData, numerator/denominator (u32 each); absent or under 1 it
     * falls back to a fixed 39 points (the iPhone X radius). Every window that
     * moves is cut with it: SpringBoard's switcher, the home gesture, opening
     * and closing an app and the cover sheet all ask UIKit's
     * traitCollection.displayCornerRadius, which is this number.
     * It said 38 until round 148, from a guess of 140 physical pixels: too
     * round, the user saw black between the moving window and the glass. A
     * public outline of the S10's screen (fastlane's frameit-frames, 1440x3040
     * at 1:1) has corners of about 110 pixels, and iOS's own continuous curve
     * comes nearest to them at 30 points (393 points across 1440 pixels, 852
     * down 3040): within 2 pixels from the tenth row on. UIKit's table of
     * known screens has no phone with 30 as it had none with 38, so the type
     * of screen it finds (none) does not change.
     * (Radius 1, boot 24, did not reduce draw kind 52: that kind is not the
     * display corner mask.) */
    b2l_u32 corner_radius[2] = { 30, 1 };
    prop(&w, &product, "display-corner-radius", corner_radius, sizeof(corner_radius));
    /* Round 151: where the front camera is, from the middle of the screen: up,
     * right, forward and the divisor (1000: the three are thousandths of a
     * millimetre), as MobileGestalt's FrontCameraOffsetFromDisplayCenter reads
     * it. Without it iOS takes 0, that is the middle of the screen, and the
     * Camera app put a film's timer there, which it keeps below the camera
     * (boot 161). The millimetres are iOS's own: it takes the screen for 1179 x
     * 2556 pixels of 427 to the inch, so what comes back as pixels is right.
     * The hole is 58 x 42.6 dp at the top right corner in Samsung's own words
     * (560 dpi: 203 x 149 pixels of 1440 x 3040); this is its middle. */
    b2l_u32 front_camera[5] = { 72300, 30120, 0, 1000, 0 };
    prop(&w, &product, "front-cam-offset-from-center", front_camera, sizeof(front_camera));
    /* Round 128: MobileGestalt's bluetooth-le is whether /product has this
     * property (read in 24B156), and bluetoothd asks for it before it takes
     * the low energy roles ("LE not supported"). Without it Bluetooth was in
     * Settings and found a phone, but Control Centre, which goes through
     * CoreBluetooth, showed it crossed out (boot 128). The BCM4375 has low
     * energy (Bluetooth 5.0); bluetooth-lea2, LE Audio, it has not. */
    prop(&w, &product, "bluetooth-le", &one, sizeof(one));
    /* Round 128, wireless CarPlay, the first step (docs/carplay-wireless.md):
     * what iOS asks MobileGestalt before it offers CarPlay at all, each the
     * presence of a property here, as in the iPhone17,2's own /product (boots
     * 127 and 128 have them among the lookups that found nothing):
     * car-integration, CarPlay itself (audiomxd asks at start);
     * iap2-protocol-supported, the accessory protocol the car speaks first,
     * over Bluetooth; assistant, Siri, which CarPlay will not start without;
     * display-mirroring, the screen sent to another display, the same path
     * CarPlay's screen takes and one that can be tried at home.
     * Not here: carplay-2 (the next generation), the Wi-Fi driver's
     * wlan.lowlatency (it has no such mode yet). */
    prop(&w, &product, "car-integration", &one, sizeof(one));
    prop(&w, &product, "iap2-protocol-supported", &one, sizeof(one));
    prop(&w, &product, "assistant", &one, sizeof(one));
    prop(&w, &product, "display-mirroring", &one, sizeof(one));
    /* (round 144: see /product/maps below) */
    prop(&w, &product, "ui-pip", &one, sizeof(one));
    prop(&w, &product, "ui-reachability", &one, sizeof(one));
    prop(&w, &product, "location-reminders", &one, sizeof(one));
    /* Round 148: the panel (S6E3HA9) is an OLED, and an iPhone17,2 says so
     * here; without it iOS took this one for an LCD. Read in 24B156, who asks
     * and what changes: QuartzCore, the panel's kind given to HDR and one bit
     * of its limits (its frame rates ask first whether this is a phone);
     * CoreBrightness, the name of its power report; Photos, Safari's reader,
     * the icons and the battery's account, their darkest shades; SpringBoard,
     * the screen's edge that swells beside a button being pressed (its place:
     * below). backboardd itself does not ask.
     * supports-burnin-mitigation stands beside it on the iPhone, for
     * MobileGestalt's SupportsBurninMitigation. No library of iOS asks that
     * one (its programs were not looked through): it promises nothing here. */
    prop(&w, &product, "oled-display", &one, sizeof(one));
    prop(&w, &product, "supports-burnin-mitigation", &one, sizeof(one));
    /* Round 171: the charge limit in Settings > Battery (MobileGestalt's
     * DeviceSupports80ChargeLimit). The kernel has who takes it from powerd and
     * a charger that keeps to it (iokit/Kernel/arm/b2l_smc.h, b2l_charge.h). */
    prop(&w, &product, "supports-lotx", &one, sizeof(one));
    /* Round 179: MobileGestalt's "gps" is whether this is there (22 questions in
     * vain in the logs). The phone has had a satellite receiver that iOS reads
     * since round 175 (docs/location.md), and installd refuses an app that
     * requires one. Nobody in locationd asks for it. */
    prop(&w, &product, "gps-capable", &one, sizeof(one));
    /* Round 177: MobileGestalt's DeviceSupportsDynamicIsland is whether this is
     * there; 144 is the iPhone17,2's own. Here the island stands around the
     * hole at the right (userspace/b2l-island.h), and iOS draws nothing of it
     * until there is something to show. */
    {
        b2l_u32 notch = 144;
        prop(&w, &product, "island-notch-location", &notch, sizeof(notch));
    }
    /* Round 177: dictation (docs/dictation.md). "dictation" is the switch in
     * Settings > General > Keyboard, "offline-dictation" MobileGestalt's
     * OfflineDictationCapability: without it assistantd sends every word to
     * Apple's servers, and corespeechd says that this device does no speech
     * recognition. iOS's recognizer has a way to run its networks on the
     * processor where there is no neural engine: there is none here, and no
     * "ane-type" says otherwise. Dictation itself stays off until the owner
     * turns it on; whether Apple's model for Italian runs, only the phone can
     * say. */
    prop(&w, &product, "dictation", &one, sizeof(one));
    prop(&w, &product, "offline-dictation", &one, sizeof(one));
    /* Round 152: where the buttons are, for the edge that swells beside them:
     * the picture's width and height, the button's distance from the picture's
     * top, its length, and how many of these units make a millimetre (here the
     * panel's pixels, 21.7). Without them SpringBoard takes 3/10 of the way down
     * for power and volume up, 4/10 for volume down. Measured with a ruler and
     * against the panel's own picture, from the phone's top edge, which is 3.9 mm
     * above the picture: volume 19 to 38 mm, one key for both, and power 27.5 to
     * 37.5; right to 2 mm. Volume down is 2 mm lower than its half of that key: so
     * the phone's owner, looking at it. The key below volume (46 to 56) is the iPhone's Action button since round 177
     * (iokit/Kernel/arm/hid/B2LHID.cpp, b2l_hid_key; that there is one: /buttons, below). */
    {
        b2l_u32 up[5] = { 1440, 3040, 327, 206, 22 }, down[5] = { 1440, 3040, 576, 206, 22 }, side[5] = { 1440, 3040, 512, 217, 22 },
            action[5] = { 1440, 3040, 914, 217, 22 };
        prop(&w, &product, "volume-up-button-location", up, sizeof(up));
        prop(&w, &product, "volume-down-button-location", down, sizeof(down));
        prop(&w, &product, "side-button-location", side, sizeof(side));
        prop(&w, &product, "ringer-button-location", action, sizeof(action));
    }
    /* Round 127: MobileGestalt's camera-flash is whether /product/camera has a
     * "flash" property at all; without it Control Centre offers no Flashlight.
     * (Same node as ios-b1lte's and Scion's hackios-xnu-kernel.) */
    {
        struct node camera = begin(&w, &product, "camera");
        prop(&w, &camera, "flash", &one, sizeof(one));
        /* Round 171: and auto-focus-camera, the same way (docs/two-kernels.md): apps that ask for it were not installed. */
        prop(&w, &camera, "auto-focus", &one, sizeof(one));
        end(&w, &camera);
    }
    /* Round 143: launchd leaves com.apple.lskdd alone when a node of this name
     * is anywhere in the tree (_LimitLoadFromDeviceTree in its job; no other
     * program of 24B156 asks for the name). The daemon hands out FairPlay's
     * keys with the secure enclave's help; here there is none, so it ends as
     * soon as it starts, and its job sets no pause between one start and the
     * next: 1527 in boot 146's 95 minutes, 126 s of launchd's time. This only
     * keeps it from being started: what needs those keys still has none. */
    {
        struct node no_lskdd = begin(&w, &product, "device-supports-gf2");
        end(&w, &no_lskdd);
    }
    /* Round 144: functions of iOS that are only software and the GPU, each
     * asked of MobileGestalt as the presence of a property (read in 24B156).
     * /product/maps: navigation, turn by turn directions; 3d-maps, the map
     * tilted with two fingers; 3d-imagery, Flyover. Position comes from the
     * Wi-Fi networks around (docs/location.md), so directions follow the phone
     * only as well as that does. adaptive-ui (round 176), as the iPhone this
     * says to be has it: without it MapKit overrides the blur of every panel
     * over a map, in CarPlay too ([MKSystemController overrideBlurStyle]).
     * ui-pip, a video in a small window over the rest; ui-reachability, the
     * screen pulled down for one hand; location-reminders, a reminder at a
     * place.
     * Not here, because the phone has not got it or nobody has tried what it
     * switches on: Face ID, NFC, the coprocessor's crash detection. */
    {
        struct node maps = begin(&w, &product, "maps");
        prop(&w, &maps, "navigation", &one, sizeof(one));
        prop(&w, &maps, "3d-maps", &one, sizeof(one));
        prop(&w, &maps, "3d-imagery", &one, sizeof(one));
        prop(&w, &maps, "adaptive-ui", &one, sizeof(one));
        end(&w, &maps);
    }
    end(&w, &product);
    /* Native MG HomeButtonType reads this four-byte CFData as a number.
     * Absent metadata defaults to mechanical Home (0). This device has none. */
    buttons = begin(&w, &root, "buttons");
    prop(&w, &buttons, "home-button-type", &two, sizeof(two));
    /* Round 177: MobileGestalt's RingerButtonCapability is whether this is there
     * at all, whatever it says: an Action button in place of the ring switch.
     * Settings has its page then, and Control Centre the silent mode. */
    prop(&w, &buttons, "function-button_ringeren", &one, sizeof(one));
    end(&w, &buttons);
    /* pmap requires /defaults; absent tuning/range properties retain its
     * built-in defaults instead of claiming nonexistent protected regions. */
    defaults = begin(&w, &root, "defaults");
    /* Native PM must not enter CPU_OFF/S2R before the board has a resume path.
     * Display blanking and ordinary interrupt-driven CPU idle remain separate. */
    prop(&w, &defaults, "sleep-disabled", &one, sizeof(one));
    /* keybagd changes an unlock code only on a device that says it has no effaceable storage, or that has it (docs/passcode.md);
     * there is none here. */
    prop(&w, &defaults, "no-effaceable-storage", &one, sizeof(one));
    end(&w, &defaults);
    memory = begin(&w, &root, "memory");
    text_prop(&w, &memory, "device_type", "memory");
    if(c->ram_count)prop(&w,&memory,"reg",c->ram,c->ram_count*sizeof(c->ram[0]));
    else prop(&w, &memory, "reg", mem_regs, sizeof(mem_regs));
    end(&w, &memory);
    cpus = begin(&w, &root, "cpus");
    prop(&w, &cpus, "#address-cells", &one, 4);
    prop(&w, &cpus, "#size-cells", &zero, 4);
    for (cpu_id = 0; cpu_id < 8; ++cpu_id) {
        cpu_reg = cpu_id < 6 ? cpu_id : 0x100 + cpu_id - 6;
        cpu = begin(&w, &cpus, cpu_names[cpu_id]);
        text_prop(&w, &cpu, "device_type", "cpu");
        text_prop(&w, &cpu, "compatible", "b2l,boot-cpu");
        text_prop(&w, &cpu, "state", cpu_id ? "stopped" : "running");
        prop(&w, &cpu, "reg", &cpu_reg, 4);
        prop(&w, &cpu, "cpu-id", &cpu_reg, 4);
        b2l_u32 cluster_id=b2l_cpu_cluster(cpu_id);
        b2l_u32 cluster_type=b2l_cpu_cluster_type(cpu_id);
        prop(&w, &cpu, "cluster-id", &cluster_id, 4);
        prop(&w, &cpu, "die-cluster-id", &cluster_id, 4);
        b2l_u32 logical_core=b2l_cpu_cluster_core(cpu_id);
        prop(&w, &cpu, "cluster-core-id", &logical_core, 4);
        prop(&w, &cpu, "cluster-type", &cluster_type, 4);
        prop(&w, &cpu, "timebase-frequency", &c->counter_frequency, 4);
        prop(&w, &cpu, "fixed-frequency", &c->counter_frequency, 4);
        end(&w, &cpu);
    }
    end(&w, &cpus);
    arm_io = begin(&w, &root, "arm-io");
    text_prop(&w, &arm_io, "device_type", "soc");
    text_prop(&w, &arm_io, "compatible", "samsung,exynos9820");
    prop(&w, &arm_io, "#address-cells", &two, 4);
    prop(&w, &arm_io, "#size-cells", &two, 4);
    prop(&w, &arm_io, "ranges", ranges, sizeof(ranges));
    gic = begin(&w, &arm_io, "gic");
    text_prop(&w, &gic, "compatible", "arm,gic-400");
    text_prop(&w, &gic, "interrupt-controller", "master");
    prop(&w, &gic, "reg", gic_regs, sizeof(gic_regs));
    end(&w, &gic);
    if (c->video.base) {
        struct node display = begin(&w, &arm_io, "disp0");
        text_prop(&w, &display, "compatible", "samsung,beyond2lte-display");
        /* Native IOMobileFramebuffer counts only display-subsystem DT children. */
        text_prop(&w, &display, "device_type", "display-subsystem");
        b2l_u64 display_regs[] = {c->video.base, c->video.row_bytes * c->video.height};
        prop(&w, &display, "reg", display_regs, sizeof(display_regs));
        end(&w, &display);
    }
    /* Round 127: iOS 27's MobileGestalt says still-camera, which the Camera
     * app's SBAppTags ask for before its icon is on the Home Screen, when
     * /arm-io/isp has camera-front or camera-rear. Nothing matches this node:
     * it has no compatible and no registers. (As ios-b1lte and Scion do.) */
    {
        struct node isp = begin(&w, &arm_io, "isp");
        prop(&w, &isp, "camera-front", &one, sizeof(one));
        prop(&w, &isp, "camera-rear", &one, sizeof(one));
        end(&w, &isp);
    }
    /* Round 171: MobileGestalt says "accelerometer" and "gyroscope" when a node
     * of that name is anywhere below /arm-io (24B156, 0x1afee73ec and 0x1afee590c).
     * Both sensors work (docs/sensors-bringup.md), but whoever asked was told
     * no: installd refuses an app that requires one. Nothing matches these. */
    {
        struct node accel = begin(&w, &arm_io, "accel");
        end(&w, &accel);
        struct node gyro = begin(&w, &arm_io, "gyro");
        end(&w, &gyro);
    }
    end(&w, &arm_io);
    if (c->video.base) {
        struct node fb = begin(&w, &root, "framebuffer");
        b2l_u64 fb_regs[] = { c->video.base, c->video.row_bytes * c->video.height };
        text_prop(&w, &fb, "device_type", "display");
        text_prop(&w, &fb, "compatible", "simple-framebuffer");
        prop(&w, &fb, "reg", fb_regs, sizeof(fb_regs));
        prop(&w, &fb, "width", &c->video.width, 8);
        prop(&w, &fb, "height", &c->video.height, 8);
        prop(&w, &fb, "stride", &c->video.row_bytes, 8);
        text_prop(&w, &fb, "format", "x8r8g8b8");
        end(&w, &fb);
    }
    {
        /* Round 111: the Wi-Fi radio's node, as a phone's device tree has
         * one: en0's IO80211Controller (AppleWLANDriver) goes under it and
         * MobileGestalt reads the radio's address from it. */
        struct node wlan = begin(&w, &root, "wlan");
        text_prop(&w, &wlan, "compatible", "samsung,brcm-wlan");
        if (c->has_wifi_mac)
            prop(&w, &wlan, "local-mac-address", c->wifi_mac, B2L_WIFI_MAC_BYTES);
        end(&w, &wlan);
    }
    aliases = begin(&w, &root, "aliases");
    text_prop(&w, &aliases, "display0", "/framebuffer");
    end(&w, &aliases); end(&w, &root);
    if (w.error) return -2;
    *used = w.pos;
    return 0;
}
