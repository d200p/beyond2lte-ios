/* SPDX-License-Identifier: BSD-2-Clause */
/* S10 port, round 177: nfcd_driver.h has what this is. */
#include "nfcd_driver.h"

#include <string.h>

#define TURN_MS         50u
#define AGAIN_MS        250u            /* a tag that is still there, or is none of iOS's: the radio off for so long */
#define GONE_MS         1000u           /* one that was read is gone when nobody saw it for so long */
#define LOST_MOST       3u
#define ANEW_MS         10000u          /* nothing found for so long: asked to look anew, and a chip that hangs is noticed */

/* ---- the chip ------------------------------------------------------------------------------------------------ */

static uint64_t
now(struct nd *d)
{
	return d->chip.port.now_ms == NULL ? 0 : d->chip.port.now_ms(d->chip.port.ctx);
}

static void
drop_tags(struct nd *d)
{
	d->held = d->placed = d->used = false;
	d->tags = 0;
	d->chosen = -1;
	d->turn++;
}

static void
shut(struct nd *d)
{
	if (d->on) {
		(void)nci_rest(&d->chip);
		d->host.off(d->host.ctx);
		d->chip.state = NCI_OFF;
		d->on = false;
	}
	drop_tags(d);
	d->leaving = false;
}

static bool
start(struct nd *d)
{
	struct nci_port port = { 0 };

	if (d->on) {
		return true;
	}
	int e = d->host.on(d->host.ctx, &port);

	if (e >= 0) {
		e = nci_begin(&d->chip, &port);
		if (e != NCI_OK) {
			d->host.off(d->host.ctx);
		}
	}
	if (e < 0) {
		d->trouble++;
		if (d->trouble <= 3) {
			d->host.say("the chip did not start (%ld)", e, 0);
		}
		return false;
	}
	d->on = true;
	d->rest_ms = 0;
	return true;
}

/* It does not answer: off, and on again; after some times of that nobody is told that there is a reader. */
static void
lost(struct nd *d)
{
	d->trouble++;
	shut(d);
	if (++d->lost >= LOST_MOST || !start(d)) {
		if (d->wanted) {
			d->host.say("the chip was lost %ld times: no more tags until somebody asks anew", d->lost, 0);
		}
		shut(d);
		d->wanted = false;
	}
	d->afresh = true;
}

/* ---- tags as nfcd reads them ---------------------------------------------------------------------------------- */

static bool
for_ios(const struct nci_tag *t)
{
	if (t->uid_length == 0) {
		return false;
	}
	return t->protocol == NCI_T2T || t->protocol == NCI_ISO_DEP || t->technology == NCI_V;
}

static void *
handle_of(const struct nd *d, unsigned i)
{
	return (void *)(uintptr_t)((uint64_t)(d->turn & 0xffffff) << 8 | (i + 1));
}

/* which of the tags told of last, -1 none any more */
static int
which(const struct nd *d, const void *handle)
{
	const uint64_t h = (uint64_t)(uintptr_t)handle;
	const unsigned i = (unsigned)(h & 0xff) - 1;

	return d->on && d->held && h >> 8 == (d->turn & 0xffffff) && i < d->tags ? (int)i : -1;
}

static void
describe(const struct nd *d, unsigned i, struct nd_told *o)
{
	const struct nci_tag *t = &d->tag[i];

	*o = (struct nd_told){ .handle = handle_of(d, i), .uid_length = t->uid_length };
	memcpy(o->uid, t->uid, t->uid_length);
	if (t->technology == NCI_A) {
		/* A type 2 tag goes as NXP's kind and is told apart by nd_card(): CoreNFC takes it for a MIFARE tag only by that way. */
		o->kind = t->protocol == NCI_ISO_DEP ? 1 : 4;
		o->variant = t->protocol == NCI_ISO_DEP ? 2 : 0;
		o->a.sak = t->sak;
		memcpy(o->a.atqa, t->atqa, 2);
		memcpy(o->a.history, t->history, t->history_length);
		o->a.history_length = t->history_length;
		o->a.guard = t->guard;
	} else if (t->technology == NCI_B) {
		o->kind = 2, o->variant = 1;
		o->b.guard = t->guard;
	} else {
		o->kind = 5;
	}
}

/* ---- the thread that looks ------------------------------------------------------------------------------------ */

