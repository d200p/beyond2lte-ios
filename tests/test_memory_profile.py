#!/usr/bin/env python3
"""XNU RAM profile and bootstrap table budget, without device access."""
import importlib.util
import os
from pathlib import Path
import re
import unittest
ROOT=Path(__file__).resolve().parents[1]
spec=importlib.util.spec_from_file_location('prepare',ROOT/'scripts/prepare-boot-firmware.py')
prep=importlib.util.module_from_spec(spec);spec.loader.exec_module(prep)
OLD='  {"Upper bank guard", 0x980000000ULL, 0x080000000ULL, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_THROUGH},'
NEW='  {"B2L EL2 early memory", 0x9FD800000ULL, 0x02800000ULL, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_THROUGH},'
class Tests(unittest.TestCase):
    def test_exact_reservations_replace_budget_guards(self):
        original='  {"Samsung U-H EL2", 0x87000000, 0x200000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},\n  // DDR Regions\n'+OLD+'\n'
        result=prep.xnu_memory_profile(original)
        self.assertEqual(result,prep.xnu_memory_profile(result))
        self.assertNotIn(OLD,result)
        self.assertIn('"B2L DT el2_earlymem", 0x9FD800000ULL, 0x2800000ULL',result)
        # Stock gives these two to its programs: nothing may reserve them, whichever board's evidence is read.
        for device in prep.DEVICES:
            result=prep.xnu_memory_profile(original,device)
            self.assertNotIn('sec_rdx',result);self.assertNotIn('"B2L DT camera"',result)
            self.assertIn('"B2L DT camera_contig", 0x98200000ULL, 0xE00000ULL',result)
            self.assertIn('"B2L DT secure_camera", 0x96000000ULL, 0x2200000ULL',result)
            rows=[(int(a,16),int(b,16)) for a,b in re.findall(r'(0x[0-9A-F]+)ULL, (0x[0-9A-F]+)ULL, AddMem, MEM_RES',result)]
            given=[(0x99000000,0xBAB00000),(0x880000000,0x9FD800000)]
            self.assertFalse([r for r in rows for a,z in given if r[0]<z and a<r[0]+r[1]])
        self.assertIn('"Samsung U-H EL2"',result)
        self.assertIn('"B2L absent DDR", 0xBAB00000ULL',result)
        with self.assertRaises(ValueError):prep.xnu_memory_profile('unknown profile')
    def test_a_given_reservation_that_moved_stops_the_build(self):
        original='  // DDR Regions\n'+OLD+'\n'
        for name in list(prep.GIVEN):
            kept=prep.GIVEN[name]
            try:
                prep.GIVEN[name]=(kept[0],kept[1]+0x1000)
                with self.assertRaises(ValueError):prep.xnu_memory_profile(original)
            finally:prep.GIVEN[name]=kept
    def test_the_whitelist_is_613_mib_larger(self):
        header=(ROOT/'common/memory/b2l_ram_ranges.h').read_text()
        rows=[(int(a,16),int(b,16)) for a,b in re.findall(r'\{(0x[0-9a-f]+)ULL,(0x[0-9a-f]+)ULL\}',header)]
        self.assertEqual(round(sum(s for _,s in rows)/2**20),7658)
        self.assertTrue(all(a+s<=b for (a,s),(b,_) in zip(rows,rows[1:])))
    def test_real_external_source_if_supplied(self):
        source=os.environ.get('B2L_EXTERNAL_MEMORY_MAP')
        if not source:self.skipTest('optional external source audit')
        result=prep.xnu_memory_profile(Path(source).read_text())
        self.assertIn('B2L discontiguous RAM profile v1',result)
        self.assertNotRegex(result,r'^\s*\{"(?:Lower dynamic guard|Upper bank guard)"')
    def test_bootstrap_worst_case(self):
        board=(ROOT/'xnu-overlay/pexpert/pexpert/arm64/B2L.h').read_text()
        pages=int(re.search(r'B2L_BOOTSTRAP_TABLE_PAGES\s+(\d+)',board)[1])
        # start.s allocates2 roots, oneL2 per1GiB crossing in each mapping.
        # Its GOP mapping is20MiB and lies insideone1GiB slot (0xCA000000).
        # Enumerate every2MiB starting alignment of KVA and physical mappings.
        blocks=(4024*1024*1024)//(2*1024*1024)
        def l2_tables(offset): return (offset+blocks+511)//512
        worst=max(2+l2_tables(a)+l2_tables(b)+1 for a in range(512) for b in range(512))
        self.assertEqual(worst,13)
        self.assertGreaterEqual(pages,worst)
        self.assertLess(10,worst) # old allocation demonstrably insufficient
    def test_live_top_reservation_geometry(self):
        self.assertEqual(0x9FD800000+0x02800000,0xA00000000)
        self.assertEqual((0x9FD800000-0x900000000)//(1024*1024),4056)
        self.assertEqual(4056-32,4024)
        self.assertLess(0xA00000000,1<<40) # current XNU TCR IPS40
        self.assertGreater(0x900000000,1<<35) # 35physicalbits insufficient
if __name__=='__main__': unittest.main()
