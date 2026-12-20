/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef B2L_WIFI_CHANSPEC_H
#define B2L_WIFI_CHANSPEC_H
/*
 * S10 port, Wi-Fi: a channel as the BCM4375's firmware writes it (a "chanspec", sixteen bits) and the channel a
 * station is told about a network: the primary one, where its beacons are.
 *
 * Round 131 (boot 131, the first try with a car). iOS was given the low byte of a scan result's chanspec as the
 * network's channel. For a network 20 MHz wide that is its channel; for a wider one it is the middle of the whole
 * width: 58 for a network on 52 to 64, which is what iOS's own log said of the network at home, and 155 for one on
 * 149 to 161. CarPlay's accessory names the car's network and its channel; CoreWiFi's auto-join then scans that
 * channel alone and keeps only the results that are on a channel it asked for. Every result was dropped (its log
 * said so 38 times in 30 s), no join was ever asked, and CarPlay gave up.
 *
 * The form (the firmware's "D11AC" one): bits 0 to 7 are the centre channel of the whole width, 8 to 10 say which
 * 20 MHz of the width is the primary, counted from the lowest, 11 to 13 the width (2: 20 MHz, 3: 40, 4: 80, 5: 160,
 * 6: 80+80, 0 and 1: 5 and 10 MHz), 14 and 15 the band (0: 2.4 GHz, 3: 5 GHz, 2: 6 GHz). Channel numbers are 5 MHz
 * apart, so one 20 MHz step is four of them.
 *
 * Header-only, nothing logged, no state. tests/test_wifi_chanspec.py.
 */

/* The width in MHz (5 to 160); 0 for a form that is not read here (80+80, whose low byte is not a channel). */
static inline unsigned
b2l_wifi_chanspec_width(unsigned chanspec)
{
    static const unsigned char width[8] = { 5, 10, 20, 40, 80, 160, 0, 0 };
    return width[(chanspec >> 11) & 7u];
}

/*
 * The primary channel. 0 when the chanspec does not say one: a width not read here, no channel at all, or a
 * primary that would lie outside the width.
 */
static inline unsigned
b2l_wifi_chanspec_primary(unsigned chanspec)
{
    const unsigned centre = chanspec & 0xffu, width = b2l_wifi_chanspec_width(chanspec), which = (chanspec >> 8) & 7u;
    if (centre == 0 || width == 0) return 0;
    if (width <= 20) return centre;                     /* one channel wide: the centre is the channel */
    const unsigned steps = width / 20, low = 2 * (steps - 1);   /* the lowest primary is `low` numbers under the centre */
    if (which >= steps || centre <= low) return 0;
    const unsigned primary = centre - low + 4 * which;
    return primary <= 255 ? primary : 0;                /* a channel number is a byte */
}

/*
 * The channel a scan result is on, as iOS is to be told. The chanspec says it; where it does not, the result's own
 * primary-channel byte does (wl_bss_info_t's ctl_ch, which the firmware fills for 802.11n and later networks, 0
 * otherwise); with neither, the low byte as before.
 */
static inline unsigned
b2l_wifi_result_channel(unsigned chanspec, unsigned ctl_ch)
{
    const unsigned primary = b2l_wifi_chanspec_primary(chanspec);
    return primary != 0 ? primary : ctl_ch != 0 ? ctl_ch : (chanspec & 0xffu);
}

/* A result whose two accounts of its primary channel differ (counted, for the log: it has not been seen). */
static inline int
b2l_wifi_result_channel_differs(unsigned chanspec, unsigned ctl_ch)
{
    const unsigned primary = b2l_wifi_chanspec_primary(chanspec);
    return primary != 0 && ctl_ch != 0 && primary != ctl_ch;
}

#endif /* B2L_WIFI_CHANSPEC_H */