static unsigned
looks(const struct nd *d)
{
	return ((d->kinds & ND_POLL_A) != 0 ? NCI_LOOK_A : 0) | ((d->kinds & ND_POLL_B) != 0 ? NCI_LOOK_B : 0) |
	    ((d->kinds & ND_POLL_V) != 0 ? NCI_LOOK_V : 0);
}

bool
nd_turn(struct nd *d)
{
	struct nd_told told[NCI_TAGS];
	unsigned n = 0;
	nd_found tell = NULL;
	void *ctx = NULL;

	d->host.lock(d->host.ctx, true);
	if (!d->on || !d->wanted || d->held || looks(d) == 0) {
		if (d->on && !d->held && d->chip.state != NCI_IDLE && nci_rest(&d->chip) == NCI_WIRE) {
			lost(d);
		}
		d->host.unlock(d->host.ctx);
		return false;
	}
	int r = NCI_OK;

	if (d->rest_ms > now(d)) {
		const uint64_t left = d->rest_ms - now(d);

		if (nci_wait(&d->chip, left > TURN_MS ? TURN_MS : (unsigned)left) == NCI_WIRE) {
			lost(d);
		}
		d->host.unlock(d->host.ctx);
		return true;
	}
	if (d->afresh || d->chip.state == NCI_IDLE) {
		d->afresh = false;
		d->looked_ms = now(d);
		r = nci_look(&d->chip, looks(d));
	}
	if (r == NCI_OK) {
		r = nci_found(&d->chip, TURN_MS);
	}
	if (r > 0) {
		d->lost = 0;
	} else if (r == 0 && now(d) - d->looked_ms > ANEW_MS) {
		d->afresh = true;
	}
	if (r > 0) {
		bool still = false;

		d->tags = 0;
		for (unsigned i = 0; i < d->chip.tags; i++) {
			if (d->leaving && nci_same_tag(&d->chip.tag[i], &d->left)) {
				still = true;
			} else if (for_ios(&d->chip.tag[i])) {
				d->tag[d->tags++] = d->chip.tag[i];
			}
		}
		if (still) {
			d->left_ms = now(d);
		}
		if (d->tags == 0) {
			r = nci_rest(&d->chip);
			d->rest_ms = now(d) + AGAIN_MS;
		} else {
			d->turn++;
			d->held = true, d->leaving = still, d->placed = d->used = false;
			d->chosen = -1;
			d->found++;
			n = d->tags;
			for (unsigned i = 0; i < n; i++) {
				describe(d, i, &told[i]);
			}
			tell = d->tell, ctx = d->tell_ctx;
		}
	}
	if (d->leaving && !d->held && now(d) - d->left_ms > GONE_MS) {
		d->leaving = false;
	}
	if (r == NCI_WIRE || r == NCI_NOTHING) {
		lost(d);                        /* (an order without an answer: it hangs) */
	} else if (r < 0) {
		d->afresh = true;
		d->rest_ms = now(d) + AGAIN_MS;
	}
	d->host.unlock(d->host.ctx);
	if (n != 0 && tell != NULL) {
		tell(ctx, told, n, false);
	}
	return true;
}

/* ---- what nfcd asks ------------------------------------------------------------------------------------------- */

/* the end of a question; the thread that looks is told, if there is something for it, when the lock is free again */
static void
leave(struct nd *d)
{
	const bool poke = d->poke;

	d->poke = false;
	d->host.unlock(d->host.ctx);
	if (poke) {
		d->host.wake(d->host.ctx);
	}
}

void
nd_begin(struct nd *d, const struct nd_host *host, bool background)
{
	const uint32_t turn = d->turn;

	*d = (struct nd){ .host = *host, .background = background, .chosen = -1, .turn = turn + 1, .kinds = ND_POLL_A | ND_POLL_B | ND_POLL_V };
}

void
nd_listen(struct nd *d, nd_found tell, void *ctx)
{
	d->host.lock(d->host.ctx, false);
	d->tell = tell, d->tell_ctx = ctx;
	leave(d);
}

void
nd_kinds(struct nd *d, uint32_t kinds)
{
	d->host.lock(d->host.ctx, false);
	if (d->kinds != kinds) {
		d->kinds = kinds;
		d->afresh = true;
	}
	d->poke = true;
	leave(d);
}

