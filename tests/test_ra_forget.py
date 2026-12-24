#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 148: values that went to memory leave what is known of the registers (scripts/mesa/b2l-drm/patch_bi_ra.py).

The Mac's check of the round's first Mesa build stopped here: two values that met each other went to memory one after the
other, and the second looked for itself in the first one's row, which was empty by then. On the phone that is backboardd's
end at the first large shader. Run here on the host, with a small stand-in of Mesa's nodearray that refuses to search an empty
row as Mesa's does: programs of random values, with rows short and long, lose values one after the other, neighbours first;
what is left is what the same program without them gives, and the registers found at one look are those of trying each.
"""
from pathlib import Path
import re, subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
text = (ROOT / 'scripts/mesa/b2l-drm/patch_bi_ra.py').read_text(encoding='utf-8')


def function(name):
    m = re.search(r'^static [^\n;]*\n' + name + r'\([^;{]*\)\n\{\n.*?^\}\n', text, re.M | re.S)
    assert m, name
    return m.group(0)


SRC = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MIN2(a, b) ((a) < (b) ? (a) : (b))
#define ffsll __builtin_ffsll
typedef uint16_t nodearray_value;
typedef uint64_t nodearray_sparse;
typedef struct {
	union { nodearray_sparse *sparse; nodearray_value *dense; };
	unsigned size, sparse_capacity;
} nodearray;
#define nodearray_sparse_foreach(b, e) for (nodearray_sparse *e = (b)->sparse; e < (b)->sparse + (b)->size; e++)
static bool nodearray_is_sparse(const nodearray *a) { return a->sparse_capacity != ~0u; }
static void nodearray_reset(nodearray *a) { free(a->sparse); memset(a, 0, sizeof(*a)); }
static nodearray_sparse nodearray_encode(unsigned k, nodearray_value v) { return (nodearray_sparse)k << 16 | v; }
static unsigned nodearray_sparse_key(const nodearray_sparse *e) { return (unsigned)(*e >> 16); }
static nodearray_value nodearray_sparse_value(const nodearray_sparse *e) { return (nodearray_value)*e; }
static unsigned nodearray_sparse_search(const nodearray *a, nodearray_sparse key, nodearray_sparse **e)
{
	assert(nodearray_is_sparse(a) && a->size);              /* where the Mac stopped */
	unsigned at = 0;
	while (at + 1 < a->size && nodearray_sparse_key(&a->sparse[at + 1]) <= key) at++;
	*e = a->sparse + at;
	return at;
}
struct lcra_state { unsigned node_count; uint64_t *affinity; nodearray *linear; unsigned *solutions; unsigned spill_node; };
''' + function('b2l_lcra_taken') + function('b2l_lcra_solve') + function('b2l_ra_part') + function('b2l_ra_forget') + r'''
#define NODES 160u
static uint16_t meets[NODES][NODES];                            /* the program: who meets whom, and how */
static uint32_t seed = 148;
static uint32_t any(uint32_t below) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % below; }
static uint16_t back(uint16_t v) { uint16_t r = 0; for (int b = 0; b < 15; b++) if (v & 1 << b) r |= 1 << (14 - b); return r; }
static uint16_t cell(const nodearray *row, unsigned j)
{
	if (!nodearray_is_sparse(row)) return row->dense[j];
	nodearray_sparse_foreach(row, e) if (nodearray_sparse_key(e) == j) return nodearray_sparse_value(e);
	return 0;
}
static bool slow(struct lcra_state *l)                          /* each register tried, as Mesa does */
{
	for (unsigned i = 0; i < l->node_count; i++) {
		if (l->affinity[i] == 0) continue;
		unsigned r = 0;
		for (; r < 64; r++) {
			bool good = (l->affinity[i] >> r & 1) != 0;
			for (unsigned j = 0; good && j < l->node_count; j++) {
				const int far = (int)r - (int)l->solutions[j];
				if (l->solutions[j] != ~0u && far >= -7 && far <= 7 && (meets[i][j] & 1 << (far + 7))) good = false;
			}
			if (good) break;
		}
		if (r == 64) { l->spill_node = i; return false; }
		l->solutions[i] = r;
	}
	return true;
}
int main(void)
{
	unsigned gone = 0, neighbours = 0, solved = 0, failed = 0;
	for (unsigned program = 0; program < 300; program++) {
		static uint64_t allowed[NODES];
		static unsigned mine[NODES], theirs[NODES];
		struct lcra_state l = { .node_count = NODES, .affinity = allowed, .solutions = mine };
		const unsigned thick = 1 + any(24);
		l.linear = calloc(NODES, sizeof(nodearray));
		memset(meets, 0, sizeof(meets));
		for (unsigned i = 0; i < NODES; i++) {
			allowed[i] = program & 1 ? ~0ull : 0xffff00000000ffffull;
			for (unsigned j = 0; j < i; j++)
				if (any(100) < thick) { meets[i][j] = (uint16_t)(1 + any(0x7fff)); meets[j][i] = back(meets[i][j]); }
		}
		for (unsigned i = 0; i < NODES; i++) {
			nodearray *row = &l.linear[i];
			unsigned n = 0;
			for (unsigned j = 0; j < NODES; j++) n += meets[i][j] != 0;
			if (n > 24) {                                   /* a long row: a place for each node */
				row->dense = calloc(NODES, sizeof(nodearray_value));
				row->size = NODES;
				row->sparse_capacity = ~0u;
				memcpy(row->dense, meets[i], sizeof(meets[i]));
			} else if (n) {
				row->sparse = calloc(n, sizeof(nodearray_sparse));
				row->sparse_capacity = n;
				for (unsigned j = 0; j < NODES; j++) if (meets[i][j]) row->sparse[row->size++] = nodearray_encode(j, meets[i][j]);
			}
		}
		unsigned next = any(NODES);
		for (unsigned round = 0; round < 40; round++) {
			unsigned after = any(NODES);
			for (unsigned j = 0; j < NODES; j++) if (meets[next][j]) { after = j; neighbours++; break; }
			b2l_ra_forget(&l, next);
			allowed[next] = 0;
			for (unsigned j = 0; j < NODES; j++) meets[next][j] = meets[j][next] = 0;
			gone++;
			for (unsigned i = 0; i < NODES; i++) for (unsigned j = 0; j < NODES; j++) assert(cell(&l.linear[i], j) == meets[i][j]);
			memset(mine, 0xff, sizeof(mine));
			memset(theirs, 0xff, sizeof(theirs));
			const bool here = b2l_lcra_solve(&l);
			const unsigned who = l.spill_node;
			l.solutions = theirs;
			assert(slow(&l) == here && (here || l.spill_node == who));
			l.solutions = mine;
			assert(memcmp(mine, theirs, sizeof(mine)) == 0);
			here ? solved++ : failed++;
			next = after;
		}
		for (unsigned i = 0; i < NODES; i++) nodearray_reset(&l.linear[i]);
		free(l.linear);
	}
	assert(neighbours > 1000 && solved > 100 && failed > 100);
	printf("registers: %u values to memory, %u with a neighbour right after; %u programs got registers, %u did not: as each tried\n",
	    gone, neighbours, solved, failed);
	return 0;
}
'''
# nothing but the part above may search a row, and it passes over the neighbours that went before
assert text.count('nodearray_sparse_search(') == 1 and 'if (nodearray_sparse_value(elem))' in function('b2l_ra_forget')
with tempfile.TemporaryDirectory() as td:
    td = Path(td)
    (td / 't.c').write_text(SRC, encoding='utf-8')
    subprocess.run(['clang', '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-sign-compare', '-fsanitize=address,undefined',
                    str(td / 't.c'), '-o', str(td / 't')], check=True)
    subprocess.run([str(td / 't')], check=True)
