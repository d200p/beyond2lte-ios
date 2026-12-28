#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 171: an I2C bus whose data wire is held low (b2l_bus_free.h), with a chip that holds it for any number of clocks, one that holds
the clock for a while or for good, and neighbours' pins that must not move. Then the way out broken in each way that matters."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
SRC = r"""
#include <stdio.h>
#include <string.h>
#include "b2l_bus_free.h"
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); return 1; } } while (0)
static uint32_t con[2], dat[2];
static struct { unsigned holds, clock_us, clocks, stops, driven_high; bool clock, data, asked; unsigned at_clock, at_data; bool two; } m;
static const unsigned CLK = 4, DAT = 5;
/* the wires, from the pins and the chip */
static void look(void)
{
	uint32_t *const dcon = m.two ? &con[1] : &con[0], *const ddat = m.two ? &dat[1] : &dat[0];
	const unsigned cf = con[0] >> (m.at_clock * 4) & 0xf, df = *dcon >> (m.at_data * 4) & 0xf;
	if (cf == 1 && (dat[0] >> m.at_clock & 1) && m.asked) { m.driven_high++; }
	if (df == 1 && (*ddat >> m.at_data & 1) && m.asked) { m.driven_high++; }
	const bool clock = cf != 1 && m.clock_us == 0;
	if (clock && !m.clock) { m.clocks++; if (m.holds != 0) { m.holds--; } }
	const bool data = df != 1 && m.holds == 0;
	if (clock && m.clock && data && !m.data) { m.stops++; }
	m.clock = clock;
	m.data = data;
	if (cf != 1) { dat[0] = (dat[0] & ~(1u << m.at_clock)) | (uint32_t)clock << m.at_clock; }
	if (df != 1) { *ddat = (*ddat & ~(1u << m.at_data)) | (uint32_t)data << m.at_data; }
}
static void waits(unsigned us) { m.clock_us = m.clock_us == 0xffffffffu ? m.clock_us : m.clock_us > us ? m.clock_us - us : 0; look(); }
static int go(unsigned holds, unsigned clock_us, bool two)
{
	memset(&m, 0, sizeof(m));
	m.two = two; m.at_clock = two ? 0 : CLK; m.at_data = two ? 0 : DAT;
	m.holds = holds; m.clock_us = clock_us;
	con[0] = two ? 0x33333332u : 0x33223333u; con[1] = 0x44444442u;
	dat[0] = 0xffffff00u | 0x8f; dat[1] = 0xfe;
	m.clock = clock_us == 0; m.data = holds == 0;
	look();
	m.stops = m.clocks = 0;
	m.asked = false;
	const struct b2l_bus b = { { &con[0], &dat[0], (uint8_t)m.at_clock }, { two ? &con[1] : &con[0], two ? &dat[1] : &dat[0], (uint8_t)m.at_data }, waits, look };
	return b2l_bus_free(&b);
}
int main(void)
{
	for (int two = 0; two < 2; two++) {
		const uint32_t c0 = two ? 0x33333332u : 0x33223333u;
		NEED(go(0, 0, two) == B2L_BUS_WAS_FREE && m.clocks == 0);
		NEED(con[0] == c0 && con[1] == 0x44444442u);
		for (unsigned n = 1; n < 100; n++) {
			NEED(go(n, 0, two) == (int)n);
			NEED(m.stops == 1 && m.driven_high == 0 && m.data && m.clock && con[0] == c0 && con[1] == 0x44444442u);
		}
		NEED(go(5000, 0, two) == B2L_BUS_DATA_HELD && con[0] == c0 && con[1] == 0x44444442u);
		NEED(go(0, 0xffffffffu, two) == B2L_BUS_CLOCK_HELD && con[0] == c0 && con[1] == 0x44444442u && m.clocks == 0);
		NEED(go(3, 4000, two) >= 1 && m.data && m.stops == 1);
		NEED((dat[0] & 0xffffff00u) == 0xffffff00u && ((dat[0] ^ 0x8f) & (two ? 0xfeu : 0xcfu)) == 0);
	}
	printf("ok\n");
	return 0;
}
"""
MUTANTS = [("clocks < B2L_BUS_CLOCKS &&", "clocks < 9 &&"), ("b2l_bus_pin_set(b, &b->clock, 2);", ""), ("~(0xfu << (p->at * 4u))", "0u"),
           ("us < B2L_BUS_WAIT_US &&", "us < 100 &&"), ("if (result > 0) {", "if (0) {"), ("result = B2L_BUS_CLOCK_HELD;", ";")]


def main():
    text = (ARM / "b2l_bus_free.h").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="b2l-bus-") as d:
        d = Path(d)
        (d / "t.c").write_text(SRC)

        def run(header, name):
            (d / name).mkdir()
            (d / name / "b2l_bus_free.h").write_text(header, encoding="utf-8")
            exe = d / name / "t"
            c = subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-O1", "-I", str(d / name), str(d / "t.c"), "-o", str(exe)], capture_output=True, text=True)
            assert c.returncode == 0, c.stderr[-1500:]
            return subprocess.run([str(exe)], capture_output=True, text=True)

        r = run(text, "real")
        assert r.returncode == 0 and "ok" in r.stdout, r.stdout + (r.stderr or "")
        for i, (a, b) in enumerate(MUTANTS):
            assert text.count(a) == 1, (i, text.count(a), a)
            assert run(text.replace(a, b), f"m{i}").returncode != 0, f"the change {i} went unnoticed: {a!r}"
    print(f"a bus held low: 1 to 99 clocks, the clock held, for good; {len(MUTANTS)} broken ones caught: PASS")


main()