bool
nd_who(struct nd *d, uint32_t who)
{
	d->host.lock(d->host.ctx, false);
	const bool wanted = who == ND_APP || who == ND_SEVERAL || (who == ND_BACKGROUND && d->background);
	bool done = who != ND_BACKGROUND || d->background;      /* asked for, and not to be had: said */

	d->who = who, d->wanted = wanted;
	if (!wanted) {
		if (d->on && d->found != 0) {
			d->host.say("off again: %ld tags found, %ld messages read", d->found, d->messages);
			d->found = d->messages = 0;
		}
		shut(d);
	} else {
		d->lost = 0;
		done = start(d);
		drop_tags(d);
		d->leaving = false;
		d->afresh = true;
		d->wanted = done;
	}
	d->poke = true;
	leave(d);
	return done;
}

bool
nd_try(struct nd *d)
{
	d->host.lock(d->host.ctx, false);
	const bool was = d->on, there = start(d);

	if (!was) {
		shut(d);
	}
	leave(d);
	return there;
}

/* back to looking, whatever tag there was */
bool
nd_again(struct nd *d)
{
	d->host.lock(d->host.ctx, false);
	drop_tags(d);
	d->afresh = true;
	d->poke = true;
	leave(d);
	return true;
}

void
nd_end(struct nd *d)
{
	d->host.lock(d->host.ctx, false);
	d->wanted = false;
	d->tell = NULL;
	shut(d);
	leave(d);
}

static int
said(struct nd *d, int e)
{
	if (e >= 0) {
		return ND_DONE;
	}
	if (e == NCI_WIRE) {
		lost(d);
		d->poke = true;
	}
	return e == NCI_WIRE || e == NCI_GONE || e == NCI_NOTHING ? ND_GONE : ND_TAG_ERROR;
}

/* the tag of this handle switched on, afresh when `afresh` and it was used; its number or, below 0, minus the error */
static int
reach(struct nd *d, const void *handle, bool afresh)
{
	const int i = which(d, handle);

	if (handle == NULL) {
		return -ND_NO_TAG;
	}
	if (i < 0) {
		return -ND_GONE;
	}
	const struct nci *c = &d->chip;
	const bool here = c->state == NCI_ACTIVE && !c->stale && nci_same_tag(&c->active, &d->tag[i]);

	/* a card with files forgets what was chosen on it only when it is switched off; the memory of the others has nothing to forget */
	if (!here || (afresh && d->used && c->active.protocol == NCI_ISO_DEP)) {
		const int e = nci_choose(&d->chip, &d->tag[i]);

		d->placed = d->used = false;
		d->chosen = -1;
		if (e != NCI_OK) {
			return -said(d, e == NCI_REFUSED || e == NCI_NONSENSE ? NCI_GONE : e);
		}
	}
	if (d->chosen != i) {
		d->chosen = i;
		d->placed = false;
		d->tag[i] = c->active;
	}
	return i;
}

int
nd_connect(struct nd *d, const void *handle, struct nd_told *info)
{
	d->host.lock(d->host.ctx, false);
	const int i = reach(d, handle, true);

	if (i >= 0 && info != NULL) {
		describe(d, (unsigned)i, info);
	}
	leave(d);
	return i < 0 ? -i : ND_DONE;
}

int
nd_disconnect(struct nd *d, const void *handle, bool until_gone)
{
	d->host.lock(d->host.ctx, false);
	const int i = which(d, handle);

	if (i >= 0 && until_gone) {
		/* looked for again at once, and this one not told of before it went */
		d->left = d->tag[i], d->left_ms = now(d);
		d->leaving = true;
		drop_tags(d);
		d->afresh = d->poke = true;
		d->rest_ms = now(d) + AGAIN_MS;
	}
	leave(d);
	return ND_DONE;
}

int
nd_present(struct nd *d, const void *handle)
{
	d->host.lock(d->host.ctx, false);
	int e = reach(d, handle, false);

	if (e >= 0) {
		e = nci_present(&d->chip) ? ND_DONE : ND_GONE;
	} else {
		e = -e;
	}
	leave(d);
	return e;
}

static int
find(struct nd *d)
{
	d->used = true;
	const int e = ndef_find(&d->chip, &d->place);

	d->placed = e == NCI_OK;
	/* a type 2 tag that said no to a block sleeps: it is woken by the next connection */
	if (e == NCI_REFUSED && d->chip.active.protocol == NCI_T2T) {
		d->chip.stale = true;
	}
	return e;
}

