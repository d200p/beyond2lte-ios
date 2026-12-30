#!/usr/bin/env python3
"""The installer of .ipa files as a whole (userspace/ipa27/ipa_install.m), on a Mac: Foundation, zlib and codesign are there.

An app made here -- a framework, an extension, a library, languages, a link, another maker's signature with entitlements it
must lose -- is packed, looked at, unpacked and signed by the installer's own code; codesign then says whether the signature
holds, every file of it. Harmful archives are refused and nothing is written outside the folder. Elsewhere than on a Mac only
the source's own rules are looked at.
"""
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / 'userspace/ipa27/ipa_install.m').read_text(encoding='utf-8')
DRIVER = r'''
#include <stdio.h>
#include "ipa_install.m"
int main(int argc, char **argv) {
 @autoreleasepool {
  if (argc == 3 && strcmp(argv[1], "sent") == 0) {
   work_queue = dispatch_queue_create("test", NULL); places = [NSMutableArray arrayWithObject:@(argv[2])]; asked = [NSMutableArray array];
   const bool had = look_sent(); printf("sent %d %d %d\n", had, looking, from_pc); return 0;
  }
  if (argc != 3) return 9;
  const struct mapped m = map_file(argv[1]); struct found f; NSString *app = nil, *why, *into = @(argv[2]);
  [NSFileManager.defaultManager createDirectoryAtPath:WORK withIntermediateDirectories:YES attributes:nil error:NULL];
  NSDictionary *info = m.at != NULL ? look_at(m, &f) : nil;
  if (info == nil) { printf("no app\n"); return 0; }
  look_at_program(m, info[@"CFBundleExecutable"], &f);
  if (f.verdict != IPA_OK) { printf("program %d\n", (int)f.verdict); return 0; }
  if (f.store) { printf("store\n"); return 0; }
  if (!sound_identifier(info[@"CFBundleIdentifier"])) { printf("identifier\n"); return 0; }
  why = unpack_app(m, into, &app) ?: sign_bundle(app, 0);
  if (why != nil) { printf("refused %s\n", why.UTF8String); return 0; }
  printf("signed %s\n", app.UTF8String);
 }
 return 0;
}
'''

# what the source must say wherever this runs
assert 'com.apple.private' not in SOURCE and 'get-task-allow' not in SOURCE and 'platform-application' not in SOURCE
kept = set(re.findall(r'kept\[@"([^"]+)"\]', SOURCE)) | set(re.findall(r'@"(com\.apple\.developer\.kernel\.[a-z-]+)"', SOURCE))
assert kept == {'application-identifier', 'com.apple.developer.team-identifier', 'keychain-access-groups',
                'com.apple.security.application-groups', 'com.apple.developer.kernel.increased-memory-limit',
                'com.apple.developer.kernel.extended-virtual-addressing'}, kept
offer = SOURCE[SOURCE.index('\noffer(NSString *path)'):]
# from the PC no window and no question; only what is root's is taken for that; and it is over once, whatever became of it
sent_part = SOURCE[SOURCE.index('\nlook_sent('):SOURCE.index('\nlook_around(void)\n{')]
assert sent_part.index('is_roots(ready') < sent_part.index('from_pc = true') < sent_part.index('offer(held)') and SOURCE.count('from_pc = true') == 1
assert '#define SENDER          0 ' in SOURCE and 's->st_uid == SENDER' in SOURCE
order = [offer.index(x) for x in ('f.verdict != IPA_OK', 'if (f.store)', '!sound_identifier(', 'statfs(', '@"Installa"', 'unpack_app(', 'hand_over(')]
assert order == sorted(order), 'nothing is unpacked before the question, and it is asked after every refusal'
# the next file waits until the last word about this one was read: the window is one, and a question it covers is never answered
hand = SOURCE[SOURCE.index('\nhand_over('):SOURCE.index('\nsound_identifier(')]
assert 'next_file' not in hand and hand.count('nil, done)') == 2 and 'done(' not in hand.replace('(^done)(', ''), hand

