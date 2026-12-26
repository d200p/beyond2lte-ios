#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 159: which kind of file SpringBoard keeps an app's picture in (userspace/b2l-kbd.c, as it is, with a small made-up
Objective-C). PNG becomes JPEG for a scene's opaque picture, in SpringBoard alone, only when SplashBoard's three methods are
as known, and not with b2l_sb_jpeg=0. tests/test_kbd_library.py has the whole library, on a Mac."""
import pathlib, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
s = (ROOT / 'userspace/b2l-kbd.c').read_text(encoding='utf-8')
PART = s[s.index('/* ---- the pictures SpringBoard keeps'):s.index('/* ---- the corners of a window that opens')]
assert s.count('\t\tsnapshot_install(args);\n') == 1
BEFORE = r'''
#include <stdio.h>
#include <string.h>
#include <assert.h>
typedef struct cls *Class; typedef struct obj { Class isa; long content; signed char opaque; } *id; typedef const char *SEL; typedef void (*IMP)(void);
typedef struct meth { const char *name,*types; IMP imp; } *Method; struct cls { Class isa; const char *name; struct meth *m; int n; };
#define Nil ((Class)0)
static const char *prog="SpringBoard"; static const char *getprogname(void){return prog;}
static long boot_number(const char*a,const char*n,long o){ const char*p=a?strstr(a,n):0; return p?p[strlen(n)+1]-'0':o; }
static char said[300]; static void console_line(const char*l){ strcpy(said,l); }
static SEL sel_registerName(const char*n){return n;}
static long o_fmt(id s,SEL c,id x){(void)s;(void)c; return x?x->content==9?2:0:0;} static long o_content(id s,SEL c){(void)c;return s->content;} static signed char o_opaque(id s,SEL c){(void)c;return s->opaque;}
static struct meth mm[1]={{"_outputFormatForSnapshot:","q24@0:8@16",(IMP)o_fmt}}, sm[2]={{"contentType","Q16@0:8",(IMP)o_content},{"isImageOpaque","B16@0:8",(IMP)o_opaque}};
static struct cls meta={0,"meta",mm,1}, man={&meta,"XBApplicationSnapshotManifestImpl",0,0}, snap={0,"XBApplicationSnapshot",sm,2}, other={0,"x",0,0};
static int hide; static Class objc_lookUpClass(const char*n){ if(hide)return Nil; return !strcmp(n,man.name)?&man:!strcmp(n,snap.name)?&snap:Nil; }
static Class object_getClass(id o){ return o->isa; }
static Method class_getInstanceMethod(Class c,SEL s){ for(int i=0;i<c->n;i++) if(!strcmp(c->m[i].name,s)) return &c->m[i]; return 0; }
static const char*method_getTypeEncoding(Method m){return m->types;} static IMP method_getImplementation(Method m){return m->imp;} static void method_setImplementation(Method m,IMP i){m->imp=i;}
'''
AFTER = r'''
static long ask(id x){ return ((snapshot_fn)mm[0].imp)((id)&man,"_outputFormatForSnapshot:",x); }
int main(void){
 struct obj good={&snap,0,1}, clear={&snap,0,0}, launch={&snap,1,1}, theirs={&snap,9,1}, strange={&other,0,1};
 prog="Preferences"; snapshot_install(""); assert(mm[0].imp==(IMP)o_fmt && !said[0]); prog="SpringBoard";
 snapshot_install("b2l_sb_jpeg=0"); assert(mm[0].imp==(IMP)o_fmt && !said[0]);
 hide=1; snapshot_install(""); assert(mm[0].imp==(IMP)o_fmt && strstr(said,"stay PNG")); hide=0;
 mm[0].types="v24@0:8@16"; snapshot_install(""); assert(mm[0].imp==(IMP)o_fmt); mm[0].types="q24@0:8@16";
 sm[1].types="q16@0:8"; snapshot_install(""); assert(mm[0].imp==(IMP)o_fmt); sm[1].types="B16@0:8";
 snapshot_install(""); assert(mm[0].imp!=(IMP)o_fmt && strstr(said,"JPEG, not PNG"));
 assert(ask(&good)==3); assert(ask(&clear)==0); assert(ask(&launch)==0); assert(ask(&theirs)==2); assert(ask(&strange)==0); assert(ask(0)==0);
 puts("PASS: the apps' pictures: JPEG where Apple gives PNG"); return 0; }
'''
with tempfile.TemporaryDirectory() as directory:
    d = pathlib.Path(directory)
    (d / 't.c').write_text(BEFORE + PART + AFTER, encoding='utf-8', newline='\n')
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wno-unused-function', '-o', str(d / 't'), str(d / 't.c')], check=True)
    subprocess.run([str(d / 't')], check=True)
