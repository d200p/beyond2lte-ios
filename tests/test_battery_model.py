#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Exercise the actual b2l_battery_model.h: MAX77705 units, charger state and HSI2C timing."""
import pathlib
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER_DIR = ROOT / 'xnu-overlay/iokit/Kernel/arm'


def uefi_fast_timing(clock):
    """Independent port of HsI2cDxe SetTiming for FAST_SPD."""
    div = (clock // (400000 * 15)) & 0xFF
    base = ((9 * clock) // 1000000) // ((div + 1) * 10)
    mask2 = lambda x: ((0xFFFFFFFF >> x) << x) & 0xFF
    return div, mask2(base), mask2(base - 1)


cases = '\n'.join(
    f' {{uint32_t d,t,t1;b2l_hsi2c_fast_timing({c}u,&d,&t,&t1);assert(d=={e[0]}u&&t=={e[1]}u&&t1=={e[2]}u);}}'
    for c, e in ((c, uefi_fast_timing(c)) for c in (200000000, 100000000, 400000000, 26000000)))

PROGRAM = r'''
#include <assert.h>
#include <stdio.h>
#include "b2l_battery_model.h"
#include "b2l_domains.h"
#include <string.h>
static struct b2l_battery_state run(struct b2l_battery_raw r){struct b2l_battery_state s;b2l_battery_decode(&r,&s);return s;}
int main(void){
''' + cases + r'''
 { uint32_t d,t,t1; b2l_hsi2c_fast_timing(200000000u,&d,&t,&t1); assert(d==33&&t==0xE0&&t1==0xF0); }

 /* Units: 3.85 V, 51% (0x32 + 0x80/256 rounds up), 312 mA, 4000 mAh. */
 struct b2l_battery_raw r={0};
 r.vcell=49280;r.repsoc=0x3280;r.current=1000;r.avgcurrent=-1000;r.avgsystem=1600;r.repcap=2000;r.fullcaprep=4000;r.designcap=4100;
 r.cycles=12345;r.temp=6528;r.tte=640;r.ttf=0xFFFF;
 struct b2l_battery_state s=run(r);
 assert(s.valid&&s.millivolts==3850&&s.percent==51&&s.milliamps==312&&s.avg_milliamps==-312);
 assert(s.system_milliamps==500&&s.remaining_mah==2000&&s.full_mah==4000&&s.design_mah==4100&&s.cycles==123);
 assert(s.temp_valid&&s.temp_centi_c==2550);
 /* No charger reading, discharging: unplugged, time to empty from TTE. */
 assert(!s.external&&!s.charging&&!s.full&&s.minutes_to_empty==60&&s.minutes_to_full==-1);
 /* No charger reading, charging current: plugged and charging. */
 r.avgcurrent=200;r.ttf=1280;s=run(r);assert(s.external&&s.charging&&s.minutes_to_full==120&&s.minutes_to_empty==-1);

 /* Charger: CHGIN_OK with fast CC; WCIN; DETAILS_00 only; done; off. */
 r.avgcurrent=-100;r.charger_ok=true;r.int_ok=0x40;r.details01=0x01;s=run(r);assert(s.external&&s.charging&&!s.full);
 r.int_ok=0x20;s=run(r);assert(s.external&&s.charging);
 r.int_ok=0;r.details00=0x60;s=run(r);assert(s.external&&s.charging);
 r.details00=0x18;s=run(r);assert(s.external);
 r.details00=0;r.int_ok=0x40;r.details01=0x04;s=run(r);assert(s.external&&s.full&&!s.charging&&s.minutes_to_full==-1&&s.minutes_to_empty==-1);
 r.details01=0x08;s=run(r);assert(s.external&&!s.charging&&!s.full);
 r.details01=0x02;r.repsoc=100u<<8;s=run(r);assert(s.percent==100&&s.full&&!s.charging);
 r.int_ok=0;r.details01=0x01;r.repsoc=0x3200;s=run(r);assert(!s.external&&!s.charging&&!s.full&&s.minutes_to_empty==60);

 /* Round 149: what is looked at twice a second says all that iOS is told of the charger: with the rest of the three bytes
    left out the state is the same, whatever they are, so a cable that comes or goes is never waited for. */
 {struct b2l_battery_raw q=r;q.avgcurrent=-100;q.charger_ok=true;q.repsoc=0x3200;q.vcell=49280;
  for(unsigned c0=0;c0<256;c0+=1)for(unsigned c1=0;c1<256;c1+=3)for(unsigned c2=0;c2<256;c2+=5){
   const uint8_t c[3]={(uint8_t)c0,(uint8_t)c1,(uint8_t)c2};const uint32_t seen=b2l_chg_seen(c);
   q.int_ok=(uint8_t)c0;q.details00=(uint8_t)c1;q.details01=(uint8_t)c2;const struct b2l_battery_state x=run(q);
   q.int_ok=(uint8_t)seen;q.details00=(uint8_t)(seen>>8);q.details01=(uint8_t)(seen>>16);const struct b2l_battery_state y=run(q);
   assert(x.external==y.external&&x.charging==y.charging&&x.full==y.full);}
  const uint8_t none[3]={0x9f,0x80,0x78},in[3]={0xdf,0xe0,0x71};assert(b2l_chg_seen(none)!=b2l_chg_seen(in));assert(!b2l_chg_socket(none)&&b2l_chg_socket(in));  /* boot 157's bytes without a cable; with one */
 }
 /* Round 151: the capacity that is the cell's, the gauge's nominal one; what is out of all measure is not believed. */
 {struct b2l_battery_raw q=r;q.designcap=3273;q.fullcaprep=2100;q.fullcapnom=2254;struct b2l_battery_state x=run(q);
  assert(x.nominal_known&&x.nominal_mah==2254&&x.full_mah==2100);
  q.fullcapnom=3600;x=run(q);assert(x.nominal_known&&x.nominal_mah==3600);
  const uint16_t bad[]={0,3601,0xffff,818,1};for(unsigned i=0;i<5;i++){q.fullcapnom=bad[i];x=run(q);assert(!x.nominal_known&&x.nominal_mah==2100);}
  q.fullcapnom=819;x=run(q);assert(x.nominal_known);q.designcap=0;x=run(q);assert(!x.nominal_known&&x.nominal_mah==2100);}
 /* Round 167: the cell's resistance, half of what the register says at 10 mOhm; none that no cell has. */
 {struct b2l_battery_raw q=r;q.rcell=819;struct b2l_battery_state x=run(q);assert(x.milliohms==99);
  const uint16_t bad[]={0,1,163,4924,0xffff};for(unsigned i=0;i<5;i++){q.rcell=bad[i];x=run(q);assert(!x.milliohms);}
  q.rcell=164;x=run(q);assert(x.milliohms==20);q.rcell=4915;x=run(q);assert(x.milliohms==599);}
 /* Clamps and plausibility. */
 r.repsoc=0x64FF;s=run(r);assert(s.percent==100&&s.valid);
 r.repsoc=0x6600;s=run(r);assert(!s.valid);
 r.repsoc=0x3200;r.vcell=0;s=run(r);assert(!s.valid);
 r.vcell=0xFFFF;s=run(r);assert(!s.valid);
 r.vcell=49280;r.temp=(int16_t)0x8000;s=run(r);assert(!s.temp_valid);
 r.temp=-2560;s=run(r);assert(s.temp_valid&&s.temp_centi_c==-1000);
 r.current=(int16_t)0x8000;s=run(r);assert(s.milliamps==-10240);
 assert(b2l_fg_minutes(0)==-1&&b2l_fg_minutes(0xFFFF)==-1&&b2l_fg_minutes(0xFFFE)==6143);
 /* S10 charger watchdog keep-alive: only WDTCLR / MODE fields change. */
 assert(b2l_chg_kick_value(0xFC)==0xFD && b2l_chg_kick_value(0x0F)==0x0D && b2l_chg_kick_value(0x00)==0x01);
 assert(b2l_chg_needs_restart(0xCF,0x4B) && b2l_chg_needs_restart(0x40,0x0B));
 assert(!b2l_chg_needs_restart(0x8F,0x4B) && !b2l_chg_needs_restart(0xCF,0x31) && !b2l_chg_needs_restart(0xCF,0x48));
 assert(b2l_chg_battery_most(0x00)==100 && b2l_chg_battery_most(0x02)==100 && b2l_chg_battery_most(0x0A)==500 && b2l_chg_battery_most(0xFF)==3150);
 assert(b2l_chg_cable_most(0x03)==100 && b2l_chg_cable_most(0x13)==500 && b2l_chg_cable_most(0x93)==500 && b2l_chg_cable_most(0x7E)==3175 && b2l_chg_cable_most(0x7F)==3200);
 assert(b2l_chg_charge_mode_value(0x14)==0x15 && b2l_chg_charge_mode_value(0x10)==0x15 && b2l_chg_charge_mode_value(0xF4)==0xF5);
 /* Round 135: empty as the stock S10 has it, not at 5%. A reading of boot 135's afternoon first: 5%, 3636 mV, unplugged. */
 {
  /* round 175: a weak cell. The readings are the phone's own; the resistance the gauge's, or 200 when it says nothing likely */
  {
    struct b2l_battery_weak_watch k={0};
    struct b2l_battery_state c={.valid=true,.percent=17,.millivolts=3172,.milliamps=-2192,.milliohms=190};
    assert(b2l_battery_under_load(&c)==3172-134);
    assert(b2l_battery_weak_step(&k,&c)==2);                        /* 29/12, minutes before it went dark */
    c.millivolts=3500; c.milliamps=-900; assert(b2l_battery_under_load(&c)==3120);
    for(int i=0;i<20;i++) assert(b2l_battery_weak_step(&k,&c)==2);   /* better because it goes slower: not over */
    c.millivolts=3660; c.milliamps=-300; assert(b2l_battery_under_load(&c)==3166 && b2l_battery_weak_step(&k,&c)==2);
    c.external=true; c.millivolts=3900; c.milliamps=1200;
    assert(b2l_battery_weak_step(&k,&c)==2 && b2l_battery_weak_step(&k,&c)==2 && b2l_battery_weak_step(&k,&c)==0);
    c.external=false; c.millivolts=3750; c.milliamps=-100; c.percent=15; assert(b2l_battery_weak_step(&k,&c)==0);
    c.percent=14; assert(b2l_battery_weak_step(&k,&c)==1);
    c.percent=17; assert(b2l_battery_weak_step(&k,&c)==1);           /* a gauge that goes up and down */
    c.percent=18; assert(b2l_battery_weak_step(&k,&c)==0);
    c.percent=3; assert(b2l_battery_weak_step(&k,&c)==1); c.external=true; assert(b2l_battery_weak_step(&k,&c)==0);
    c.external=false; c.percent=60; c.millivolts=3547; c.milliamps=-2337; assert(b2l_battery_weak_step(&k,&c)==0);  /* a hard load, a cell that bears it */
    c.milliohms=0; assert(b2l_battery_under_load(&c)==3547-112); c.milliohms=5000; assert(b2l_battery_under_load(&c)==3547-112);
    c.percent=26; c.millivolts=3402; c.milliamps=-1105; c.milliohms=190; assert(b2l_battery_weak_step(&k,&c)==2);   /* 13 degrees: at 26 % already */
    c.valid=false; c.millivolts=4300; assert(b2l_battery_weak_step(&k,&c)==2);                                      /* no reading: as it was */
  }
  struct b2l_battery_raw e={0}; struct b2l_battery_empty_watch w={0}; struct b2l_battery_state t;
  e.charger_ok=true; e.repsoc=0x0500; e.vcell=46541; t=run(e);
  assert(t.valid&&t.percent==5&&t.millivolts==3636&&!t.external&&!b2l_battery_is_empty(&w,&e,&t));
  /* the screen comes on: one reading at 3239 mV, as on the phone, is not empty; nor is 1.0% */
  e.vcell=41460; t=run(e); assert(t.millivolts==3239&&!b2l_battery_is_empty(&w,&e,&t)&&w.low_readings==0);
  e.repsoc=0x0100; t=run(e); assert(t.percent==1&&!b2l_battery_is_empty(&w,&e,&t));
  /* under 1% is the stock phone's 0%: empty; not while something powers the phone */
  e.repsoc=0x00FF; t=run(e); assert(t.percent==1&&b2l_battery_is_empty(&w,&e,&t)&&!w.held);
  e.repsoc=0; t=run(e); assert(t.percent==0&&b2l_battery_is_empty(&w,&e,&t));
  e.int_ok=0x40; e.details01=0x01; t=run(e); assert(t.external&&!b2l_battery_is_empty(&w,&e,&t));
  e.int_ok=0; e.details01=0x08;
  /* the cell under 3200 mV: the second reading in a row is empty, and it holds until 3480 mV */
  e.repsoc=0x0800; e.vcell=40947; t=run(e); assert(t.millivolts==3198&&!b2l_battery_is_empty(&w,&e,&t)&&w.low_readings==1);
  e.vcell=40960; t=run(e); assert(t.millivolts==3200&&!b2l_battery_is_empty(&w,&e,&t)&&w.low_readings==0);
  e.vcell=40947; t=run(e); assert(!b2l_battery_is_empty(&w,&e,&t));
  t=run(e); assert(b2l_battery_is_empty(&w,&e,&t)&&w.held);
  t=run(e); assert(b2l_battery_is_empty(&w,&e,&t)&&w.low_readings==B2L_BATT_EMPTY_READINGS);
  e.vcell=44530; t=run(e); assert(t.millivolts==3478&&b2l_battery_is_empty(&w,&e,&t));
  e.vcell=44544; t=run(e); assert(t.millivolts==3480&&!b2l_battery_is_empty(&w,&e,&t)&&!w.held);
  /* held, then a charger: nothing is empty and nothing is remembered; a reading that is not plausible changes nothing */
  e.vcell=40947; t=run(e); (void)b2l_battery_is_empty(&w,&e,&t); t=run(e); assert(b2l_battery_is_empty(&w,&e,&t));
  e.vcell=0; t=run(e); assert(!t.valid&&!b2l_battery_is_empty(&w,&e,&t)&&w.held);
  e.vcell=40947; e.int_ok=0x40; t=run(e); assert(!b2l_battery_is_empty(&w,&e,&t)&&!w.held&&w.low_readings==0);
  /* the gauge's empty-voltage register: Samsung's two values for this phone */
  assert(b2l_fg_vempty_millivolts(0xA7E2)==3350&&b2l_fg_vempty_recover_millivolts(0xA7E2)==3920);
  assert(b2l_fg_vempty_millivolts(0x7D54)==2500&&b2l_fg_vempty_recover_millivolts(0x7D54)==3360);
 }
 /* Round 136: a line for each stretch of display on or off. */
 {
  struct b2l_power_period p={0},done={0};unsigned secs=0;
  /* Two readings with the display on are not a stretch worth a line. */
  assert(!b2l_power_period_feed(&p,false,100,-900,false,&done,&secs));
  assert(!b2l_power_period_feed(&p,false,120,-700,false,&done,&secs));
  assert(!b2l_power_period_feed(&p,true,140,-440,false,&done,&secs)&&p.off&&p.samples==1&&p.began_s==140);
  assert(!b2l_power_period_feed(&p,true,160,-430,false,&done,&secs));
  assert(!b2l_power_period_feed(&p,true,180,-450,true,&done,&secs));
  assert(!b2l_power_period_feed(&p,true,200,-436,false,&done,&secs));
  /* The display comes on: the stretch off is said, 80 s of it, a charger seen in it. */
  assert(b2l_power_period_feed(&p,false,220,-1200,false,&done,&secs)&&secs==80&&done.off&&done.samples==4&&done.external);
  assert(b2l_power_period_mean(&done)==-439&&done.lowest==-450&&done.highest==-430);
  assert(!p.off&&p.samples==1&&!p.external&&p.lowest==-1200&&p.highest==-1200&&p.began_s==220);
  /* A long one is said every 90 readings and goes on. */
  unsigned lines=0;
  for(unsigned i=1;i<=200;i++)lines+=b2l_power_period_feed(&p,false,220+20*i,-1000-(int)(i%3),false,&done,&secs);
  assert(lines==2&&done.samples==90&&secs==1800&&!done.off&&b2l_power_period_mean(&done)<=-1000&&b2l_power_period_mean(&done)>=-1002);
  struct b2l_power_period none={0};assert(b2l_power_period_mean(&none)==0);
 }
 /* Round 147: the blocks with power, from a PMU of the test's own. */
 {
  static _Alignas(8) uint8_t page[B2L_DOMAINS_BYTES];char text[128];uint32_t word=0xfffffff1u;
  assert(b2l_domains_read(page)==0&&b2l_domains_names(0,text,sizeof(text))==0&&!strcmp(text,""));
  memcpy(page+0x1900,&word,4);memcpy(page+0x1e00,&word,4);assert(b2l_domains_read(page)==0);      /* the settings are not the state */
  memcpy(page+0x1904,&word,4);memcpy(page+0x2104,&word,4);memcpy(page+0x2b04,&word,4);
  assert(b2l_domains_read(page)==0x8041u&&b2l_domains_names(b2l_domains_read(page),text,sizeof(text))==3&&!strcmp(text," audio g3d vra2"));
  word=0xfffffffeu;memcpy(page+0x1904,&word,4);assert(b2l_domains_read(page)==0x8040u);
  assert(b2l_domains_names(~0u,text,sizeof(text))==16&&strlen(text)<sizeof(text));
  char small[8];assert(b2l_domains_names(0x3u,small,sizeof(small))==1&&!strcmp(small," audio"));
  for(unsigned i=0;i<B2L_DOMAINS_COUNT;i++)assert(b2l_domains[i].at+4<B2L_DOMAINS_BYTES&&(i==0||b2l_domains[i].at>b2l_domains[i-1].at));
 }
 puts("Battery model: UEFI fast-mode timing, MAX77705 units/rounding, charger states, fallback and plausibility charger watchdog keep-alive, empty as the stock phone has it, the drain of each stretch, the blocks with power PASS");
 return 0;
}
'''
with tempfile.TemporaryDirectory() as td:
    d = pathlib.Path(td)
    (d / 't.c').write_text(PROGRAM)
    subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-I' + str(HEADER_DIR), str(d / 't.c'), '-o', str(d / 't')], check=True)
    subprocess.run([str(d / 't')], check=True)

# round 153: Settings (BatteryUsageUI, 24B156) wants the relay below an AppleBatteryAuth of the pack's index, powerd the "ID" of
# the pack above it; a battery with no Apple chip must not say that it signs its data
whole = (ROOT / 'xnu-overlay/iokit/Kernel/arm/B2LBattery.cpp').read_text(encoding='utf-8')
start = whole[whole.index('\nB2LBattery::start(IOService *provider)\n'):]
for said in ('pack->setProperty("ID", 0ull, 32);', 'auth->attach(pack)', 'auth->setProperty("PackIndex", 0ull, 32);',
             'auth->setProperty("TrustedBatteryEnabled", kOSBooleanFalse);', 'relay->attach(auth)',
             'relay->setProperty("isTrustedForUI", kOSBooleanTrue);', '"b2l_batt_trust"'):
    assert start.count(said) == 1, said
print('battery: the answer about its origin hangs where powerd and Settings look PASS')
