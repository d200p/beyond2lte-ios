#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Boot 150: which programs are shown the Metal device from their first start.

Compiles userspace/b2l-metal.c's shown_to_this_process() and named_on_the_console() as they are, with the program's
name and the boot arguments given here. PosterBoard ended on the nil it got the first time a wallpaper was chosen, and
saw the device only from its next start. Boot 151: cameracaptured laid out no viewfinder on the nil it got; it sees the
device while the camera library is in it.
"""
from pathlib import Path
import shlex
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
text = (ROOT / 'userspace/b2l-metal.c').read_text(encoding='utf-8')


def cut(start, end='\n}\n'):
    at = text.index(start)
    return text[at:text.index(end, at) + len(end)]


NAMED = cut('static bool\nnamed_on_the_console(')
SHOWN = cut('static bool\nshown_to_this_process(')

PROGRAM = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
static const char *program, *console;
static const char *name_of_it(void) { return program; }
#define getprogname name_of_it
#define getenv(name) ((const char *)NULL)
#define strcspn until
static size_t until(const char *s, const char *any) { size_t n = 0; while (s[n] != 0 && s[n] != any[0]) { n++; } return n; }
static bool boot_arg(const char *name, char *value, size_t bytes)
{
	assert(strcmp(name, "b2l_metal_apps") == 0);
	return console != NULL && snprintf(value, bytes, "%s", console) > 0;
}
static int backboardd_starts_before(void) { return 0; }
static bool camera_library;
#define RTLD_DEFAULT NULL
static void *dlsym(void *where, const char *symbol)
{
	assert(where == RTLD_DEFAULT && strcmp(symbol, "hakios_camera_say") == 0);
	return camera_library ? &camera_library : NULL;
}
static const char *kept_at = "/System/Library/a";
static int _NSGetExecutablePath(char *to, uint32_t *size) { return (size_t)snprintf(to, *size, "%s", kept_at) < *size ? 0 : -1; }
#define say(...) ((void)snprintf(line, sizeof(line), __VA_ARGS__))
static char line[256];
NAMED
SHOWN
static bool shown(const char *name, const char *named, int level)
{
	program = name;
	console = named;
	return shown_to_this_process(level);
}

int
main(void)
{
	static const char *const from_the_first[] = { "backboardd", "PosterBoard", "MercuryPosterExtension",
	    "WidgetRenderer_Default", "chronod", "Photos", "SBRendererService", "iconservicesagent" };
	for (size_t i = 0; i < sizeof(from_the_first) / sizeof(from_the_first[0]); i++) {
		assert(shown(from_the_first[i], NULL, 2) && !shown(from_the_first[i], NULL, 1));
	}
	/* those that draw without one stay without, until the kernel or the console names them */
	assert(!shown("SpringBoard", NULL, 2) && !shown("Preferences", NULL, 2) && !shown("Posterior", "", 1));
	assert(shown("Preferences", "Maps,Preferences", 2) && shown("SpringBoard", NULL, 3));
	/* and the console can still take it away */
	assert(!shown("PosterBoard", "-PosterBoard", 2) && shown("PosterBoard", "-PosterBoar", 2));
	assert(strstr(line, "for the wallpaper") != NULL);
	/* the camera's: with its library only, and as the console says */
	assert(!shown("cameracaptured", NULL, 2));
	camera_library = true;
	assert(shown("cameracaptured", NULL, 2) && strstr(line, "for the viewfinder") != NULL);
	assert(!shown("cameracaptured", NULL, 1) && !shown("cameracaptured", "-cameracaptured", 2) && !shown("Camera", NULL, 2));
	/* an app the owner installed: from its first start, unless the console says no */
	assert(!shown("Spotube", NULL, 2));
	kept_at = "/private/var/containers/Bundle/Application/0/Spotube.app/Spotube";
	assert(shown("Spotube", NULL, 2) && strstr(line, "installed app") != NULL && !shown("Spotube", NULL, 1) && !shown("Spotube", "-Spotube", 2));
	kept_at = "/var/containers/Bundle/Application/0/A.app/A";
	assert(shown("A", NULL, 2));
	puts("shown the device: ok");
	return 0;
}
'''.replace('NAMED\n', NAMED).replace('SHOWN\n', SHOWN)

with tempfile.TemporaryDirectory() as d:
    c, exe = Path(d) / 't.c', Path(d) / 't.exe'
    c.write_text(PROGRAM, encoding='utf-8')
    flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-g', '-O1']
    if os.name != 'nt':
        flags += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run([*shlex.split(os.environ.get('CC', 'cc')), *flags, str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
