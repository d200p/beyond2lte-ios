/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 180: graphs that come to nothing.
 *
 * iOS makes a graph, and one that fails is given back and made again at once, for ever: in boot 199 more than a thousand times, with a third of a processor
 * each for cameracaptured and the Camera app, and no camera. The cause was the offer of films in HDR, which was counted as on trial only for graphs in HDR.
 *
 * What a good one does, in order (the phone's logs of build 166): its format is set, its outputs, its outputs are switched on, it is started, a picture goes
 * out. So it has failed when it is given back with no output ever switched on, or when it ran for two seconds with a moving picture wanted and none given.
 * One that was ready and never started, or ran for less, says nothing: somebody left.
 *
 * Two that failed, and the offer is taken back: a graph in HDR's two, where none of that kind has worked in this start of cameracaptured; or any two, where
 * nothing has worked at all. And whoever goes on without a picture waits: a little from the third on, up to a second from the eighth.
 *
 * No iOS here: tests/test_camera_graphs.py runs it on a PC.
 */
#ifndef CAMERA_GRAPHS_H
#define CAMERA_GRAPHS_H

#include <stdbool.h>
#include <stdint.h>

#define GRAPH_TWICE     2u
#define GRAPH_RUNS_MS   2000u           /* run for so long without a picture, and it has failed */
#define GRAPH_ROW_MS    5000u           /* so long after the last one it is another story: nobody waits */
#define GRAPH_MOST_MS   1000u
#define GRAPH_QUIET     8u              /* from so many in a row on, what each of them does is not said any more */

/* one stream's, from its format to its end */
struct graph {
	bool            asked, hdr, on, started, moving, given;
	uint64_t        since_ms;
};

/* all of them, since cameracaptured's start */
struct graphs {
	unsigned        failed[2];              /* one after the other, without HDR and with */
	bool            worked[2];
	unsigned        row;                    /* without a picture, of either kind */
	uint64_t        last_ms;
};

enum { GRAPH_SAYS_NOTHING, GRAPH_FAILED, GRAPH_TAKE_BACK };

static inline void
graph_asked(struct graph *g, bool hdr)
{
	*g = (struct graph){ .asked = true, .hdr = hdr };
}

static inline void
graph_starts(struct graph *g, bool moving, uint64_t now_ms)
{
	g->started = true;
	g->moving = moving;
	g->since_ms = now_ms;
}

static inline void
graph_gives(struct graph *g, struct graphs *all)
{
	g->given = true;
	all->worked[g->hdr] = true;
	all->failed[g->hdr] = 0;
	all->row = 0;
}

/* It is stopped, or given back. `offered': films in HDR are. */
static inline int
graph_ends(struct graph *g, struct graphs *all, bool offered, uint64_t now_ms)
{
	const struct graph was = *g;

	*g = (struct graph){ 0 };
	if (!was.asked || was.given || (was.started && !was.moving)) {
		return GRAPH_SAYS_NOTHING;
	}
	all->row++;
	all->last_ms = now_ms;
	if (was.started ? now_ms - was.since_ms < GRAPH_RUNS_MS : was.on) {
		return GRAPH_SAYS_NOTHING;
	}
	all->failed[was.hdr]++;
	return offered && all->failed[was.hdr] >= GRAPH_TWICE && !all->worked[1] && (was.hdr || !all->worked[0]) ? GRAPH_TAKE_BACK : GRAPH_FAILED;
}

/* How long the next one is made to wait, in ms */
static inline uint32_t
graph_waits(const struct graphs *all, uint64_t now_ms)
{
	if (all->row < 3 || now_ms - all->last_ms > GRAPH_ROW_MS) {
		return 0;
	}
	return all->row >= 8 ? GRAPH_MOST_MS : 25u << (all->row - 2);
}

#endif
