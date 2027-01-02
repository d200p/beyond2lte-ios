#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 177: the Dynamic Island around the camera's hole (userspace/b2l-island.h, as it is, with a small made-up Objective-C
runtime, SpringBoard and status bar). A small island holds the hole in its right end and grows to the left, a second one stands at
its left, an open one lies below the hole; between small and open nothing jumps; the icons go left by as much as it takes and come
back; what stands at the island's right end leaves the hole free; iOS's own objects are never written to and every copy is given
back. iOS's preferences come finished: copied with a change they end the program, and unfinished ones are not applied (boot 198). Nothing is changed outside SpringBoard, with b2l_island=0, or where a method is not as known. Then the file broken in each way
that matters."""
import pathlib, re, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER = (ROOT / 'userspace/b2l-island.h').read_text(encoding='utf-8')
LIBRARY = (ROOT / 'userspace/b2l-kbd.c').read_text(encoding='utf-8')
KERNEL = (ROOT / 'xnu-overlay/bsd/dev/b2l_home_screen.c').read_text(encoding='utf-8').replace('\r\n', '\n')
assert LIBRARY.count('#include "b2l-island.h"\n') == 1 and LIBRARY.count('\t\tisland_install(args);\n') == 1
WORDS = re.search(r'island_words\[ISLAND_WORDS\] = \{ ([0-9, ]+) \};', KERNEL)[1]
CHANGE = KERNEL[KERNEL.index('#define ISLAND_WORDS'):KERNEL.index('SYSCTL_OPAQUE(_kern, OID_AUTO, b2l_island')]
SRC = r"""
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define NEAR(a, b) ((a) - (b) < 0.02 && (b) - (a) < 0.02)
#define ABOUT(a, b) ((a) - (b) < 0.34 && (b) - (a) < 0.34)      /* places are put on the pixels, a third of a point apart */
#ifndef __APPLE__
void *_NSConcreteStackBlock[32]; void *_NSConcreteGlobalBlock[32];
void _Block_object_assign(void *d, const void *s, const int f) { (void)f; *(const void **)d = s; } void _Block_object_dispose(const void *o, const int f) { (void)o; (void)f; }
#endif
typedef const char *SEL; typedef void (*IMP)(void);
struct meth { const char *name, *types; IMP imp; }; typedef struct meth *Method;
typedef struct cls { struct obj *isa_; const char *name; struct cls *up; struct meth m[16]; int n; } *Class;
struct insets { double top, left, bottom, right; };
typedef struct obj { Class isa; int kept; double v[4], c[2], alpha; struct obj *one, *two; int n, flag, laid, dirty; bool low, finished; struct obj *item[8]; const char *text; } *id;
#define Nil ((Class)0)
typedef const void *CFTypeRef; typedef const struct obj *CFArrayRef; typedef struct obj *CFMutableArrayRef; typedef long CFIndex; typedef unsigned long CFTypeID;
static const char *prog = "SpringBoard"; static const char *test_progname(void) { return prog; }
#define getprogname test_progname
static long boot_number(const char *a, const char *n, long o) { const char *p = strstr(a, n); return p ? p[strlen(n) + 1] - '0' : o; }
static char said[300]; static int lines; static void console_line(const char *l) { strcpy(said, l); lines++; }
static int32_t words[7]; static int asked, refused;
static int sysctlbyname(const char *n, void *o, size_t *os, void *v, size_t s) { NEED(!strcmp(n, "kern.b2l_island") && o && *os == 28 && !v && !s); asked++; if (refused) return -1; memcpy(o, words, 28); return 0; }
static uint64_t clock_ns = 5; static uint64_t now_ns(void) { return clock_ns; }
/* the runtime */
static struct cls made[40]; static int classes; static char names[200][120]; static int texts;
static SEL sel_registerName(const char *n) { for (int i = 0; i < texts; i++) if (!strcmp(names[i], n)) return names[i]; NEED(texts < 200); return strcpy(names[texts++], n); }
static Class cls(const char *n, Class up) { NEED(classes < 40); Class c = &made[classes++]; c->name = n; c->up = up; return c; }
static Class objc_lookUpClass(const char *n) { for (int i = 0; i < classes; i++) if (made[i].name && !strcmp(made[i].name, n)) return &made[i]; return Nil; }
static Class object_getClass(id o) { for (int i = 0; i < classes; i++) if ((Class)o == &made[i]) { char t[80]; snprintf(t, sizeof(t), "class %s", made[i].name); return objc_lookUpClass(t); } return o->isa; }
static Method class_getInstanceMethod(Class c, SEL s) { for (; c; c = c->up) for (int i = 0; i < c->n; i++) if (!strcmp(c->m[i].name, s)) return &c->m[i]; return 0; }
static IMP class_getMethodImplementation(Class c, SEL s) { Method m = c ? class_getInstanceMethod(c, s) : 0; if (!m) printf("%s has no %s\n", c ? c->name : "?", s); NEED(m); return m->imp; }
static const char *method_getTypeEncoding(Method m) { return m->types; } static IMP method_getImplementation(Method m) { return m->imp; }
static void method_setImplementation(Method m, IMP i) { m->imp = i; }
typedef const struct ivar { const char *name, *type; long at; } *Ivar; static struct ivar finished_ivar; static bool no_ivar;
static Ivar class_getInstanceVariable(Class c, const char *n) { NEED(c && !strcmp(c->name, "SBSAPreferences") && !strcmp(n, "_finalizedForApplication")); return no_ivar ? 0 : &finished_ivar; }
static const char *ivar_getTypeEncoding(Ivar v) { return v->type; } static long ivar_getOffset(Ivar v) { return v->at; }
static struct obj heap[4000]; static int objects; static id thing(Class c) { NEED(objects < 4000); id o = &heap[objects++]; memset(o, 0, sizeof(*o)); o->isa = c; o->kept = 1; o->alpha = 1; return o; }
/* CoreFoundation, as far as it is asked */
static int kCFTypeArrayCallBacks; static Class array_class, string_class;
static CFIndex CFArrayGetCount(CFArrayRef a) { return a->n; } static const void *CFArrayGetValueAtIndex(CFArrayRef a, CFIndex i) { NEED(i < a->n); return a->item[i]; }
static CFMutableArrayRef CFArrayCreateMutable(void *w, CFIndex n, void *c) { NEED(!w && c == &kCFTypeArrayCallBacks && n <= 8); return thing(array_class); }
static void CFRelease(CFTypeRef o) { id t = (id)o; NEED(t->kept > 0); if (--t->kept == 0) { for (int i = 0; i < t->n; i++) CFRelease(t->item[i]); if (t->one) CFRelease(t->one); if (t->two) CFRelease(t->two); } }
static id retain(id o) { if (o) o->kept++; return o; }
#define CFRetainForTest(o) ((void)retain(o))
static void CFArrayAppendValue(CFMutableArrayRef a, const void *o) { NEED(a->n < 8); a->item[a->n++] = retain((id)o); }
static CFTypeID CFGetTypeID(CFTypeRef o) { return ((id)o)->isa == string_class ? 7 : 1; } static CFTypeID CFStringGetTypeID(void) { return 7; }
static bool CFEqual(CFTypeRef a, CFTypeRef b) { return !strcmp(((id)a)->text, ((id)b)->text); }
static id text(const char *t) { for (int i = 0; i < objects; i++) if (heap[i].isa == string_class && !strcmp(heap[i].text, t)) return &heap[i]; id o = thing(string_class); o->text = t; return o; }
#define CFSTR(t) ((CFTypeRef)text(t))
#include "b2l-island.h"
#define ADD(who, what, how, does) do { NEED((who)->n < 16); (who)->m[(who)->n++] = (struct meth){ sel_registerName(what), how, (IMP)(does) }; } while (0)
#define CALL(type, o, n) ((type)class_getMethodImplementation(object_getClass(o), sel_registerName(n)))
/* SpringBoard's objects. A description: c its middle, v its bounds. The preferences: one the list, two the dot. */
static const double SW = 126, SH = 110.0 / 3, TOP = 14;
static struct island_size m_sensor(id s, SEL c) { (void)s; (void)c; return (struct island_size){ SW, SH }; } static struct insets m_insets(id s, SEL c) { (void)s; (void)c; return (struct insets){ TOP, TOP, TOP, TOP }; }
static id metrics; static id m_shared(id s, SEL c) { (void)s; (void)c; return metrics; }
static struct island_point d_center(id s, SEL c) { (void)c; return (struct island_point){ s->c[0], s->c[1] }; }
static struct island_rect d_bounds(id s, SEL c) { (void)c; return (struct island_rect){ s->v[0], s->v[1], s->v[2], s->v[3] }; }
static id copy_of(id s, const char *mutator, island_change change) { id o = thing(s->isa); int at = o->kept; *o = *s; o->kept = at; for (int i = 0; i < o->n; i++) retain(o->item[i]); retain(o->one); retain(o->two);
	id m = thing(objc_lookUpClass(mutator)); m->one = o; change(m); m->one = 0; m->kept = 0; return o; }
