#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""scripts/usb-install.ps1 against a pretended phone (round 172): what it sends, byte for byte, and what it makes of each answer.
The script is for Windows, and so is this; elsewhere nothing is run."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import zipfile
import zlib

ROOT = Path(__file__).resolve().parents[1]
KEY = '00112233445566778899aabbccddeeff' * 2
PHONE = r'''
Add-Type -TypeDefinition @'
using System; using System.IO; using System.Text; using System.Threading; using System.Collections.Generic;
// the phone's side of the cable: lines, then the bytes of a file, then lines
public class FakePhone : Stream {
    public static string Out, How;
    readonly object gate = new object(); readonly Queue<byte> toPC = new Queue<byte>();
    readonly StringBuilder line = new StringBuilder(); bool open; long due; int name; uint sum; MemoryStream file; int nth;
    void Say(string s) { lock (gate) foreach (var b in Encoding.UTF8.GetBytes("[    12.3] " + s + "\r\n")) toPC.Enqueue(b); }
    void Later(params string[] all) { new Thread(() => { foreach (var s in all) { Thread.Sleep(30); Say(s); } }) { IsBackground = true }.Start(); }
    public override int Read(byte[] b, int at, int n) {
        for (int i = 0; i < 20; i++) { lock (gate) { int k = 0; while (k < n && toPC.Count > 0) b[at + k++] = toPC.Dequeue(); if (k > 0) return k; } Thread.Sleep(5); }
        throw new TimeoutException();
    }
    public override void Write(byte[] b, int at, int n) {
        for (int i = 0; i < n; i++) {
            if (due > 0) { file.WriteByte(b[at + i]); if (--due == 0) Whole(); if (How == "full" && file.Length == 100000) { Say("B2L USB: send: NOT there: no room (28)"); due = 0; How = "deaf"; } continue; }
            if (How == "deaf") throw new TimeoutException();
            if (b[at + i] == 13) { var l = line.ToString(); line.Clear(); Line(l); } else line.Append((char)b[at + i]);
        }
    }
    void Line(string l) {
        File.AppendAllText(Path.Combine(Out, "lines.txt"), l + "\n");
        var w = l.Split(' ');
        if (w[0] == "open") { open = w[1] == "KEY_"; Say("ipa: refused: una riga di prima"); Say(open ? "B2L USB: remote: open, 1179 x 2556, the display is on" : "B2L USB: remote: refused"); return; }
        if (w[0] != "send") return;
        if (How == "old") { Say("B2L USB: > send"); Say("B2L USB: send: not a command (help)"); return; }
        if (How == "early") { Say("B2L USB: send: NOT there: no installer yet (2)"); return; }
        name = int.Parse(w[1]); due = name + long.Parse(w[2]); sum = Convert.ToUInt32(w[3], 16); file = new MemoryStream();
        Say("B2L USB: send: go");
    }
    void Whole() {
        var all = file.ToArray(); nth++;
        uint c = 0xffffffff; foreach (var x in all) { c ^= x; for (int k = 0; k < 8; k++) c = (c & 1) != 0 ? c >> 1 ^ 0xedb88320 : c >> 1; }
        if (~c != sum || How == "damaged") { Say("B2L USB: send: NOT there: it came damaged (-1)"); return; }
        File.WriteAllBytes(Path.Combine(Out, "got" + nth), all);
        var there = "B2L USB: send: there: " + (all.Length - name) + " bytes in 10 ms";
        const string took = "ipa: one from the PC, 5 bytes", over = "ipa: the one from the PC: over";
        if (How == "nobody") Later(there);
        else if (How == "weights") Later("B2L WEIGHTS: done: 20 made (139 MB), 0 were there, 0 gone", there);
        else if (How == "wrong-weights") Later("B2L WEIGHTS: NOT done: the pack is of another version of iOS (file 3 of 20, error 0); 0 made, 0 gone", "B2L USB: send: NOT there: not a name (22)");
        else if (How == "refuses") Later(there, took, "ipa: refused: È un'app dell'App Store, cifrata da Apple", over);
        else if (How == "apple") Later(there, took, "ipa: iOS's installation: refused", "ipa: ... IXErrorDomain 3, because of", "ipa: ... MIInstallerErrorDomain 13", over);
        else if (How == "other") Later(there, took, "ipa: not an app: it is in Downloads now", over);
        else Later(nth % 2 == 1 ? new[] { there, took, "ipa: iOS's installation: done", over } : new[] { took, there, "ipa: iOS's installation: done", over });
    }
    public override bool CanRead => true; public override bool CanWrite => true; public override bool CanSeek => false;
    public override long Length => 0; public override long Position { get => 0; set { } }
    public override void Flush() { } public override long Seek(long a, SeekOrigin b) => 0; public override void SetLength(long a) { }
}
public class FakePort {
    public int ReadBufferSize, ReadTimeout, WriteTimeout; public bool DtrEnable, IsOpen; public Stream BaseStream = new FakePhone();
    public void Open() { IsOpen = true; } public void Close() { IsOpen = false; } public void Dispose() { }
    public void Write(string s) { var b = Encoding.ASCII.GetBytes(s); BaseStream.Write(b, 0, b.Length); }
}
'@
'''


