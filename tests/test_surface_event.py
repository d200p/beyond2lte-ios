#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 143: IOSurfaceSharedEvent, its values and who waits for them (b2l_surface_event.h), and how B2LSurface.cpp
answers iOS 27.2.1's IOSurface.framework."""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
source = (ARM / "B2LSurface.cpp").read_text(encoding="utf-8")


def body(start, end="\n}\n"):
    at = source.index(start)
    return source[at:source.index(end, at)]


for name, number in (("EventCreate", 36), ("EventInfo", 38), ("EventNotify", 39), ("ListenerAdd", 40), ("ListenerRemove", 41),
                     ("TrapEventWait", 6), ("TrapEventSignal", 7), ("TrapAppendEvent", 10)):
    assert re.search(r"\n\tkB2LSurface%s\s+= %d," % (name, number), source), name
# the block, the event and the value, in the order the framework's callback reads them; the scalars in its order
assert "{ note->block, note->object, value }" in body("IOSurfaceRootUserClient::eventSignal(")
method = body("IOSurfaceRootUserClient::eventMethod(")
assert "{ in[3], in[2], *e->word }" in method and "{ NULL, e, l, in[4], in[2], in[3] }" in method
assert method.count("e->release();") == 3 and method.count("copyEvent(in[0])") == 2
# nothing that lets go of an event does it under the lock its end takes
for piece in re.findall(r"IOLockLock\(b2l_event_lock\);(.*?)IOLockUnlock\(b2l_event_lock\);", source, flags=re.S):
    assert "->release()" not in piece and "OSSafeReleaseNULL" not in piece
# a client that goes takes its listeners along; a trap nobody knows is refused, never "done"
assert "dropListeners(NULL);" in body("IOSurfaceRootUserClient::clientClose(") and "dropListeners(NULL);" in body("IOSurfaceRootUserClient::free(")
trap = source[source.index("IOSurfaceRootUserClient::getTargetAndTrapForIndex("):]
assert "return NULL" not in trap and "index = kB2LSurfaceTrapAppendEvent;" in trap
assert "[kB2LSurfaceTrapAppendEvent]   = { NULL, (IOTrap) & IOSurfaceRootUserClient::trapRefused }" in source
assert "return kIOReturnUnsupported;" in body("IOSurfaceRootUserClient::trapRefused(")
assert "python3 tests/test_surface_event.py" in (ROOT / "scripts/ci/host-tests.sh").read_text(encoding="utf-8")

PROGRAM = r"""
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "b2l_surface_event.h"

int main(void)
{
	static struct b2l_event_slots slots;
	for (uint32_t i = 0; i < B2L_EVENT_SLOTS; i++) {
		assert(b2l_event_slot_take(&slots) == i);
	}
	assert(b2l_event_slot_take(&slots) == B2L_EVENT_NONE);
	b2l_event_slot_give(&slots, 1000);
	b2l_event_slot_give(&slots, 63);
	b2l_event_slot_give(&slots, B2L_EVENT_SLOTS);           /* not one of them */
	assert(b2l_event_slot_take(&slots) == 63 && b2l_event_slot_take(&slots) == 1000);
	assert(b2l_event_slot_take(&slots) == B2L_EVENT_NONE);

	assert(b2l_event_moves(4, 5, 0) && !b2l_event_moves(5, 5, 0) && !b2l_event_moves(6, 5, 0));
	assert(b2l_event_moves(6, 5, B2L_EVENT_ROLLBACK) && !b2l_event_moves(5, 5, B2L_EVENT_ROLLBACK));
	assert(b2l_event_moves(0, UINT64_MAX, 0) && !b2l_event_moves(UINT64_MAX, 0, 0));

	assert(b2l_event_wait_ns(1) == 1000000 && b2l_event_wait_ns(60000) == 60000000000ull && b2l_event_wait_ns(0) == 0);
	assert(b2l_event_wait_ns(UINT64_MAX) == 0 && b2l_event_wait_ns(UINT64_MAX / 1000000 + 1) == 0);
	assert(b2l_event_wait_ns(UINT64_MAX / 4000000) != 0);

	/* two events, two listeners: told in the order they asked, only what is reached, each once */
	struct b2l_event_note n[6], *list = NULL, *got;
	int one, two, a, b;
	const struct { const void *event; void *listener; uint64_t value; } asked[6] = {
		{ &one, &a, 3 }, { &two, &a, 1 }, { &one, &b, 1 }, { &one, &a, 2 }, { &two, &b, 9 }, { &one, &b, 7 },
	};
	assert(b2l_event_note_due(&list, &one, 100) == NULL);
	for (unsigned i = 0; i < 6; i++) {
		n[i] = (struct b2l_event_note){ &n[0], asked[i].event, asked[i].listener, asked[i].value, i, 10 * i };
		b2l_event_note_add(&list, &n[i]);
	}
	assert(b2l_event_note_due(&list, &one, 0) == NULL);
	assert(b2l_event_note_due(&list, &one, 2) == &n[2] && b2l_event_note_due(&list, &one, 2) == &n[3]);
	assert(b2l_event_note_due(&list, &one, 2) == NULL);
	got = b2l_event_note_due(&list, &one, 5);
	assert(got == &n[0] && got->object == 0 && got->block == 0 && b2l_event_note_due(&list, &one, 5) == NULL);
	/* a listener goes with what it waits for, an event with what waits for it */
	assert(b2l_event_note_of(&list, &a, NULL) == &n[1] && b2l_event_note_of(&list, &a, NULL) == NULL);
	assert(b2l_event_note_of(&list, NULL, &one) == &n[5] && b2l_event_note_of(&list, NULL, &one) == NULL);
	assert(list == &n[4] && list->next == NULL && b2l_event_note_due(&list, &two, UINT64_MAX) == &n[4] && list == NULL);
	puts("surface events: slots, values, waits and who is told PASS");
	return 0;
}
"""
with tempfile.TemporaryDirectory() as folder:
    program = Path(folder) / "event.c"
    program.write_text(PROGRAM, encoding="utf-8", newline="\n")
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-I", str(ARM), str(program),
                    "-o", str(Path(folder) / "event")], check=True)
    subprocess.run([str(Path(folder) / "event")], check=True)
print("surface events: OK")