static id d_copy(id s, SEL c, island_change b) { (void)c; return copy_of(s, "SBSAContainerViewDescriptionMutator", b); } static id p_copy(id s, SEL c, island_change b) { (void)c; NEED(!s->finished /* "Attempting to copy/mutate finalized preferences." */); return copy_of(s, "SBSAPreferencesMutator", b); }
static void dm_center(id s, SEL c, struct island_point p) { (void)c; s->one->c[0] = p.x; s->one->c[1] = p.y; }
static id p_plain(id s, SEL c) { (void)c; id o = copy_of(s, "SBSAPreferencesMutator", ^(id m) { (void)m; }); o->finished = false; return o; }
static id p_shapes(id s, SEL c) { (void)c; return s->one; } static id p_dot(id s, SEL c) { (void)c; return s->two; }
static void pm_shapes(id s, SEL c, id a) { (void)c; retain(a); CFRelease(s->one->one); s->one->one = a; } static void pm_dot(id s, SEL c, id a) { (void)c; retain(a); if (s->one->two) CFRelease(s->one->two); s->one->two = a; }
static struct { double x, y, w, h; } got[8]; static int got_n, updates; static double dot_x, dot_y; static id got_preferences;
static void v_update(id s, SEL c, id p, id controllers, id context) { NEED(!strncmp(c, "_handleContainer", 16) && controllers == s && context == s); updates++; got_preferences = p; got_n = 0; if (!p) return; NEED(p->finished /* "Preferences must be finalized before being applied" */);
	for (int i = 0; i < p->one->n; i++) { id d = p->one->item[i]; NEED(d->kept > 0); got[i].x = d->c[0]; got[i].y = d->c[1]; got[i].w = d->v[2]; got[i].h = d->v[3]; got_n++; } if (p->two) { dot_x = p->two->c[0]; dot_y = p->two->c[1]; } }
