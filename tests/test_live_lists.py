#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 177: what is live between blocks, followed value by value (scripts/mesa/b2l-drm/patch_bi_ra.py, patch_bi_order.py).

Mesa keeps a byte (for the registers) or a bit (for the order) for each value and block and goes round until nothing changes;
the two scripts follow each value from the blocks that read it back to those that make it. Programs of random blocks, with
loops, blocks that nothing reaches, parts of values, destinations that are none (Mesa takes them for value 0) and values
chosen by the way in, are gone through both ways here: the same must be live, and the same instructions must go because
nobody reads them. Three variants with a fault of the kind one would make must not pass.
"""
from pathlib import Path
import re, subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
ra = (ROOT / 'scripts/mesa/b2l-drm/patch_bi_ra.py').read_text(encoding='utf-8')
order = (ROOT / 'scripts/mesa/b2l-drm/patch_bi_order.py').read_text(encoding='utf-8')


def function(text, name):
    m = re.search(r'^static [^\n;]*\n' + name + r'\([^;{]*\)\n\{\n.*?^\}\n', text, re.M | re.S)
    assert m, name
    return m.group(0)


def struct(text, name):
    m = re.search(r'^struct ' + name + r' \{\n.*?^\};?[^\n;]*;?\n', text, re.M | re.S)
    assert m, name
    return m.group(0)


OURS = (struct(ra, 'b2l_found') + struct(ra, 'b2l_some') + struct(ra, 'b2l_ra') +
        ''.join(function(ra, n) for n in ('b2l_zeros', 'b2l_find', 'b2l_sorted', 'b2l_some_end', 'b2l_live_note', 'b2l_ra_names',
                                          'b2l_ra_liveness', 'b2l_ra_program', 'b2l_ra_program_end', 'b2l_unread')) +
        struct(order, 'b2l_say') + struct(order, 'b2l_says') + struct(order, 'b2l_live') +
        re.search(r'^enum \{ B2L_READS[^\n]*\n', order, re.M).group(0) +
        ''.join(function(order, n) for n in ('b2l_cleared', 'b2l_say', 'b2l_live_at_ends')))
SRC = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* as much of Mesa's compiler.h as is needed, with arrays for lists */
#define BITFIELD_MASK(n) ((1u << (n)) - 1)
enum { BI_INDEX_NULL, BI_INDEX_NORMAL };
enum { BI_OPCODE_PHI = 1, BI_OPCODE_OTHER };
typedef struct { unsigned type, value, offset; } bi_index;
typedef struct bi_instr { unsigned op, nr_dests, nr_srcs, wide; bi_index dest[2], src[4]; bool keep, gone; } bi_instr;
struct util_dynarray { struct bi_block *data[8]; unsigned size; };
typedef struct bi_block { unsigned index, n; bi_instr ins[12]; struct bi_block *successors[2]; struct util_dynarray predecessors; } bi_block;
typedef struct { unsigned ssa_alloc, num_blocks; bi_block *blocks; } bi_context;
struct lcra_state;
#define util_dynarray_element(a, t, i) (&(a)->data[i])
#define bi_foreach_block(ctx, v) for (bi_block *v = (ctx)->blocks; v < (ctx)->blocks + (ctx)->num_blocks; v++)
#define bi_foreach_instr_in_block(b, v) for (bi_instr *v = (b)->ins; v < (b)->ins + (b)->n; v++) if (v->gone) {} else
#define bi_foreach_instr_in_block_rev(b, v) for (bi_instr *v = (b)->ins + (b)->n; v-- > (b)->ins;) if (v->gone) {} else
#define bi_foreach_instr_in_block_safe_rev bi_foreach_instr_in_block_rev
#define bi_foreach_dest(I, d) for (unsigned d = 0; d < (I)->nr_dests; d++)
#define bi_foreach_ssa_src(I, s) for (unsigned s = 0; s < (I)->nr_srcs; s++) if ((I)->src[s].type == BI_INDEX_NORMAL)
#define bi_foreach_predecessor(b, v) for (bi_block **v = (b)->predecessors.data; v < (b)->predecessors.data + (b)->predecessors.size; v++)
#define bi_foreach_successor(b, v) for (bi_block *v, **v##_ = (b)->successors; v##_ < (b)->successors + 2 && (v = *v##_) != NULL; v##_++)
static unsigned bi_count_read_registers(const bi_instr *I, unsigned s) { (void)s; return I->wide; }
static unsigned bi_writemask(const bi_instr *I, unsigned d) { return BITFIELD_MASK(I->wide) << I->dest[d].offset; }
static bool bi_side_effects(const bi_instr *I) { return I->keep; }
static void bi_remove_instruction(bi_instr *I) { I->gone = true; }
static void bi_liveness_ins_update_ra(uint8_t *live, const bi_instr *I)
{
	bi_foreach_dest(I, d) live[I->dest[d].value] &= ~bi_writemask(I, d);
	bi_foreach_ssa_src(I, s) live[I->src[s].value] |= BITFIELD_MASK(bi_count_read_registers(I, s)) << I->src[s].offset;
}
''' + OURS + r'''
#define VALUES 40u
#define BLOCKS 24u
static uint32_t seed = 177;
static uint32_t any(uint32_t below) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % below; }
static bi_block block[BLOCKS], copy[BLOCKS];
static uint8_t in[BLOCKS][VALUES], out[BLOCKS][VALUES], bits[BLOCKS][VALUES];
/* Mesa's way: each block again until nothing changes */
static void slow_bytes(bi_context *ctx)
{
	memset(in, 0, sizeof(in)); memset(out, 0, sizeof(out));
	for (bool again = true; again;) {
		again = false;
		bi_foreach_block(ctx, b) {
			uint8_t live[VALUES] = { 0 };
			bi_foreach_successor(b, s) for (unsigned v = 0; v < VALUES; v++) live[v] |= in[s->index][v];
			memcpy(out[b->index], live, VALUES);
			bi_foreach_instr_in_block_rev(b, I) bi_liveness_ins_update_ra(live, I);
			if (memcmp(in[b->index], live, VALUES)) { memcpy(in[b->index], live, VALUES); again = true; }
		}
	}
}
static void slow_bits(bi_context *ctx)
{
	memset(bits, 0, sizeof(bits));
	for (bool again = true; again;) {
		again = false;
		bi_foreach_block(ctx, b) {
			uint8_t live[VALUES];
			memcpy(live, bits[b->index], VALUES);
			bi_foreach_instr_in_block_rev(b, I) {
				if (I->op == BI_OPCODE_PHI) continue;
				bi_foreach_dest(I, d) live[I->dest[d].value] = 0;
				bi_foreach_ssa_src(I, s) live[I->src[s].value] = 1;
			}
			for (unsigned p = 0; p < b->predecessors.size; p++) {
				uint8_t edge[VALUES];
				memcpy(edge, live, VALUES);
				bi_foreach_instr_in_block(b, I) if (I->op == BI_OPCODE_PHI) edge[I->dest[0].value] = 0;
				bi_foreach_instr_in_block(b, I)
					if (I->op == BI_OPCODE_PHI && I->src[p].type == BI_INDEX_NORMAL) edge[I->src[p].value] = 1;
				uint8_t *of = bits[b->predecessors.data[p]->index];
				for (unsigned v = 0; v < VALUES; v++) if (edge[v] && !of[v]) of[v] = 1, again = true;
			}
		}
	}
}
static void make(bool phis)
{
	memset(block, 0, sizeof(block));
	for (unsigned b = 0; b < BLOCKS; b++) {
		bi_block *k = &block[b];
		k->index = b;
		for (unsigned s = 0, n = b + 1 == BLOCKS ? 0 : 1 + any(2); s < n; s++) {
			bi_block *to = &block[any(4) ? (b + 1 + any(3)) % BLOCKS : any(BLOCKS)];
			if (to->predecessors.size == 4 || (s && k->successors[0] == to)) break;
			if (s && !k->successors[0]) break;
			k->successors[s] = to;
			to->predecessors.data[to->predecessors.size++] = k;
		}
	}
	for (unsigned b = 0; b < BLOCKS; b++) {
		bi_block *k = &block[b];
		k->n = 1 + any(11);
		for (unsigned i = 0, first = any(3); i < k->n; i++) {
			bi_instr *I = &k->ins[i];
			I->op = phis && i < first && k->predecessors.size ? BI_OPCODE_PHI : BI_OPCODE_OTHER;
			I->wide = phis ? 1 : 1 + any(3);
			I->nr_dests = I->op == BI_OPCODE_PHI ? 1 : any(3);
			I->nr_srcs = I->op == BI_OPCODE_PHI ? k->predecessors.size : any(5);
			I->keep = !any(4);
			bi_foreach_dest(I, d) I->dest[d] = any(9) ? (bi_index){ BI_INDEX_NORMAL, any(VALUES), phis ? 0 : any(3) } : (bi_index){ 0 };
			for (unsigned s = 0; s < I->nr_srcs; s++)
				I->src[s] = any(6) ? (bi_index){ BI_INDEX_NORMAL, any(VALUES), phis ? 0 : any(3) } : (bi_index){ 0, any(VALUES), 0 };
		}
	}
}
int main(void)
{
	bi_context ctx = { VALUES, BLOCKS, block };
	unsigned live = 0, went = 0, stayed = 0;
	for (unsigned program = 0; program < 3000; program++) {
		make(false);
		/* the registers' */
		for (unsigned beginning = 0; beginning < 2; beginning++) {
			struct b2l_ra r = { .known = VALUES };
			r.live = b2l_zeros(VALUES, 1);
			r.list = b2l_zeros(VALUES, sizeof(unsigned));
			r.place = b2l_zeros(VALUES, sizeof(unsigned));
			b2l_ra_program(&ctx, &r);
			r.alive = b2l_ra_liveness(&r, beginning);
			slow_bytes(&ctx);
			for (unsigned b = 0; b < BLOCKS; b++) {
				uint8_t mine[VALUES] = { 0 };
				for (unsigned k = r.alive.at[b]; k < r.alive.at[b + 1]; k++) mine[r.alive.which[k]] = r.alive.what[k], live++;
				if (memcmp(mine, beginning ? in[b] : out[b], VALUES)) { printf("program %u, block %u: other bytes\n", program, b); return 1; }
			}
			b2l_ra_program_end(&r);
		}
		/* what nobody reads: the blocks from the last, each with what those behind it still want */
		memcpy(copy, block, sizeof(copy));
		for (unsigned b = BLOCKS; b-- > 0;) {
			uint8_t now[VALUES] = { 0 };
			bi_foreach_successor(&block[b], s) for (unsigned v = 0; v < VALUES; v++) now[v] |= in[s->index][v];
			bi_foreach_instr_in_block_rev(&block[b], I) {
				bool read = I->keep;
				bi_foreach_dest(I, d) read |= (now[I->dest[d].value] & bi_writemask(I, d)) != 0;
				if (read) bi_liveness_ins_update_ra(now, I); else I->gone = true;
			}
			memcpy(in[b], now, VALUES);
		}
		static bool gone[BLOCKS][12];
		for (unsigned b = 0; b < BLOCKS; b++) for (unsigned i = 0; i < 12; i++) gone[b][i] = block[b].ins[i].gone;
		for (unsigned b = 0; b < BLOCKS; b++) memcpy(block[b].ins, copy[b].ins, sizeof(copy[b].ins));
		b2l_unread(&ctx);
		for (unsigned b = 0; b < BLOCKS; b++) for (unsigned i = 0; i < block[b].n; i++) {
			if (gone[b][i] != block[b].ins[i].gone) { printf("program %u, block %u: another one went\n", program, b); return 1; }
			gone[b][i] ? went++ : stayed++;
		}
		/* the order's */
		make(true);
		struct b2l_live ends = b2l_live_at_ends(&ctx);
		slow_bits(&ctx);
		for (unsigned b = 0; b < BLOCKS; b++) {
			uint8_t mine[VALUES] = { 0 };
			for (unsigned k = ends.at[b]; k < ends.at[b + 1]; k++) mine[ends.value[k]] = 1, live++;
			if (memcmp(mine, bits[b], VALUES)) { printf("program %u, block %u: other bits\n", program, b); return 1; }
		}
		free(ends.at); free(ends.value);
	}
	assert(went > 1000 && stayed > 1000);
	printf("live lists: 3000 programs: %u live at an end or a beginning, as going round finds; %u of %u instructions unread: the same\n",
	    live, went, went + stayed);
	return 0;
}
'''


def run(td, name, text):
    (td / f'{name}.c').write_text(text, encoding='utf-8')
    subprocess.run(['clang', '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-sign-compare', '-Wno-unused-parameter',
                    '-Wno-dangling-else', '-Wno-unused-function', '-fsanitize=address,undefined', str(td / f'{name}.c'), '-o',
                    str(td / name)], check=True)
    done = subprocess.run([str(td / name)], capture_output=True, text=True)
    if name == 'whole':
        print(done.stdout, end='')
    return done.returncode


BROKEN = (
    # a word that a block writes goes on to the blocks before it
    ('writes', 'through = more & ~writes[p] & ~in[p]', 'through = more & ~in[p]'),
    # an instruction that went still asks for what it read
    ('unread', '            bi_remove_instruction(ins);\n            continue;\n', '            bi_remove_instruction(ins);\n'),
    # a value chosen by the way in is wanted before it is chosen
    ('phi', '(phi ? 0 : in_block[v] & ~B2L_READS)', '(in_block[v] & (phi ? 0xff : ~B2L_READS))'),
)
with tempfile.TemporaryDirectory() as td:
    td = Path(td)
    assert run(td, 'whole', SRC) == 0
    for name, old, new in BROKEN:
        assert SRC.count(old) == 1, name
        assert run(td, name, SRC.replace(old, new)) != 0, f'the variant {name} passes'
print('live lists: the three broken variants are told PASS')