# Files' folders are found by what is in them: the file that names a group is root's alone, and SpringBoard cannot read it (round 155);
# and the installer can be heard over USB, without the names of files or apps
assert 'mobile_container_manager' not in re.sub(r'/\*.*?\*/', '', SOURCE, flags=re.S), 'a file SpringBoard may not read'
seek = SOURCE[SOURCE.index('\nseek_folders('):SOURCE.index('\nbegin(void)')]
assert seek.index('contentsOfDirectoryAtPath:GROUPS') < seek.index('STORAGE') < seek.index('@"Downloads"') < seek.index('watch(place') < seek.index('30 * NSEC_PER_SEC')
assert '"/dev/console"' in SOURCE
for said in re.findall(r'\bsay\(([^;]*)\);', re.sub(r'"(?:[^"\\]|\\.)*"', '""', SOURCE)):
    assert not re.search(r'path|file|name|identifier|description', said, re.I), 'a name in the log: ' + said

if sys.platform != 'darwin' or not shutil.which('xcrun'):
    print('ipa install: the rules of the source hold (the rest needs a Mac)')
    raise SystemExit

out = lambda *a: subprocess.run(a, check=True, capture_output=True, text=True).stdout.strip()
with tempfile.TemporaryDirectory(prefix='b2l-ipa-') as d:
    d = Path(d).resolve()
    (d / 'driver.m').write_text(DRIVER, encoding='utf-8')
    work, sent, downloads = d / 'work', d / 'sent', d / 'Downloads'
    subprocess.run(['xcrun', '--sdk', 'macosx', 'clang', '-fobjc-arc', '-fblocks', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    f'-DWORK=@"{work}"', f'-DSENT=@"{sent}"', '-DSENDER=getuid()', '-I', str(ROOT / 'userspace/ipa27'), '-framework', 'Foundation', '-lobjc', '-lz',
                    str(d / 'driver.m'), '-o', str(d / 'driver')], check=True)
    sdk = out('xcrun', '--sdk', 'iphoneos', '--show-sdk-path')
    cc = ['xcrun', '--sdk', 'iphoneos', 'clang', '-target', 'arm64-apple-ios15.0', '-isysroot', sdk]
    (d / 'main.c').write_text('int main(void) { return 0; }\n')
    (d / 'lib.c').write_text('int answer(void); int answer(void) { return 42; }\n')

    app = d / 'Payload/Prova.app'
    frame, plug = app / 'Frameworks/Aiuto.framework', app / 'PlugIns/Dentro.appex'
    for one in (frame, plug, app / 'it.lproj', app / 'Base.lproj', app / 'Watch/W.app', app / 'dati/altri', frame / 'it.lproj'):
        one.mkdir(parents=True)
    subprocess.run([*cc, str(d / 'main.c'), '-o', str(app / 'Prova')], check=True)
    subprocess.run([*cc, str(d / 'main.c'), '-o', str(plug / 'Dentro')], check=True)
    subprocess.run([*cc, '-dynamiclib', '-install_name', '@rpath/Aiuto.framework/Aiuto', str(d / 'lib.c'), '-o', str(frame / 'Aiuto')], check=True)
    subprocess.run([*cc, '-dynamiclib', '-install_name', '@rpath/libsola.dylib', str(d / 'lib.c'), '-o', str(app / 'Frameworks/libsola.dylib')], check=True)
    facts = lambda program, name: plistlib.dumps({'CFBundleExecutable': program, 'CFBundleIdentifier': name, 'CFBundleName': program, 'CFBundleVersion': '1',
                                                  'CFBundleShortVersionString': '1.0', 'CFBundlePackageType': 'APPL', 'MinimumOSVersion': '15.0',
                                                  'CFBundleSupportedPlatforms': ['iPhoneOS']})
    (app / 'Info.plist').write_bytes(facts('Prova', 'org.example.prova'))
    (frame / 'Info.plist').write_bytes(facts('Aiuto', 'org.example.aiuto'))
    (plug / 'Info.plist').write_bytes(facts('Dentro', 'org.example.prova.dentro'))
    for name, data in {'PkgInfo': b'APPL????', 'it.lproj/a.strings': b'ciao', 'Base.lproj/b.nib': b'nib', 'Watch/W.app/x': b'x', 'dati/vuoto': b'',
                       'dati/altri/\u00e8 un nome.txt': b'nome' * 9000, 'embedded.mobileprovision': b'profile', 'Frameworks/Aiuto.framework/it.lproj/c': b'c'}.items():
        (app / name).write_bytes(data)
    (app / 'dati/legame').symlink_to('altri')
    subprocess.run(['xcrun', '--sdk', 'macosx', 'clang', str(d / 'main.c'), '-o', str(app / 'dati/per-mac')], check=True)
    # frameworks that are only called so: pictures with a list and no program, and a folder without a list with a program in it
    for one in ('Frameworks/Figure.framework', 'Frameworks/Sfusa.framework'):
        (app / one).mkdir()
    (app / 'Frameworks/Figure.framework/Info.plist').write_bytes(facts('Figure', 'org.example.figure'))
    shutil.copy(app / 'Frameworks/libsola.dylib', app / 'Frameworks/Sfusa.framework/libsola.dylib')
    # its maker's signature: what is the app's own stays, what only Apple gives goes
    (d / 'had.plist').write_bytes(plistlib.dumps({'application-identifier': 'ABCDE12345.org.example.prova', 'com.apple.developer.team-identifier': 'ABCDE12345',
        'keychain-access-groups': ['ABCDE12345.org.example.prova', 'ABCDE12345.insieme', 'com.apple.token', 'apple'], 'get-task-allow': True,
        'com.apple.security.application-groups': ['group.org.example', 'group.com.apple.notes'], 'com.apple.private.security.no-sandbox': True,
        'platform-application': True, 'com.apple.developer.kernel.increased-memory-limit': True}))
    subprocess.run(['codesign', '--force', '--sign', '-', '--entitlements', str(d / 'had.plist'), str(app / 'Prova')], check=True, capture_output=True)

    def pack(name, extra=(), without=()):
        path = d / name
        with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED) as z:
            for one in sorted((d / 'Payload').rglob('*')):
                inside = one.relative_to(d).as_posix()
                if inside in without:
                    continue
                if one.is_symlink():
                    e = zipfile.ZipInfo(inside)
                    e.create_system, e.external_attr = 3, 0o120777 << 16
                    z.writestr(e, str(one.readlink()))
                else:
                    z.write(one, inside)
            for inside, data, mode in extra:
                e = zipfile.ZipInfo(inside)
                e.create_system, e.external_attr = 3, mode << 16
                z.writestr(e, data)
        return path

    def install(path, number=[0]):
        number[0] += 1
        into = d / f'into{number[0]}'
        into.mkdir()
        return subprocess.run([str(d / 'driver'), str(path), str(into)], check=True, capture_output=True, text=True).stdout.strip()

    # round 172: what the kernel leaves for the PC: into Downloads when it is no app, under a free name; nothing before its name is whole
    sent.mkdir()
    downloads.mkdir()
    (downloads / 'note.pdf').write_bytes(b'before')
    look = lambda: subprocess.run([str(d / 'driver'), 'sent', str(downloads)], check=True, capture_output=True, text=True).stdout.strip()
    assert look() == 'sent 0 0 0'
    (sent / 'file').write_bytes(b'from the PC')
    (sent / 'ready').write_bytes(b'note.p')
    assert look() == 'sent 0 0 0' and (sent / 'file').exists()
    (sent / 'ready').write_bytes(b'note.pdf\n')
    assert look() == 'sent 1 0 0' and not list(sent.iterdir())
    assert (downloads / 'note 2.pdf').read_bytes() == b'from the PC' and (downloads / 'note.pdf').read_bytes() == b'before' and not (work / 'from-pc').exists()
    (sent / 'file').write_bytes(b'out')
    (sent / 'ready').write_bytes(b'../../out\n')
    assert look() == 'sent 1 0 0' and not list(sent.iterdir()) and len(list(downloads.iterdir())) == 2
    (sent / 'file').symlink_to(downloads / 'note.pdf')
    (sent / 'ready').write_bytes(b'x.pdf\n')
    assert look() == 'sent 0 0 0' and len(list(downloads.iterdir())) == 2

    said = install(pack('buona.ipa'))
    assert said.startswith('signed '), said
    got = Path(said[7:])
    for one in (got, got / 'Frameworks/Aiuto.framework', got / 'PlugIns/Dentro.appex', got / 'Frameworks/libsola.dylib',
                got / 'Frameworks/Sfusa.framework/libsola.dylib'):
        r = subprocess.run(['codesign', '--verify', '--deep', '--strict', '--verbose=4', str(one)], capture_output=True, text=True)
        assert r.returncode == 0, (one, r.stderr)
    assert not (got / 'Watch').exists() and not (got / 'embedded.mobileprovision').exists()
    assert (got / 'dati/altri/\u00e8 un nome.txt').read_bytes() == b'nome' * 9000 and (got / 'dati/vuoto').read_bytes() == b''
    assert (got / 'dati/legame').is_symlink() and (got / 'Prova').stat().st_mode & 0o111
    have = plistlib.loads(subprocess.run(['codesign', '-d', '--entitlements', '-', '--xml', str(got)], check=True, capture_output=True).stdout)
    assert have == {'application-identifier': 'ABCDE12345.org.example.prova', 'com.apple.developer.team-identifier': 'ABCDE12345',
                    'keychain-access-groups': ['ABCDE12345.org.example.prova', 'ABCDE12345.insieme'],
                    'com.apple.security.application-groups': ['group.org.example'], 'com.apple.developer.kernel.increased-memory-limit': True}, have
    inner = plistlib.loads(subprocess.run(['codesign', '-d', '--entitlements', '-', '--xml', str(got / 'PlugIns/Dentro.appex')], check=True, capture_output=True).stdout)
    assert inner == {'application-identifier': 'B2LINSTALL.org.example.prova.dentro', 'com.apple.developer.team-identifier': 'B2LINSTALL',
                     'keychain-access-groups': ['B2LINSTALL.org.example.prova.dentro']}, inner
    # one byte of one file, and codesign must notice: the list is of every file
    for name in ('dati/altri/\u00e8 un nome.txt', 'Base.lproj/b.nib', 'Info.plist', 'Frameworks/Aiuto.framework/Aiuto'):
        data = (got / name).read_bytes()
        (got / name).write_bytes(data + b'\n')
        assert subprocess.run(['codesign', '--verify', '--deep', '--strict', str(got)], capture_output=True).returncode != 0, name
        (got / name).write_bytes(data)
    assert subprocess.run(['codesign', '--verify', '--deep', '--strict', str(got)], capture_output=True).returncode == 0

    # refused: what is the App Store's, what leaves its folder, what is not an app
    assert install(pack('negozio.ipa', [('iTunesMetadata.plist', b'x', 0o100644)])) == 'store'
    assert install(pack('sinf.ipa', [('Payload/Prova.app/SC_Info/Prova.sinf', b'x', 0o100644)])) == 'store'
    assert install(pack('fuori.ipa', [('Payload/Prova.app/../../../fuori', b'x', 0o100644)])).startswith('refused')
    assert install(pack('legame.ipa', [('Payload/Prova.app/via', b'../../../..', 0o120777)])).startswith('refused')
    assert install(pack('dentro.ipa', [('Payload/Prova.app/dati/legame/x', b'x', 0o100644)])).startswith('signed')
    # round 174: links through links, each good by its words: the app, the folder above it, the one above that
    chain = [('Payload/Prova.app/dati/altri/su', b'../..', 0o120777), ('Payload/Prova.app/dati/altri/via', b'su/..', 0o120777),
             ('Payload/Prova.app/dati/altri/oltre', b'via/..', 0o120777)]
    assert install(pack('catena.ipa', chain + [('Payload/Prova.app/dati/altri/oltre/nuova/', b'', 0o040755)])).startswith('refused')
    assert install(pack('catena2.ipa', chain + [('Payload/Prova.app/dati/altri/oltre/nuova/x', b'x', 0o100644)])).startswith('refused')
    assert not (d / 'nuova').exists()
    assert install(pack('due.ipa', [('Payload/Altra.app/x', b'x', 0o100644)])).startswith('refused')
    assert install(pack('senza.ipa', without=('Payload/Prova.app/Info.plist',))) == 'no app'
    assert install(pack('monca.ipa', without=('Payload/Prova.app/Prova',))) == 'program 1'
    whole = (d / 'buona.ipa').read_bytes()
    (d / 'meta.ipa').write_bytes(whole[:len(whole) // 2])
    assert install(d / 'meta.ipa') == 'no app'
    assert not (d / 'fuori').exists() and not list(work.iterdir())
print('ipa install tests passed')