static id e_trailing(id s, SEL c) { (void)c; return s->one; } static struct island_rect laid_at; static int laid; static void e_layout(id s, SEL c, id v, id t, struct island_rect f, bool a) { (void)s; (void)c; (void)v; (void)t; NEED(a); laid_at = f; laid++; }
/* the status bar: one its region; the region: one its view, c its offset, flag offsetable */
static id r_init(id s, SEL c, id n) { (void)c; s->two = n; return s; } static void r_may(id s, SEL c, bool y) { (void)c; s->flag = y; if (y && !s->one) s->one = thing(objc_lookUpClass("UIView")); } static bool r_mays(id s, SEL c) { (void)c; return s->flag; }
static int moves; static void r_move(id s, SEL c, struct island_offset o) { (void)c; NEED(s->flag); s->c[0] = o.across; s->c[1] = o.down; moves++; } static struct island_offset r_moved(id s, SEL c) { (void)c; return (struct island_offset){ s->c[0], s->c[1] }; }
static id r_view(id s, SEL c) { (void)c; return s->one; }
static struct island_rect u_rect(id s, SEL c) { (void)c; return (struct island_rect){ s->v[0], s->v[1], s->v[2], s->v[3] }; } static double u_alpha(id s, SEL c) { (void)c; return s->alpha; } static void u_fade(id s, SEL c, double a) { (void)c; s->alpha = a; }
static int within, animated, still; static void u_dirty(id s, SEL c) { (void)c; s->dirty++; } static void u_lay(id s, SEL c) { (void)c; s->laid++; animated += within == 1; still += within == 2; }
static id b_region(id s, SEL c, id n) { (void)c; NEED(CFEqual(n, CFSTR("trailing"))); return s->one; }
static struct island_rect avoided; static int avoids; static id avoid_settings; static unsigned long avoid_options; static id patch, a_shape, switcher, drawn_on; static struct island_rect s_handle(id o, SEL c, long role, id layout) { (void)o; (void)c; NEED(role == 1 && layout == a_shape); return (struct island_rect){ 158.5, 0, 76, 54 }; } static struct island_drawn drawn; static bool painted(void) { NEED(drawn.style >= 0 && drawn.style <= 3); return drawn.style != 1 || drawn.flag || drawn.cloning != 0; } static void g_drawn(id o, SEL c, struct island_drawn how) { (void)c; drawn_on = o; drawn = how; }
static bool c_inside(id s, SEL c, struct island_point at, id e) { (void)c; NEED(!e); return at.x >= 0 && at.x < s->v[2] && at.y >= 0 && at.y < s->v[3]; } static id c_shown(id s, SEL c) { (void)c; return s->one; } static id container;
/* a shape stands with its middle at c in the view around it (two), its own places begin at v[0], v[1]; iOS takes more than the shape: 12 points at its sides, all to the edge above */
static bool c_wide(id s, SEL c, struct island_point at, id e) { at.x -= s->v[0]; return c_inside(s, c, (struct island_point){ at.x < 0 && at.x >= -12 ? 0 : at.x >= s->v[2] && at.x < s->v[2] + 12 ? s->v[2] - 1 : at.x, at.y < 0 && at.y > -10 ? 0 : at.y }, e); }
static id u_around(id s, SEL c) { (void)c; return s->two; }
static struct island_point u_there(id s, SEL c, struct island_point at, id to) { (void)c; NEED(to && to == s->two); return (struct island_point){ at.x - s->v[0] - s->v[2] / 2 + s->c[0], at.y - s->v[1] - s->v[3] / 2 + s->c[1] }; }
static void b_avoid(id s, SEL c, struct island_rect f, id st, unsigned long o) { (void)s; (void)c; avoided = f; avoid_settings = st; avoid_options = o; avoids++; }
static void a_try(id s, SEL c, id st, bool cur, island_block b, id done) { (void)s; (void)c; NEED(st && cur && !done); within = 1; b(); within = 0; } static void u_without(id s, SEL c, island_block b) { (void)s; (void)c; within = 2; b(); within = 0; }
#define PLACE "{CGRect={CGPoint=dd}{CGSize=dd}}"
static id controller, element, bar, region; static struct meth before[5]; static Method hooked[5];
static void world(void)
{
	memset(made, 0, sizeof(made)); classes = objects = lines = updates = laid = moves = avoids = animated = still = within = asked = refused = 0; said[0] = 0; clock_ns += 5000000000ull; memset(&island_iphone, 0, sizeof(island_iphone));
	Class o = cls("NSObject", 0); array_class = cls("array", o); string_class = cls("string", o);
	Class m = cls("SBUISystemApertureLayoutMetrics", o), mm = cls("class SBUISystemApertureLayoutMetrics", o); ADD(m, "sensorRegionSize", "{CGSize=dd}16@0:8", m_sensor); ADD(m, "minimumScreenEdgeInsets", "{NSDirectionalEdgeInsets=dddd}16@0:8", m_insets); ADD(mm, "sharedInstanceForEmbeddedDisplay", "@16@0:8", m_shared); metrics = thing(m);
	Class v = cls("SBSystemApertureViewController", o); ADD(v, "_handleContainerAndElementUpdatesFromPreferences:orderedElementViewControllers:context:", "v40@0:8@16@24@32", v_update); controller = thing(v);
	Class p = cls("SBSAPreferences", o); ADD(p, "containerViewDescriptions", "@16@0:8", p_shapes); ADD(p, "indicatorContainerViewDescription", "@16@0:8", p_dot); ADD(p, "copyWithBlock:", "@24@0:8@?16", p_copy); ADD(p, "copy", "@16@0:8", p_plain); finished_ivar = (struct ivar){ "_finalizedForApplication", "B", offsetof(struct obj, finished) }; no_ivar = false;
	Class pm = cls("SBSAPreferencesMutator", o); ADD(pm, "setContainerViewDescriptions:", "v24@0:8@16", pm_shapes); ADD(pm, "setIndicatorContainerViewDescription:", "v24@0:8@16", pm_dot);
	Class d = cls("SBSAViewDescription", o); ADD(d, "copyWithBlock:", "@24@0:8@?16", d_copy); ADD(d, "center", "{CGPoint=dd}16@0:8", d_center); ADD(d, "bounds", PLACE "16@0:8", d_bounds); cls("SBSAContainerViewDescription", d);
	Class dm = cls("SBSAViewDescriptionMutator", o); ADD(dm, "setCenter:", "v32@0:8{CGPoint=dd}16", dm_center); cls("SBSAContainerViewDescriptionMutator", dm);
	Class u = cls("UIView", o), um = cls("class UIView", o); ADD(u, "bounds", PLACE "16@0:8", u_rect); ADD(u, "frame", PLACE "16@0:8", u_rect); ADD(u, "alpha", "d16@0:8", u_alpha); ADD(u, "setAlpha:", "v24@0:8d16", u_fade); ADD(u, "setNeedsLayout", "v16@0:8", u_dirty); ADD(u, "layoutIfNeeded", "v16@0:8", u_lay); ADD(um, "performWithoutAnimation:", "v24@0:8@?16", u_without);
	ADD(u, "superview", "@16@0:8", u_around); ADD(u, "convertPoint:toView:", "{CGPoint=dd}40@0:8{CGPoint=dd}16@32", u_there);
	cls("BSAnimationSettings", o); Class am = cls("class BSAnimationSettings", o); ADD(am, "tryAnimatingWithSettings:fromCurrentState:actions:completion:", "v44@0:8@16B24@?28@?36", a_try);
	Class e = cls("SAUIElementView", u); ADD(e, "trailingTransformView", "@16@0:8", e_trailing); ADD(e, "_layoutProvidedView:transformView:frame:animated:", "v68@0:8@16@24" PLACE "32B64", e_layout); element = thing(e); element->one = thing(u);
	Class r = cls("STUIStatusBarRegion", o); ADD(r, "initWithIdentifier:", "@24@0:8@16", r_init); ADD(r, "setOffsetable:", "v20@0:8B16", r_may); ADD(r, "offsetable", "B16@0:8", r_mays); ADD(r, "setOffset:", "v32@0:8{UIOffset=dd}16", r_move); ADD(r, "offset", "{UIOffset=dd}16@0:8", r_moved); ADD(r, "contentView", "@16@0:8", r_view);
	Class g = cls("_SBSystemApertureGainMapView", u); ADD(g, "setRenderingConfiguration:", "v40@0:8{SBSystemApertureContainerRenderingConfiguration=qqB}16", g_drawn); patch = thing(cls("_SBSystemApertureMagiciansCurtainView", g)); a_shape = thing(g);
	Class sw = cls("SBSwitcherController", o); ADD(sw, "statusBarAvoidanceFrameForLayoutRole:layoutState:", PLACE "32@0:8q16@24", s_handle); switcher = thing(sw);
	Class cv = cls("SBSystemApertureContainerView", u); ADD(cv, "pointInside:withEvent:", "B40@0:8{CGPoint=dd}16@32", c_inside); ADD(cv, "elementViewController", "@16@0:8", c_shown); container = thing(cv); container->v[2] = 44; container->v[3] = 36.7; container->two = thing(u); container->c[0] = 250; container->c[1] = 24.3;
	Class b = cls("STUIStatusBar", u); ADD(b, "regionWithIdentifier:", "@24@0:8@16", b_region); ADD(b, "setAvoidanceFrame:animationSettings:options:", "v64@0:8" PLACE "16@48Q56", b_avoid); bar = thing(b); bar->v[2] = 393; bar->v[3] = 54;
	Method all[5] = { &m->m[0], &v->m[0], &e->m[1], &r->m[0], &b->m[1] }; for (int i = 0; i < 5; i++) { hooked[i] = all[i]; before[i] = *all[i]; }
}
static bool untouched(void) { for (int i = 0; i < 5; i++) if (hooked[i]->imp != before[i].imp) return false; return true; }
static id shape(double x, double y, double w, double h) { id d = thing(objc_lookUpClass("SBSAContainerViewDescription")); d->c[0] = x; d->c[1] = y; d->v[2] = w; d->v[3] = h; return d; }
static id preferences(int n, const double (*s)[4], bool dot) { id p = thing(objc_lookUpClass("SBSAPreferences")); p->finished = true; p->one = thing(array_class); for (int i = 0; i < n; i++) p->one->item[p->one->n++] = shape(s[i][0], s[i][1], s[i][2], s[i][3]); if (dot) p->two = shape(196.5, 32.33, 6, 6); return p; }
static void update(id p) { CALL(void (*)(id, SEL, id, id, id), controller, "_handleContainerAndElementUpdatesFromPreferences:orderedElementViewControllers:context:")(controller, sel_registerName("_handleContainerAndElementUpdatesFromPreferences:orderedElementViewControllers:context:"), p, controller, controller); }
static void avoid(double x, double y, double w, double h, id st, unsigned long o) { CALL(void (*)(id, SEL, struct island_rect, id, unsigned long), bar, "setAvoidanceFrame:animationSettings:options:")(bar, sel_registerName("setAvoidanceFrame:animationSettings:options:"), (struct island_rect){ x, y, w, h }, st, o); }
static id new_region(const char *n) { id r = thing(objc_lookUpClass("STUIStatusBarRegion")); return CALL(id (*)(id, SEL, id), r, "initWithIdentifier:")(r, sel_registerName("initWithIdentifier:"), text(n)); }
static bool holds(double x, double y, double w, double h) { const double r = h / 2, a = x - w / 2 + r, b = x + w / 2 - r, hx = words[1] / 10., hy = words[2] / 10., nx = hx < a ? a : hx > b ? b : hx, dx = hx - nx, dy = hy - y, room = r - words[3] / 20.; return room > 0 && dx * dx + dy * dy <= room * room; }
#undef CFSTR
#define PREFS(n, dot, ...) preferences(n, (const double[][4]){ __VA_ARGS__ }, dot)
/* the kernel's side */
@CHANGE@
int main(void)
{
	static const int32_t usual[7] = { @WORDS@ }; int32_t k[7]; struct island_set set; memcpy(&set, usual, sizeof(set)); NEED(sizeof(set) == sizeof(usual) && set.on == 1 && island_set_is_well(&set));
	NEED(b2l_island_change("", k) == 7 && !memcmp(k, usual, 28)); NEED(b2l_island_change("off", k) == 7 && k[0] == 0 && k[1] == usual[1]); NEED(b2l_island_change("on", k) == 7 && !memcmp(k, usual, 28));
	NEED(b2l_island_change("3550 250", k) == 7 && k[1] == 3550 && k[2] == 250 && k[3] == usual[3]); NEED(b2l_island_change("1 2 3 4 5 6", k) == 7 && k[6] == 6 && k[0] == 1); NEED(b2l_island_change("1 2 3 4 5 6 7", k) < 0 && b2l_island_change("9 x", k) < 0 && b2l_island_change("4001", k) < 0 && b2l_island_change("-3", k) < 0 && b2l_island_change("", k) == 7 && k[1] == 1);
	/* nobody else, and only what is known */
	memcpy(words, usual, 28);
	world(); prog = "Preferences"; island_install(""); NEED(untouched() && !lines); prog = "SpringBoard"; island_install("b2l_island=0"); NEED(untouched() && !lines);
	static const char *const other[] = { "SBUISystemApertureLayoutMetrics", "SBSystemApertureViewController", "SAUIElementView", "STUIStatusBarRegion", "STUIStatusBar", "SBSAPreferences", "SBSAPreferencesMutator", "SBSAViewDescription", "SBSAViewDescriptionMutator" };
	for (unsigned i = 0; i < 9; i++) { world(); Class c = objc_lookUpClass(other[i]); for (int j = 0; j < c->n; j++) { const char *t = c->m[j].types; c->m[j].types = "v16@0:8"; island_install(""); NEED(untouched() && lines == j + 1 && strstr(said, other[i]) && strstr(said, "not as known")); c->m[j].types = t; }
		world(); c = objc_lookUpClass(other[i]); c->name = "gone"; island_install(""); NEED(untouched() && lines == 1); }
	/* what a black shape is asked and has from its parents */
	for (int i = 0; i < 3; i++) { world(); Method m = class_getInstanceMethod(objc_lookUpClass("UIView"), ((const char *const[]){ "superview", "convertPoint:toView:", "bounds" })[i]); m->types = "v16@0:8"; island_install(""); NEED(untouched() && lines == 1 && strstr(said, "SBSystemApertureContainerView") && strstr(said, m->name)); }
	world(); no_ivar = true; island_install(""); NEED(untouched() && lines == 1 && strstr(said, "finished")); world(); finished_ivar.type = "i"; island_install(""); NEED(untouched() && lines == 1); world(); finished_ivar.at = 0; island_install(""); NEED(untouched() && lines == 1);
	world(); island_install(""); NEED(!untouched() && lines == 1 && strstr(said, "around the camera's hole"));
	/* on the display's pixels, both edges, wherever the hole is said to be */
	for (double w = 40; w < 300; w += 1 / 3.) for (double m = 20; m < 360; m += 7.13) { const double a = (island_on_pixels(m, w) - w / 2) * 3, by = island_on_pixels(m, w) - m; NEED(NEAR(a, (double)(long)(a < 0 ? a - 0.5 : a + 0.5)) && by < 0.17 && by > -0.17); }
	NEED(NEAR((island_on_pixels(-10.3, 5) - 2.5) * 3, -38));
	/* how wide the part without glass is */
	struct island_size z = CALL(island_size_fn, metrics, "sensorRegionSize")(metrics, "sensorRegionSize"); NEED(NEAR(z.width, usual[4] / 10.) && NEAR(z.height, SH));
	/* one small island: the hole in its right end, whatever its width; iOS's own objects as they were */
	for (double w = 62; w < 260; w += 7) { id p = PREFS(1, true, { 196.5, TOP + SH / 2, w, SH }); update(p); NEED(got_preferences != p && got_n == 1 && holds(got[0].x, got[0].y, w, SH) && ABOUT(got[0].x + w / 2, usual[1] / 10. + SH / 2) && ABOUT(got[0].y, usual[2] / 10.) && got[0].w == w && got[0].h == SH);
		NEED(ABOUT(dot_x, usual[6] / 10.) && ABOUT(dot_y, usual[2] / 10.) && p->one->item[0]->c[0] == 196.5 && p->two->c[0] == 196.5 && p->kept == 1 && p->one->kept == 1 && p->one->item[0]->kept == 1 && p->two->kept == 1 && got_preferences->kept == 0 && got_preferences->one->kept == 0 && got_preferences->one->item[0]->kept == 0 && got_preferences->two->kept == 0); if (objects > 3000) { world(); island_install(""); } }
	NEED(strstr(said, "B2L SB ISLAND: ") && strstr(said, " at 196,32 -> ") && said[strlen(said) - 1] == '\n');
	/* two: the small round one at the other side of the pill, as far from it as iOS had it, and away from the hole; in any order */
	for (int turn = 0; turn < 2; turn++) { id p = turn ? PREFS(2, false, { 279.33, TOP + SH / 2, SH, SH }, { 178, TOP + SH / 2, 150, SH }) : PREFS(2, false, { 178, TOP + SH / 2, 150, SH }, { 279.33, TOP + SH / 2, SH, SH }); update(p); const int a = turn, b = 1 - turn;
		NEED(got_n == 2 && holds(got[a].x, got[a].y, 150, SH) && got[b].x < got[a].x && ABOUT(got[a].x - 75 - (got[b].x + SH / 2), 279.33 - SH / 2 - 253) && got[b].x + SH / 2 < usual[1] / 10. - usual[3] / 20. && ABOUT(got[b].y, got[a].y)); }
	/* open: below the hole, where iOS has it from side to side */
	{ id p = PREFS(1, false, { 196.5, TOP + 80, 371, 160 }); update(p); NEED(ABOUT(got[0].x, 196.5) && got[0].y - 80 >= usual[2] / 10. + usual[3] / 20. + 4 && got[0].y - 80 < 60); }
	{ id p = PREFS(2, false, { 196.5, TOP + 80, 371, 160 }, { 196.5, TOP + SH / 2, 44, SH }); update(p); NEED(ABOUT(got[0].x, 196.5) && holds(got[1].x, got[1].y, 44, SH)); }
	/* from one to the other nothing jumps; iOS's own swing (4 points lower) is kept */
	{ double lx = 0, ly = 0; for (double h = 30; h <= 180; h += 0.5) { world(); island_install(""); const double w = 150 + (h > 40 ? (h - 40) * 1.6 : 0); id p = PREFS(1, false, { 196.5, TOP + h / 2, w > 371 ? 371 : w, h }), q = PREFS(1, false, { 196.5, TOP + h / 2 + 4, w > 371 ? 371 : w, h }); update(p); const double x = got[0].x, y = got[0].y; update(q); NEED(ABOUT(got[0].y, y + 4) && ABOUT(got[0].x, x)); if (h > 30) NEED(x - lx < 4 && lx - x < 4 && y - ly < 2 && ly - y < 2); lx = x; ly = y; } }
	world(); island_install("");
	/* none, more than ever were, nobody: as iOS has it */
	{ id p = PREFS(0, true, { 0, 0, 0, 0 }); update(p); NEED(got_preferences == p); update(0); NEED(got_preferences == 0 && updates == 2); }
	/* what stands at its right end */
	id other_view = thing(objc_lookUpClass("UIView")); element->v[2] = 150; element->v[3] = SH;
	void (*lay)(id, SEL, id, id, struct island_rect, bool) = CALL(void (*)(id, SEL, id, id, struct island_rect, bool), element, "_layoutProvidedView:transformView:frame:animated:");
	lay(element, "l", other_view, element->one, (struct island_rect){ 110, 8, 30, 20 }, true); NEED(NEAR(laid_at.x, 110 - usual[5] / 10.) && laid_at.y == 8 && laid_at.width == 30 && laid_at.height == 20 && laid == 1);
	NEED(laid_at.x + 30 < 150 - SH / 2 - usual[3] / 20.);          /* clear of the hole */
	lay(element, "l", other_view, other_view, (struct island_rect){ 9, 8, 30, 20 }, true); NEED(laid_at.x == 9); lay(element, "l", 0, 0, (struct island_rect){ 9, 8, 30, 20 }, true); NEED(laid_at.x == 9);
	element->v[3] = 160; lay(element, "l", other_view, element->one, (struct island_rect){ 300, 8, 30, 20 }, true); NEED(laid_at.x == 300);
	/* the status bar: only the icons' region may be moved */
	NEED(!new_region("leading")->flag && !new_region("systemUpdates")->flag); region = new_region("trailing"); NEED(region->flag && region->one); bar->one = region; region->one->v[0] = 259; region->one->v[2] = 78; region->one->v[3] = SH;
	id spring = thing(objc_lookUpClass("NSObject")); const double rest = usual[4] / 10., end = usual[1] / 10. + SH / 2;
	avoid(196.5 - rest / 2, TOP, rest, SH, 0, 3); NEED(avoids == 1 && NEAR(avoided.x, 133.5) && avoided.y == TOP && avoided.width == SW && avoided.height == SH && avoid_options == 3 && !moves);     /* at rest: laid out as an iPhone's */
	avoid(121.5, TOP, 150, SH, spring, 0); NEED(moves == 1 && animated == 1 && !still && region->one->dirty == 1 && avoid_settings == spring && NEAR(avoided.x, 133.5) && avoided.width == SW && region->c[1] == 0); NEED(NEAR(337 + region->c[0], end - 150 - 8) && region->one->alpha == 1);
	avoid(121.5, TOP, 150, SH, spring, 0); NEED(moves == 1 && animated == 1);      /* twice the same: nothing */
	avoid(96.5, TOP, 200, SH, 0, 0); NEED(moves == 2 && still == 1 && region->one->alpha == 1 && NEAR(337 + region->c[0], end - 208)); avoid(86.5, TOP, 220, SH, spring, 2); NEED(moves == 3 && animated == 1 && still == 1 && region->one->alpha == 0 && bar->laid == 3);
	avoid(11, TOP, 371, 160, spring, 0); NEED(moves == 4 && region->c[0] == 0 && region->one->alpha == 1 && animated == 2 && avoided.width == SW);  /* open, below the hole: nothing to make room for */
	avoid(121.5, TOP, 150, SH, spring, 0); NEED(region->c[0] < -100); avoid(196.5 - rest / 2, TOP, rest, SH, spring, 0); NEED(region->c[0] == 0 && region->one->alpha == 1);       /* gone: back */
	avoid(121.5, TOP, 150, SH, spring, 0); NEED(region->c[0] < -100); avoid(1e300 * 1e10, 1e300 * 1e10, 0, 0, spring, 0); NEED(region->c[0] == 0 && avoided.width == 0);      /* nothing to avoid: iOS's own word, and back */
	avoid(121.5, TOP, 150, SH, spring, 0); bar->v[2] = 852; avoid(700, 100, SH, 150, spring, 0); NEED(region->c[0] == 0 && avoided.x == 700 && avoided.width == SH); bar->v[2] = 393;        /* on its side */
	/* the black patch in the middle is never drawn; the shapes are, as iOS says */
	{ const struct island_drawn black = { 2, 1, true }; island_curtain_fn draw = CALL(island_curtain_fn, patch, "setRenderingConfiguration:");
	  draw(patch, "setRenderingConfiguration:", black); NEED(drawn_on == patch && !painted()); draw(a_shape, "setRenderingConfiguration:", black); NEED(drawn_on == a_shape && drawn.style == 2 && drawn.cloning == 1 && drawn.flag);
	  words[0] = 0; clock_ns += 1100000000ull; draw(patch, "setRenderingConfiguration:", black); NEED(drawn_on == patch && drawn.style == 2 && drawn.flag); words[0] = 1; clock_ns += 1100000000ull; draw(patch, "setRenderingConfiguration:", black); NEED(!painted()); asked = 1; }
	/* over an app no room for an iPad's handle: nothing at all, which put together with the island leaves the island */
	{ island_handle_fn handle = CALL(island_handle_fn, switcher, "statusBarAvoidanceFrameForLayoutRole:layoutState:"); struct island_rect h = handle(switcher, "s", 1, a_shape); NEED(h.x > 1e300 && h.y > 1e300 && h.width == 0 && h.height == 0);
	  words[0] = 0; clock_ns += 1100000000ull; h = handle(switcher, "s", 1, a_shape); NEED(h.x == 158.5 && h.width == 76 && h.height == 54); words[0] = 1; clock_ns += 1100000000ull; h = handle(switcher, "s", 1, a_shape); NEED(h.width == 0); asked = 1; }
	/* an empty one takes no touch (the pull for Control Centre begins there); one that shows something does, as iOS says */
	{ island_touch_fn in = CALL(island_touch_fn, container, "pointInside:withEvent:"); const struct island_point on_it = { 20, 20 }, beside = { 60, 20 };
	  NEED(!in(container, "p", on_it, 0) && !in(container, "p", beside, 0)); container->c[0] = 350.3; NEED(!in(container, "p", on_it, 0)); container->c[0] = 250;
	  words[0] = 0; clock_ns += 1100000000ull; NEED(in(container, "p", on_it, 0)); words[0] = 1; clock_ns += 1100000000ull; NEED(!in(container, "p", on_it, 0));
	  /* a small one that shows something takes none at its end around the hole, where it stands by now, and all the others as iOS says; the second one at its left all of them */
	  Method m = class_getInstanceMethod(container->isa, "pointInside:withEvent:"); NEED(m->imp == (IMP)island_touch && island_touch_original == c_inside); island_touch_original = c_wide; container->one = a_shape;
	  const double from = usual[1] / 10. + SH / 2 - usual[4] / 10.; NEED(from < usual[1] / 10. - usual[3] / 20. && from > usual[1] / 10. - usual[3] / 20. - 12);
	  for (int own = 0; own < 2; own++) for (double w = 52; w < 250; w += 9.3) for (double high = SH; high < 46; high += 7.3) {
		id p = PREFS(2, false, { 178, TOP + high / 2, w, high }, { 178 + w / 2 + 8 + SH / 2, TOP + SH / 2, SH, SH }); update(p); int takes = 0, leaves = 0;
		for (int k = 0; k < 2; k++) { container->c[0] = got[k].x; container->c[1] = got[k].y; container->v[2] = got[k].w; container->v[3] = got[k].h; container->v[0] = own ? 7 : 0;
			for (double x = -11; x < got[k].w + 11; x += 1.7) for (double y = -9; y < 30; y += 13) { const double there = got[k].x - got[k].w / 2 + x;
				const bool is = in(container, "p", (struct island_point){ x + container->v[0], y }, 0); NEED(is == (there < from) && (k == 0 || is)); if (is) takes++; else leaves++; } }
		NEED(takes > 0 && leaves > 0); }
	  container->v[0] = 0;
	  /* an open one, below the hole, and one on its way there, all of them; off, all of them */
	  for (double high = 45; high < 170; high += 9) { container->c[0] = 196.5; container->c[1] = 46 + high / 2; container->v[2] = 371; container->v[3] = high; for (double x = 1; x < 371; x += 10) NEED(in(container, "p", (struct island_point){ x, 20 }, 0)); }
	  container->c[0] = usual[1] / 10. + SH / 2 - 75; container->c[1] = 24.3; container->v[2] = 150; container->v[3] = SH; NEED(!in(container, "p", (struct island_point){ 140, 20 }, 0) && in(container, "p", (struct island_point){ 90, 20 }, 0));
	  words[0] = 0; clock_ns += 1100000000ull; NEED(in(container, "p", (struct island_point){ 140, 20 }, 0)); words[0] = 1; clock_ns += 1100000000ull; NEED(!in(container, "p", (struct island_point){ 140, 20 }, 0));
	  /* iOS's own measures not known yet: as iOS says; asked for now: known */
	  { const struct island_iphone i = island_iphone; const id its = metrics; memset(&island_iphone, 0, sizeof(island_iphone)); metrics = 0; NEED(in(container, "p", (struct island_point){ 140, 20 }, 0)); metrics = its; NEED(!in(container, "p", (struct island_point){ 140, 20 }, 0)); island_iphone = i; }
	  island_touch_original = c_inside; container->one = 0; asked = 1; }
	region->flag = 0; const int m = moves; avoid(121.5, TOP, 150, SH, spring, 0); NEED(moves == m); region->flag = 1; bar->one = 0; avoid(121.5, TOP, 150, SH, spring, 0); NEED(moves == m); bar->one = region;
	/* the kernel is asked once a second; off, or not to be believed: iOS's own, and the icons back */
	avoid(121.5, TOP, 150, SH, spring, 0); NEED(region->c[0] < -100 && asked == 1); words[0] = 0; avoid(121.5, TOP, 150, SH, spring, 0); NEED(asked == 1); clock_ns += 1100000000ull; avoid(121.5, TOP, 150, SH, spring, 0); NEED(asked == 2 && region->c[0] == 0 && avoided.x == 121.5 && avoided.width == 150);
	z = CALL(island_size_fn, metrics, "sensorRegionSize")(metrics, "sensorRegionSize"); NEED(z.width == SW); { id p = PREFS(1, true, { 196.5, TOP + SH / 2, 150, SH }); update(p); NEED(got_preferences == p); } element->v[3] = SH; lay(element, "l", other_view, element->one, (struct island_rect){ 110, 8, 30, 20 }, true); NEED(laid_at.x == 110);
	words[0] = 1; words[1] = 0; clock_ns += 1100000000ull; { id p = PREFS(1, true, { 196.5, TOP + SH / 2, 150, SH }); update(p); NEED(got_preferences == p); } words[1] = usual[1]; refused = 1; clock_ns += 1100000000ull; { id p = PREFS(1, true, { 196.5, TOP + SH / 2, 150, SH }); update(p); NEED(got_preferences == p); }
	refused = 0; clock_ns += 1100000000ull; metrics = 0; memset(&island_iphone, 0, sizeof(island_iphone)); { id p = PREFS(1, true, { 196.5, TOP + SH / 2, 150, SH }); update(p); NEED(got_preferences == p); } avoid(121.5, TOP, 150, SH, spring, 0); NEED(avoided.width == 150);  /* before its measures are there */
	puts("the island around the hole: ok"); return 0;
}
""".replace('@CHANGE@', CHANGE).replace('@WORDS@', WORDS)


def run(header):
    with tempfile.TemporaryDirectory() as d:
        d = pathlib.Path(d)
        (d / 'b2l-island.h').write_text(header, encoding='utf-8')
        (d / 't.c').write_text(SRC, encoding='utf-8')
        subprocess.run(['clang', '-std=c11', '-O1', '-Wall', '-fblocks', '-Wno-unused-function', '-I', str(d), str(d / 't.c'), '-o', str(d / 't')], check=True)
        return subprocess.run([str(d / 't')], capture_output=True, text=True, timeout=60)


r = run(HEADER)
assert r.returncode == 0, r.stdout + r.stderr
print(r.stdout.strip())
for old, new in [
    ('s->x / 10.0 + i->sensor.height / 2;', 's->x / 10.0;'),
    ('b[k].width > b[first].width', 'b[k].width < b[first].width'),
    ('(is - (b[k].x - was))', '(is + (b[k].x - was))'),
    (' + s->across / 20.0 + ISLAND_BELOW;', ';'),
    (' - i->top;\n', ';\n'),
    ('#define ISLAND_OPEN 40.0', '#define ISLAND_OPEN 1.0'),
    ('\n\t\t\tCFRelease((CFTypeRef)one);\n', '\n'),
    ('\tCFRelease(moved);\n\tif (moved_dot', '\tif (moved_dot'),
    ('\tif (moved != NULL) {\n\t\tCFRelease((CFTypeRef)moved);\n\t}\n', ''),
    ('around == ISLAND_GET(id, self, "trailingTransformView")', 'true'),
    ('frame.x -= s->clear', 'frame.x += s->clear'),
    ('CFSTR("trailing"))) {\n\t\tISLAND_ASK', 'CFSTR("leading"))) {\n\t\tISLAND_ASK'),
    ('(icons_to - left) * (1 - island_open(shown->height, i))', '(icons_to - left)'),
    ('icons_from - by >= ISLAND_CLOCK', 'true'),
    ('if (is == -by && seen', 'if (false && seen'),
    ('(options & 2) != 0 || ', ''),
    ('width > 300 && width < 500', 'true'),
    ('\tif (known) {\n\t\tisland_shift(', '\tif (known && shown.width > 0) {\n\t\tisland_shift('),
    ('!= 0 || boot_number(args, "b2l_island", 1) == 0', '!= 0'),
    ('strcmp(method_getTypeEncoding(m), types) != 0', 'false'),
    ('&& island_set_is_well(&new_one)) {', ') {'),
    ('t - looked >= 1000000000ull', 'true'),
    ('size.width = s->sensor / 10.0;', ''),
    ('const bool *)(const void *)preferences + island_finished);', 'const bool *)(const void *)made + island_finished);'),
    ('plain = ISLAND_GET(id, preferences, "copy");', 'plain = preferences; CFRetainForTest(plain);'),
    ('\t\tCFRelease((CFTypeRef)plain);\n', ''),
    ('finished == NULL || ', ''),
    ('strcmp(ivar_getTypeEncoding(finished), "B") != 0 || ', ''),
    (' || ivar_getOffset(finished) <= 0', ''),
    ('(edge < 0 ? edge - 0.5 : edge + 0.5)', '(edge)'),
    ('object_getClass(self) == island_curtain_class && island_now()->on', 'false'),
    ('object_getClass(self) == island_curtain_class && ', ''),
    ('island_curtain_class && island_now()->on', 'island_curtain_class'),
    ('how = (struct island_drawn){ 1, 0, false };', 'how.style = 1;'),
    ('how = (struct island_drawn){ 1, 0, false };', 'how = (struct island_drawn){ 0, 0, false };'),
    ('if (s->on && ISLAND_GET(id, self, "elementViewController") == NULL)', 'if (false)'),
    ('if (s->on && ISLAND_GET(id, self, "elementViewController") == NULL)', 'if (ISLAND_GET(id, self, "elementViewController") == NULL)'),
    ('if (s->on && ISLAND_GET(id, self, "elementViewController") == NULL)', 'if (s->on)'),
    ('if (s->on && island_known() && island_at_hole(', 'if (false && island_at_hole('),
    ('if (s->on && island_known() && island_at_hole(', 'if (island_known() && island_at_hole('),
    ('if (s->on && island_known() && island_at_hole(', 'if (s->on && island_at_hole('),
    ('return island_open(height, i) == 0 && x >=', 'return x >='),
    ('return island_open(height, i) == 0 && x >=', 'return island_open(height, i) < 1 && x >='),
    ('x >= island_end(s, i) - s->sensor / 10.0;', 'x >= island_end(s, i) - 2 * s->sensor / 10.0;'),
    ('x >= island_end(s, i) - s->sensor / 10.0;', 'x >= island_end(s, i);'),
    ('at, ISLAND_GET(id, self, "superview")).x)', 'at, ISLAND_GET(id, self, "superview")).y)'),
    ('at, ISLAND_GET(id, self, "superview")).x)', 'at, ISLAND_GET(id, self, "superview")).x * 0 + at.x + 250)'),
    ('\t\t{ "SBSystemApertureContainerView", "superview", "@16@0:8" },\n', ''),
    ('\t\t{ "SBSystemApertureContainerView", "convertPoint:toView:", "{CGPoint=dd}40@0:8{CGPoint=dd}16@32" },\n', ''),
    ('return island_now()->on ? (struct island_rect){ __builtin_inf()', 'return false ? (struct island_rect){ __builtin_inf()'),
    ('return island_now()->on ? (struct island_rect){ __builtin_inf()', 'return true ? (struct island_rect){ __builtin_inf()'),
]:
    assert HEADER.count(old) == 1, (HEADER.count(old), old)
    r = run(HEADER.replace(old, new))
    assert r.returncode != 0, 'not noticed: ' + old
print('the island, broken in each way that matters: noticed')