def main():
    pwsh = shutil.which('pwsh')
    if sys.platform != 'win32' or not pwsh:
        print('usb install: a script for Windows, not run here')
        return
    source = (ROOT / 'scripts/usb-install.ps1').read_text(encoding='utf-8')
    port = '[IO.Ports.SerialPort]::new($Port, 115200)'
    assert source.count(port) == 1 and 'Write-Host $secret' not in source
    with tempfile.TemporaryDirectory(prefix='b2l-usb-') as d:
        d = Path(d)
        (d / 'usb-reader.cs').write_bytes((ROOT / 'scripts/usb-reader.cs').read_bytes())
        (d / 'key.txt').write_text(KEY + '\n')
        (d / 'other.txt').write_text(KEY[::-1])
        packed = lambda name, size, inside='Payload/A.app/Info.plist': make(d / name, size, inside)
        one, two = packed('una app [6.2] è.ipa', 300000), packed('due.ipa', 65536 * 3)
        cut = d / 'tagliata.ipa'
        cut.write_bytes(one.read_bytes()[:-3000])
        none = packed('altro.ipa', 10, 'cose/x')
        note = d / 'appunti.pdf'
        note.write_bytes(b'pdf')

        def run(how, *files, key='key.txt', minutes='1'):
            out = d / ('out-' + how + str(len(list(d.glob('out-*')))))
            out.mkdir()
            marked = source.replace(port, '[FakePort]::new()').replace("Add-Type -Path (Join-Path", PHONE.replace('KEY_', KEY) +
                f"[FakePhone]::Out = '{out}'; [FakePhone]::How = '{how}'\nAdd-Type -Path (Join-Path", 1)
            script = d / f'{out.name}.ps1'
            script.write_text(marked, encoding='utf-8')
            r = subprocess.run([pwsh, '-NoProfile', '-File', str(script), '-Key', str(d / key), '-Port', 'COM99', '-Minutes', minutes, *map(str, files)],
                               stdin=subprocess.DEVNULL, capture_output=True, timeout=100)
            said = (r.stdout + r.stderr).decode('utf-8', 'replace')
            assert KEY not in said, 'the key was printed'
            return r.returncode, said, out

        # two apps, the second one's installer faster than the kernel's word; a name with a star is looked for, one with brackets is a name
        code, said, out = run('good', one, two)
        assert code == 0 and said.count('OK: installata') == 2 and '2 su 2' in said and 'di prima' not in said, said
        for i, f in enumerate((one, two), 1):
            assert (out / f'got{i}').read_bytes() == f.name.encode() + f.read_bytes(), f.name
        lines = (out / 'lines.txt').read_text(encoding='utf-8').splitlines()
        assert lines[0] == 'open ' + KEY and lines[1] == 'send %d %d %08x' % (len(one.name.encode()), one.stat().st_size, zlib.crc32(one.name.encode() + one.read_bytes()))
        assert len(lines) == 3
        # what the PC sees by itself does not go; the others do
        code, said, out = run('good', cut, none, d / 'du*.ipa')
        assert code == 1 and 'incompleto' in said and "non contiene un'app" in said and said.count('OK: installata') == 1 and (out / 'got1').exists() and not (out / 'got2').exists(), said
        for how, files, want, code_wanted in (('refuses', [one], "cifrata da Apple", 1), ('apple', [one], 'IXErrorDomain 3, MIInstallerErrorDomain 13', 1), ('other', [note], 'Download', 0),
                                              ('damaged', [one], 'arrivato danneggiato', 1), ('old', [one], 'serve la 161', 1), ('early', [one, two], 'non è ancora pronto', 1),
                                              ('full', [one], 'spazio', 1)):
            code, said, out = run(how, *files)
            assert code == code_wanted and want in said, (how, code, said)
        # a pack of weights is the kernel's: no installer is waited for, and an app after it goes as ever
        weights = d / 'weights.b2lw'
        weights.write_bytes(b'B2LW' + bytes(70000))
        code, said, out = run('weights', weights)
        assert code == 0 and 'OK: pesi delle reti: done: 20 made' in said and (out / 'got1').read_bytes() == b'weights.b2lw' + weights.read_bytes(), said
        code, said, out = run('wrong-weights', weights)
        assert code == 1 and 'another version of iOS' in said and 'non ha accettato i pesi' in said, said
        code, said, out = run('good', weights)          # a kernel from before them
        assert code == 1 and 'serve la 166' in said, said
        code, said, out = run('good', one, key='other.txt')
        assert code == 1 and 'non accetta la chiave' in said, said
        code, said, out = run('good', d / 'manca.ipa')
        assert code == 1 and "non c'è" in said and not (out / 'lines.txt').exists(), said
    print('usb install: passed')


def make(path, size, inside):
    with zipfile.ZipFile(path, 'w') as z:
        z.writestr(inside, b'<plist/>')
        z.writestr('Payload/A.app/A', bytes((i * i >> 5) & 255 for i in range(size)))
    return path


if __name__ == '__main__':
    main()