int
nd_check(struct nd *d, const void *handle, struct nd_ndef *n)
{
	if (n == NULL) {
		return ND_WRONG_QUESTION;
	}
	*n = (struct nd_ndef){ 0 };
	d->host.lock(d->host.ctx, false);
	int e = reach(d, handle, false);

	if (e >= 0) {
		e = find(d);
		if (e == NCI_OK) {
			/* Not to be written: this driver does not write messages, and says so before anybody tries. */
			*n = (struct nd_ndef){ .length = d->place.length, .room = d->place.room, .readable = 1, .writable = 0 };
			e = ND_DONE;
		} else {
			e = e == NCI_REFUSED ? ND_NO_MESSAGE : said(d, e);
		}
	} else {
		e = -e;
	}
	leave(d);
	return e;
}

int
nd_read(struct nd *d, const void *handle, uint8_t *to, uint32_t size, uint32_t *length)
{
	if ((to == NULL && size != 0) || length == NULL) {
		return ND_WRONG_QUESTION;
	}
	*length = 0;
	d->host.lock(d->host.ctx, false);
	int e = reach(d, handle, false);

	if (e >= 0) {
		/* on a card the message is in the file chosen last, and somebody may have chosen another since */
		e = !d->placed || d->chip.active.protocol == NCI_ISO_DEP ? find(d) : NCI_OK;
		if (e == NCI_OK) {
			e = ndef_read(&d->chip, &d->place, to, size);
		}
		if (e >= 0) {
			*length = (uint32_t)e;
			d->messages++;
			e = ND_DONE;
		} else {
			e = e == NCI_REFUSED ? ND_NO_MESSAGE : said(d, e);
		}
	} else {
		e = -e;
	}
	leave(d);
	return e;
}

int
nd_transceive(struct nd *d, const void *handle, const uint8_t *ask, uint64_t asks, uint8_t *answer, uint32_t size, uint32_t *length, double seconds)
{
	if (ask == NULL || asks == 0 || asks > 0xffff || answer == NULL || length == NULL) {
		return ND_WRONG_QUESTION;
	}
	*length = 0;
	/* nfcd's own is 5 s; never so long that a tag that went holds everybody else up */
	const unsigned ms = seconds > 10.0 ? 10000 : seconds > 0.05 ? (unsigned)(seconds * 1000.0) : 50;

	d->host.lock(d->host.ctx, false);
	int e = reach(d, handle, false);

	if (e >= 0) {
		d->used = true, d->placed = false;
		e = nci_exchange(&d->chip, ask, (unsigned)asks, answer, size, ms);
		if (e >= 0) {
			*length = (uint32_t)e;
			e = ND_DONE;
		} else {
			e = said(d, e);
		}
	} else {
		e = -e;
	}
	leave(d);
	return e;
}

int
nd_card(struct nd *d, const void *handle, uint32_t *card)
{
	static const uint8_t version[] = { 0x90, 0x60, 0, 0, 0 };       /* DESFire's own question, as ISO 7816 packs it */
	uint8_t got[64];

	if (card == NULL) {
		return ND_WRONG_QUESTION;
	}
	*card = ND_CARD_NOT_KNOWN;
	d->host.lock(d->host.ctx, false);
	int e = reach(d, handle, false);

	if (e >= 0) {
		const struct nci_tag *t = &d->tag[e];

		e = ND_DONE;
		if (t->technology == NCI_A && t->protocol == NCI_T2T) {
			/* NXP's number is the first of the seven */
			*card = t->uid_length == 7 && t->uid[0] == 4 && t->sak == 0 ? ND_CARD_ULTRALIGHT : ND_CARD_NOT_KNOWN;
		} else if (t->technology == NCI_A && t->protocol == NCI_ISO_DEP) {
			*card = ND_CARD_OTHER_ISO;
			/* a DESFire says so little of itself; only one that does is asked, for others might not like the question */
			if (t->sak == 0x20 && t->history_length == 1 && t->history[0] == 0x80) {
				d->used = true;
				const int n = nci_exchange(&d->chip, version, sizeof(version), got, sizeof(got), 1000);

				if (n >= 4 && got[n - 2] == 0x91 && got[n - 1] == 0xaf && got[0] == 4) {
					*card = (got[1] & 15) == 1 || (got[1] & 15) == 8 ? ND_CARD_DESFIRE : (got[1] & 15) == 2 ? ND_CARD_PLUS : ND_CARD_OTHER_ISO;
				} else if (n < 0) {
					e = said(d, n);
				}
			}
		}
	} else {
		e = -e;
	}
	leave(d);
	return e;
}
