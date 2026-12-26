#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 161: how round the window of an app that opens is (userspace/b2l-kbd.c, as it is, with a small made-up Objective-C and
MobileGestalt). SpringBoard's table says 55 points for a display of this size and the glass has 30: what is more than the glass
becomes it, what is less stays, each corner for itself; nothing changes outside SpringBoard, with b2l_sb_corner=0, with a method
of another shape, or without an answer from MobileGestalt."""
import pathlib, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
s = (ROOT / 'userspace/b2l-kbd.c').read_text(encoding='utf-8')
PART = s[s.index('/* ---- the corners of a window that opens'):s.index('#include "b2l-camera-app.h"')]
assert s.count('\t\tcorner_install(args);\n') == 1
BEFORE = r'''
#include <stdio.h>
#include <string.h>
#include <assert.h>
typedef struct cls *Class; typedef struct obj { Class isa; double r[4]; } *id; typedef const char *SEL; typedef void (*IMP)(void);
typedef struct meth { const char *name,*types; IMP imp; } *Method; struct cls { const char *name; struct meth *m; int n; };
typedef const void *CFTypeRef; typedef const char *CFStringRef; typedef const void *CFDictionaryRef; struct num { int type; double v; }; typedef const struct num *CFNumberRef;
#define Nil ((Class)0)
#define CFSTR(x) x
#define kCFNumberDoubleType 13
#define RTLD_DEFAULT ((void *)-2)
static const char *prog="SpringBoard"; static const char *getprogname(void){return prog;}
static long boot_number(const char*a,const char*n,long o){ const char*p=a?strstr(a,n):0; return p?p[strlen(n)+1]-'0':o; }
static char said[300]; static void console_line(const char*l){ strcpy(said,l); }
static SEL sel_registerName(const char*n){return n;}
static struct num answer={7,30}; static int asked, freed, mute, nothing;
static CFTypeRef gestalt(CFStringRef k, CFDictionaryRef o){ assert(!strcmp(k,"DeviceCornerRadius") && !o); asked++; return nothing?0:&answer; }
static void *dlsym(void*h,const char*n){ (void)h; assert(!strcmp(n,"MGCopyAnswer")); return mute?0:(void*)gestalt; }
static int CFGetTypeID(CFTypeRef t){ return ((const struct num*)t)->type; } static int CFNumberGetTypeID(void){ return 7; }
static int CFNumberGetValue(CFNumberRef n,int t,void*o){ assert(t==13); *(double*)o=n->v; return 1; } static void CFRelease(CFTypeRef t){ assert(t==&answer); freed++; }
struct four { double a,b,c,d; };
static id o_init(id s,SEL c,struct four f){ assert(!strcmp(c,"sbh_initWithCornerMetrics:")); s->r[0]=f.a; s->r[1]=f.b; s->r[2]=f.c; s->r[3]=f.d; return s; }
static struct meth mm[1]={{"sbh_initWithCornerMetrics:","@48@0:8{SBHCornerMetrics=dddd}16",(IMP)o_init}}; static struct cls conf={"BSCornerRadiusConfiguration",mm,1};
static int hide; static Class objc_lookUpClass(const char*n){ return hide||strcmp(n,conf.name)?Nil:&conf; }
static Method class_getInstanceMethod(Class c,SEL s){ for(int i=0;i<c->n;i++) if(!strcmp(c->m[i].name,s)) return &c->m[i]; return 0; }
static const char*method_getTypeEncoding(Method m){return m->types;} static IMP method_getImplementation(Method m){return m->imp;} static void method_setImplementation(Method m,IMP i){m->imp=i;}
'''
AFTER = r'''
static int is(double a,double b,double c,double d,double w,double x,double y,double z){ struct obj o={&conf,{-1,-1,-1,-1}}; struct four f={a,b,c,d};
 id r=((id(*)(id,SEL,struct four))mm[0].imp)(&o,"sbh_initWithCornerMetrics:",f); return r==&o && o.r[0]==w && o.r[1]==x && o.r[2]==y && o.r[3]==z; }
static void again(void){ mm[0].imp=(IMP)o_init; said[0]=0; corner_glass=-1; }
int main(void){
 static const char *const wrong[]={"@48@0:8{SBHCornerMetrics=ffff}16","v48@0:8{SBHCornerMetrics=dddd}16","@48@0:8{A=dddd}16@40","@24@0:8@16","@48@0:8{=dddd",""};
 prog="Preferences"; corner_install(""); assert(mm[0].imp==(IMP)o_init && !said[0]); prog="SpringBoard";
 corner_install("b2l_sb_corner=0"); assert(mm[0].imp==(IMP)o_init && !said[0]);
 hide=1; corner_install(""); assert(mm[0].imp==(IMP)o_init && strstr(said,"not as known")); hide=0;
 for(unsigned i=0;i<sizeof(wrong)/sizeof(wrong[0]);i++){ again(); mm[0].types=wrong[i]; corner_install(""); assert(mm[0].imp==(IMP)o_init && strstr(said,"not as known")); }
 mm[0].types="@48@0:8{?=dddd}16"; again(); corner_install(""); assert(mm[0].imp!=(IMP)o_init); mm[0].types="@48@0:8{SBHCornerMetrics=dddd}16";
 again(); corner_install(""); assert(mm[0].imp!=(IMP)o_init && strstr(said,"no window is rounder") && !asked);
 assert(is(55,55,55,55, 30,30,30,30)); assert(is(0,0,0,0, 0,0,0,0)); assert(is(12,55,30,20.5, 12,30,30,20.5)); assert(asked==1 && freed==1);
 again(); mute=1; corner_install(""); assert(is(55,1,2,3, 55,1,2,3)); mute=0;
 again(); nothing=1; corner_install(""); assert(is(55,1,2,3, 55,1,2,3)); nothing=0;
 again(); answer.type=8; corner_install(""); assert(is(55,1,2,3, 55,1,2,3)); assert(freed==2); answer.type=7;
 again(); answer.v=0; corner_install(""); assert(is(55,1,2,3, 55,1,2,3)); answer.v=30;
 puts("PASS: no window is rounder than the display"); return 0; }
'''
def run(part):
    with tempfile.TemporaryDirectory() as directory:
        d = pathlib.Path(directory)
        (d / 't.c').write_text(BEFORE + part + AFTER, encoding='utf-8', newline='\n')
        subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wno-unused-function', '-Wno-pointer-to-int-cast', '-o', str(d / 't'), str(d / 't.c')], check=True)
        return subprocess.run([str(d / 't')], capture_output=True, text=True)
good = run(PART)
assert good.returncode == 0, good.stderr
print(good.stdout.strip())
for of, by in (('radius > glass ? glass : radius', 'radius < glass ? glass : radius'), ('r.top_right = corner_within(r.top_right', 'r.top_right = corner_within(r.top_left'),
               ('corner_glass = glass;', ';'), ('glass >= 1 &&', 'glass >= 0 &&'), ('!= 1) {', '!= 9) {')):
    assert PART.count(of) == 1, of
    # (the fourth is harmless by itself: a glass of 0 changes nothing either)
    assert (run(PART.replace(of, by)).returncode != 0) == (of != 'glass >= 1 &&'), of
print('PASS: and the broken ones are told')
