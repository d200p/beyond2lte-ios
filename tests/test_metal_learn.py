#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""xnu-overlay/bsd/kern/b2l_metal_learn.h: the list of the apps that get the
Metal device after a bad end."""
import os, pathlib, shutil, subprocess, tempfile

root = pathlib.Path(__file__).resolve().parents[1]
header = (root / 'xnu-overlay/bsd/kern/b2l_metal_learn.h').as_posix()
body = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "@HEADER@"
#define APP(x) "/Applications/" x ".app/" x
int main(void)
{
    char list[40] = "";
    assert(b2l_metal_learn(list, sizeof(list), APP("Music")) && !strcmp(list, "Music"));
    assert(!b2l_metal_learn(list, sizeof(list), APP("Music")) && !strcmp(list, "Music"));
    assert(b2l_metal_learn(list, sizeof(list), APP("Mus")) && !strcmp(list, "Music,Mus"));
    assert(b2l_metal_learn(list, sizeof(list), APP("MusicKit")) && !strcmp(list, "Music,Mus,MusicKit"));
    assert(!b2l_metal_learn(list, sizeof(list), APP("MusicKit")));
    /* what is no app, SpringBoard, or a name that would break the list */
    const char *const no[] = { "/usr/libexec/locationd", "/System/Library/CoreServices/SpringBoard.app/SpringBoard",
        APP("Two Words"), APP("a,b"), "/Applications/Empty.app/", "", "Music" };
    for (unsigned i = 0; i < sizeof(no) / sizeof(no[0]); i++) {
        assert(!b2l_metal_learn(list, sizeof(list), no[i]) && !strcmp(list, "Music,Mus,MusicKit"));
    }
    /* 18 characters used: a comma, 20 more and the end fit exactly */
    char full[40]; memcpy(full, list, sizeof(full));
    assert(b2l_metal_learn(full, sizeof(full), APP("ABCDEFGHIJKLMNOPQRST")) && strlen(full) == 39);
    assert(!b2l_metal_learn(full, sizeof(full), APP("Z")) && strlen(full) == 39);
    assert(!b2l_metal_learn(list, sizeof(list), APP("ABCDEFGHIJKLMNOPQRSTU")) && !strcmp(list, "Music,Mus,MusicKit"));
    char all[40] = "all";
    assert(!b2l_metal_learn(all, sizeof(all), APP("Music")) && !strcmp(all, "all"));
    char other[40] = "Weather,all";
    assert(!b2l_metal_learn(other, sizeof(other), APP("Music")));
    char allowed[40] = "allowed";
    assert(b2l_metal_learn(allowed, sizeof(allowed), APP("Music")) && !strcmp(allowed, "allowed,Music"));
    puts("metal list: additions, duplicates, refusals and size limit passed");
    return 0;
}
'''.replace('@HEADER@', header)
with tempfile.TemporaryDirectory(prefix='b2l-learn-') as td:
    d = pathlib.Path(td)
    (d / 'test.c').write_text(body)
    compiler = os.getenv('CLANG') or shutil.which('clang')
    assert compiler, 'clang required'
    subprocess.run([compiler, '-std=c11', '-Wall', '-Wextra', '-Werror', '-g', '-fsanitize=address,undefined',
                    str(d / 'test.c'), '-o', str(d / 'test')], check=True)
    subprocess.run([str(d / 'test')], check=True)
