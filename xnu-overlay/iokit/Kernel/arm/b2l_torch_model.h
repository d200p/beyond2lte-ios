/* SPDX-License-Identifier: BSD-2-Clause
 * The S10's flashlight: the rear LED on the flash block of the S2MPB02 (the
 * camera PMIC, 0x59 on hsi2c@10920000, USI10 of PERIC1), switched by two pins
 * of the SoC. The pure parts of B2LTorch.cpp, tested on the host
 * (tests/test_torch_model.py).
 *
 * The same chip, bus, address and register map as Scion's Galaxy S9
 * (Scion-Project/scion-kernel, drivers/camera/exynos/hakios.s2mpb02_torch.c,
 * APSL 2.0: its facts and its staged, read-back way are followed here, the
 * code is ours). What differs on the S10 comes from the S10's own device tree
 * (device/s10-live.dtb) and the S10's Samsung kernel (exynos9820, GPL-2.0,
 * read for facts and not copied):
 *   - torch1-gpio gpg2-4 of PERIC0's GPIO (0x10430000, gpg2 at +0xC0), as on
 *     the S9; flash1-gpio gpg3-6 of PERIC1's GPIO (0x10830000, gpg3 at +0xC0),
 *     pin 5 on the S9 (pinctrl-exynos-arm64.c, exynos9820_pin_banks5/6);
 *   - no iris LED (CONFIG_LEDS_IRIS_IRLED_SUPPORT off in beyond1lte's
 *     defconfig): FLED_CTRL2[3:0] = 4 only, where the S9 writes 0x38 whole;
 *   - the bus's clocks in CMU_PERIC1 (0x10800000, cmucal-sfr.c): USI10_USI
 *     PCLK +0x20EC, IPCLK +0x20E8, RSTNSYNC +0x2078, Q-channel +0x3060, the
 *     divider +0x1828, MUX_CLKCMU_PERIC1_USI10_USI_USER +0x260; the mode word
 *     usi_10 at 0x10821038 (SYSREG_PERIC1).
 * Android's flashlight is 60 mA (code 3, 20 mA a step); the S10's torch table
 * tops at code 12, Samsung's five user steps at 10 (200 mA).
 */
#ifndef B2L_TORCH_MODEL_H
#define B2L_TORCH_MODEL_H

#include <stdbool.h>
#include <stdint.h>

#define B2L_TORCH_CHIP          0x59
#define B2L_TORCH_REG_ID        0x00
#define B2L_TORCH_FLED_CTRL1    0x12
#define B2L_TORCH_FLED_CTRL2    0x13
#define B2L_TORCH_FLED_CUR1     0x14
#define B2L_TORCH_FLED_TIME1    0x15

#define B2L_TORCH_CODE_DEFAULT  3u      /* 60 mA: Android's flashlight */
#define B2L_TORCH_CODE_CAP      10u     /* 200 mA: Samsung's brightest user step on the S10 */
#define B2L_TORCH_TIMEOUT       0x0Fu   /* the S10's torch-sec1 timeout */
#define B2L_TORCH_HOT_CENTI_C   4500    /* off above 45 C of battery */
#define B2L_TORCH_WATCH_MS      20000u  /* while it is lit: as often as the battery's temperature is read */

/* The SoC's side (see above). */
#define B2L_TORCH_HSI2C_PA      0x10920000ull
#define B2L_TORCH_CMU_PERIC0_PA 0x10400000ull
#define B2L_TORCH_CMU_PERIC1_PA 0x10800000ull
#define B2L_TORCH_SYSREG1_PA    0x10821000ull   /* the page of the USI mode words */
#define B2L_TORCH_USI10_OFF     0x038           /* usi_10: 0x10821038 */
#define B2L_TORCH_USI_I2C       0x4u
#define B2L_TORCH_GPIO0_PA      0x10430000ull   /* PERIC0's GPIO */
#define B2L_TORCH_GPIO1_PA      0x10830000ull   /* PERIC1's GPIO */
#define B2L_TORCH_GPG2          0x0C0           /* in PERIC0's: torch1 is pin 4 */
#define B2L_TORCH_GPG3          0x0C0           /* in PERIC1's: flash1 is pin 6 */
#define B2L_TORCH_GPP6          0x040           /* in PERIC1's: the bus, SCL pin 0, SDA pin 1 */
#define B2L_TORCH_PIN           4u
#define B2L_TORCH_FLASH_PIN     6u
#define B2L_TORCH_OSC_HZ        26000000u

