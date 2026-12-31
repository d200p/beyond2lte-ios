/* SPDX-License-Identifier: BSD-2-Clause
 *
 * S10 port, round 176: what a process has its memory for, by the tag whoever took it gave (mach/vm_statistics.h).
 *
 * "B2L MEM" says how much is its own and how much the drivers mapped. Of the widgets' program 271 MB were its own in the quiet
 * hours of boot 190, over the 241 it may have, and whether they are blocks of malloc -- our Metal keeps what it translated there --,
 * pictures, or pages of a library cannot be told from that. Said when a process goes over its limit (patches/0111) and by the
 * console's "memory NAME".
 *
 * The first half has nothing of the kernel in it (tests/test_task_memory.py).
 */
#ifndef B2L_TASK_MEMORY_H
#define B2L_TASK_MEMORY_H
#define B2L_MEMORY_TAGS 256u
#define B2L_MEMORY_SHOW 8u

struct b2l_memory { uint64_t pages[B2L_MEMORY_TAGS], out[B2L_MEMORY_TAGS]; };

/* A tag's name; NULL: said by its number */
static const char *
b2l_memory_name(unsigned tag)
{
    switch (tag) {
    case 0: return "no tag";
    case 1: case 2: case 3: case 4: case 6: case 7: case 8: case 9: case 11: case 12: case 13: return "malloc";
    case 20: return "messages";
    case 21: return "IOKit";
    case 30: return "stacks";
    case 33: case 34: case 35: case 60: case 61: return "libraries";
    case 41: case 43: return "Foundation";
    case 42: case 52: case 54: case 55: case 56: case 57: case 58: return "CoreGraphics";
    case 51: return "CoreAnimation";
    case 62: return "SQLite";
    case 63: case 64: case 65: case 69: return "JavaScript";
    case 68: return "CoreImage";
    case 70: return "ImageIO";
    case 73: return "alloc once";
    case 74: return "dispatch";
    case 82: case 83: return "Swift";
    case 88: return "IOSurface";
    case 100: return "GPU";
    default: return NULL;
    }
}

/* The tags of one name added up under the first of them; then the SHOW that have the most, the greatest first: how many */
static unsigned
b2l_memory_order(struct b2l_memory *m, unsigned order[B2L_MEMORY_SHOW])
{
    unsigned shown = 0;
    for (unsigned t = 0; t < B2L_MEMORY_TAGS; t++) {
        const char *name = b2l_memory_name(t);
        for (unsigned f = 0; name != NULL && f < t; f++) {
            const char *first = b2l_memory_name(f);
            if (first != NULL && strcmp(first, name) == 0) {
                m->pages[f] += m->pages[t];
                m->out[f] += m->out[t];
                m->pages[t] = m->out[t] = 0;
                break;
            }
        }
    }
    for (unsigned t = 0; t < B2L_MEMORY_TAGS; t++) {
        const uint64_t all = m->pages[t] + m->out[t];
        unsigned at = shown < B2L_MEMORY_SHOW ? shown : B2L_MEMORY_SHOW - 1;
        if (all == 0 || (shown == B2L_MEMORY_SHOW && all <= m->pages[order[at]] + m->out[order[at]])) {
            continue;
        }
        while (at > 0 && m->pages[order[at - 1]] + m->out[order[at - 1]] < all) {
            order[at] = order[at - 1];
            at--;
        }
        order[at] = t;
        shown += shown < B2L_MEMORY_SHOW;
    }
    return shown;
}

/* " NAME N MB (M compressed), ..." into LINE, for PER pages a megabyte */
static void
b2l_memory_line(struct b2l_memory *m, unsigned per, char *line, size_t room)
{
    unsigned order[B2L_MEMORY_SHOW];
    const unsigned shown = b2l_memory_order(m, order);
    size_t used = 0;
    line[0] = 0;
    for (unsigned i = 0; i < shown && used < room; i++) {
        const unsigned t = order[i];
        const char *name = b2l_memory_name(t);
        char number[16];
        if (name == NULL) {
            snprintf(number, sizeof(number), "tag %u", t);
            name = number;
        }
        const int n = snprintf(line + used, room - used, "%s %s %llu MB", i == 0 ? "" : ",", name,
            (unsigned long long)((m->pages[t] + m->out[t]) / per));
        used += n > 0 ? (size_t)n : room;
        if (used < room && m->out[t] / per != 0) {
            const int c = snprintf(line + used, room - used, " (%llu compressed)", (unsigned long long)(m->out[t] / per));
            used += c > 0 ? (size_t)c : room;
        }
    }
}

#ifndef B2L_TASK_MEMORY_TEST
/* TASK's own pages, region by region (what is shared with others and never written is nobody's); it is referenced or the caller's */
void b2l_task_memory(task_t task, const char *name, int pid);
void
b2l_task_memory(task_t task, const char *name, int pid)
{
    struct b2l_memory *m = kalloc_type(struct b2l_memory, Z_WAITOK | Z_ZERO | Z_NOFAIL);
    char line[320];
    vm_map_offset_ut at = 0;
    unsigned regions = 0;
    if (task->map == VM_MAP_NULL) {
        kfree_type(struct b2l_memory, m);
        return;
    }
    for (; regions < 100000; regions++) {
        vm_region_extended_info_data_t info;
        mach_msg_type_number_t count = VM_REGION_EXTENDED_INFO_COUNT;
        vm_map_size_ut size = 0;
        mach_port_t object = MACH_PORT_NULL;
        if (vm_map_region(task->map, &at, &size, VM_REGION_EXTENDED_INFO, (vm_region_info_t)&info, &count, &object) != KERN_SUCCESS ||
            size == 0) {
            break;
        }
        if (info.share_mode != SM_TRUESHARED && info.user_tag < B2L_MEMORY_TAGS) {
            m->pages[info.user_tag] += info.pages_dirtied;
            m->out[info.user_tag] += info.pages_swapped_out;
        }
        at += size;
    }
    b2l_memory_line(m, (unsigned)((1u << 20) / PAGE_SIZE), line, sizeof(line));
    b2l_early_trace("B2L MEM: %s [%d] in %u regions, by who took it:%s\n", name, pid, regions, line);
    kfree_type(struct b2l_memory, m);
}
#endif
#endif