/* CMU_PERIC1 */
#define B2L_TORCH_MUX_USI10     0x0260          /* PLL_CON0: [4] MUX_SEL (0: OSCCLK), [7] BUSY */
#define B2L_TORCH_DIV_USI10     0x1828          /* [3:0] ratio, [16] BUSY */
#define B2L_TORCH_GATE_GPIO1    0x2030
#define B2L_TORCH_GATE_SYSREG1  0x2094
#define B2L_TORCH_GATE_RSTN10   0x2078
#define B2L_TORCH_GATE_IPCLK10  0x20E8
#define B2L_TORCH_GATE_PCLK10   0x20EC
#define B2L_TORCH_QCH_GPIO1     0x3010
#define B2L_TORCH_QCH_SYSREG1   0x3034
#define B2L_TORCH_QCH_USI10     0x3060
/* CMU_PERIC0 */
#define B2L_TORCH_GATE_GPIO0    0x2018
#define B2L_TORCH_QCH_GPIO0     0x3008

/* The only PMIC registers ever written: the flash block's four. */
static inline bool
b2l_torch_writable(uint8_t reg)
{
    return reg >= B2L_TORCH_FLED_CTRL1 && reg <= B2L_TORCH_FLED_TIME1;
}

struct b2l_torch_regs {
    uint8_t ctrl1, ctrl2, cur1, time1;
};

/* Android's s2mpb02_led_setup() for the S10's torch channel: the low-voltage
 * mode off (CTRL1[3]), the LED on and off from the pins (CTRL1[7:6] = 0), the
 * torch's current and timer (the low nibbles of CUR1 and TIME1), CTRL2[3:0] 4.
 * The flash channel (the high nibbles) is left as it is. */
static inline struct b2l_torch_regs
b2l_torch_setup(struct b2l_torch_regs now, uint8_t code)
{
    struct b2l_torch_regs r = now;
    r.ctrl1 = (uint8_t)(now.ctrl1 & ~0xC8u);
    r.cur1 = (uint8_t)((now.cur1 & 0xF0u) | (code & 0x0Fu));
    r.time1 = (uint8_t)((now.time1 & 0xF0u) | B2L_TORCH_TIMEOUT);
    r.ctrl2 = (uint8_t)((now.ctrl2 & 0xF0u) | 0x04u);
    return r;
}

/* A level of 0 to 1000 (iOS's 0 to 1) as a torch current code: rounded up,
 * at least 1 when lit, never above code_max (itself never above the cap). */
static inline uint8_t
b2l_torch_code(uint32_t permille, uint32_t code_max)
{
    if (code_max == 0 || code_max > B2L_TORCH_CODE_CAP) code_max = code_max == 0 ? B2L_TORCH_CODE_DEFAULT : B2L_TORCH_CODE_CAP;
    if (permille == 0) return 0;
    if (permille > 1000) permille = 1000;
    uint32_t code = (code_max * permille + 999u) / 1000u;
    return (uint8_t)(code < 1 ? 1 : code > code_max ? code_max : code);
}

static inline uint32_t
b2l_torch_milliamps(uint8_t code)
{
    return 20u * code;
}

/* A clock gate forced on: MANUAL (bit 20) and CG_VAL (bit 21). */
static inline uint32_t
b2l_torch_gate_on(uint32_t v)
{
    return v | (1u << 20) | (1u << 21);
}

static inline bool
b2l_torch_gate_is_on(uint32_t v)
{
    /* manual and on, or automatic (bit 28): either way the block is clocked when used */
    return ((v & (1u << 20)) && (v & (1u << 21))) || (v & (1u << 28));
}

/* A Q-channel enabled with its clock requested (bits 0 and 1). */
static inline uint32_t
b2l_torch_qch_on(uint32_t v)
{
    return v | 3u;
}

/* The controller's input clock: OSCCLK through the divider when the mux takes
 * it (MUX_SEL 0); 0 (unknown) when the mux takes CMU_TOP's branch. */
static inline uint32_t
b2l_torch_ipclk(uint32_t mux, uint32_t div)
{
    if (mux & (1u << 4)) return 0;
    return B2L_TORCH_OSC_HZ / ((div & 0xFu) + 1u);
}

/* A pin as an output at a level: DAT first, then CON's nibble 1. */
static inline uint32_t
b2l_torch_dat(uint32_t dat, unsigned pin, bool high)
{
    return high ? dat | (1u << pin) : dat & ~(1u << pin);
}

static inline uint32_t
b2l_torch_con_output(uint32_t con, unsigned pin)
{
    return (con & ~(0xFu << (4 * pin))) | (1u << (4 * pin));
}

/* The bus pins gpp6-0/1 as function 2 (I2C), no pull. */
static inline bool
b2l_torch_bus_pins_ok(uint32_t con)
{
    return (con & 0xFFu) == 0x22u;
}

static inline uint32_t
b2l_torch_bus_pins(uint32_t con)
{
    return (con & ~0xFFu) | 0x22u;
}

#endif
