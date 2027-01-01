# SPDX-License-Identifier: BSD-2-Clause
<#
The phone from the PC, while iOS runs (docs/usb-bringup.md, "The phone from the PC"): what it shows, a finger, the keys.

  pwsh scripts/usb-remote.ps1 -Key KEYFILE -Out DIR screen
  pwsh scripts/usb-remote.ps1 -Key KEYFILE -Out DIR 'press power' 'wait 800' 'swipe 589 2500 589 900' 'wait 1000' screen
  pwsh scripts/usb-remote.ps1 -Key KEYFILE -Out DIR -Log log.txt 'tap 300 700' 'wait 1500' 'screen 1'

  tap X Y [MS]    swipe X Y X Y [MS [HOLD]]    pinch X Y X Y FROM TO [MS [HOLD]]    press power|louder|quieter|action|home [MS]    wait MS    screen [N]    code CODE

A phone that is locked with an unlock code gives no pictures and takes no fingers until the code is entered: on the phone, or here
with -Code, which asks for it (as `code CODE' it would stay in the shell's history).

  vault              how the files sealed under that code are (docs/vault.md)
  'vault on'         says what it means, and the word that switches it on; 'vault off' the same for the way back
  'vault paper'      another number on paper instead of the one there is

The number on paper is shown here once, in the window alone: it is in no log, neither the phone's nor -Log's. With -Paper it is asked
for and typed, and opens the files of a phone whose key store no longer does.

They are done in their order. Places are in the pixels of the whole screen, whatever N a picture was made with: its
name says how many of them one of its own is (NNN-by2.png: times 2). Pictures go into DIR and nowhere else; the key is
read from its file and never printed. Neither is in the phone's log.
#>
[CmdletBinding(PositionalBinding = $false)]     # (what has no name is something to do, not the port)
param(
    [Parameter(Mandatory)][string]$Key,
    [string]$Out,
    [string]$Log,
    [string]$Port,
    [int]$Seconds = 60,
    [switch]$Code,
    [switch]$Paper,
    [Parameter(ValueFromRemainingArguments)][string[]]$Do
)
$ErrorActionPreference = 'Stop'
Add-Type -Path (Join-Path $PSScriptRoot 'usb-reader.cs')
Add-Type -TypeDefinition @'
using System;
using System.IO;
using System.IO.Compression;
public static class B2LRemote {
    static readonly uint[] table = Make();
    static uint[] Make() {
        var t = new uint[256];
        for (uint i = 0; i < 256; i++) { uint c = i; for (int k = 0; k < 8; k++) c = (c & 1) != 0 ? c >> 1 ^ 0xedb88320u : c >> 1; t[i] = c; }
        return t;
    }
    public static uint Sum(byte[] b, int at, int n) {
        uint c = 0xffffffffu;
        for (int i = at; i < at + n; i++) c = table[(c ^ b[i]) & 255] ^ c >> 8;
        return c ^ 0xffffffffu;
    }
    static readonly byte[] mark = System.Text.Encoding.ASCII.GetBytes("<<B2L-");
    static readonly byte[] said = System.Text.Encoding.ASCII.GetBytes("B2L USB: remote: ");
    // where the phone's own words begin again after a picture that lost some of its bytes, and took them for its own
    public static int Words(byte[] b, int from, int n) {
        for (int i = from; i + said.Length <= n; i++) { int k = 0; while (k < said.Length && b[i + k] == said[k]) k++; if (k == said.Length) return i; }
        return n;
    }
    public static int Find(byte[] b, int from, int n) {
        for (int i = from; i + mark.Length <= n; i++) { int k = 0; while (k < mark.Length && b[i + k] == mark[k]) k++; if (k == mark.Length) return i; }
        return -1;
    }
    static void Part(Stream f, string name, byte[] data) {
        var b = new byte[data.Length + 4];
        System.Text.Encoding.ASCII.GetBytes(name, 0, 4, b, 0);
        Array.Copy(data, 0, b, 4, data.Length);
        f.Write(Big((uint)data.Length), 0, 4); f.Write(b, 0, b.Length); f.Write(Big(Sum(b, 0, b.Length)), 0, 4);
    }
    static byte[] Big(uint v) { return new byte[] { (byte)(v >> 24), (byte)(v >> 16), (byte)(v >> 8), (byte)v }; }
    public static void Save(byte[] b, int at, int w, int h, string path) {
        var head = new byte[13];
        Big((uint)w).CopyTo(head, 0); Big((uint)h).CopyTo(head, 4);
        head[8] = 8; head[9] = 2;       // 8 bits, R G B
        var packed = new MemoryStream();
        using (var z = new ZLibStream(packed, CompressionLevel.Fastest, true))
            for (int y = 0; y < h; y++) { z.WriteByte(0); z.Write(b, at + y * w * 3, w * 3); }
        using (var f = File.Create(path)) {
            f.Write(new byte[] { 0x89, 0x50, 0x4e, 0x47, 13, 10, 26, 10 }, 0, 8);
            Part(f, "IHDR", head); Part(f, "IDAT", packed.ToArray()); Part(f, "IEND", new byte[0]);
        }
    }
}
'@
$secret = (Get-Content -LiteralPath $Key -Raw).Trim()
if ($secret -cnotmatch '^[0-9a-f]{64}$') { throw 'the key file does not hold 64 digits' }
$Do = @($Do | Where-Object { $_ })
if ($Code) { $Do = @('code ' + (Read-Host 'the unlock code' -MaskInput)) + $Do }
if ($Paper) { $Do = @('vault key ' + (Read-Host 'the number on paper' -MaskInput)) + $Do }
$pictures = @($Do | Where-Object { $_ -match '^screen' }).Count
if ($pictures -and -not $Out) { throw 'screen needs -Out' }
if ($Out) { $null = New-Item -ItemType Directory -Force $Out }

if (-not $Port) {
    $Port = Get-CimInstance Win32_PnPEntity -Filter "DeviceID LIKE 'USB\\VID[_]1209&PID[_]0001%'" |
        ForEach-Object { if ($_.Name -match '\((COM\d+)\)') { $Matches[1] } } | Select-Object -First 1
}
if (-not $Port) { throw 'the phone is not there (USB 1209:0001): iOS has to run, with the cable in' }

$serial = [IO.Ports.SerialPort]::new($Port, 115200)
$serial.ReadBufferSize = 16MB
$serial.ReadTimeout = 100
$serial.WriteTimeout = 2000
$serial.DtrEnable = $true
$log_file = if ($Log) { [IO.File]::Open($Log, 'Append', 'Write', 'Read') } else { $null }
$got = [byte[]]::new(32MB)
$n = 0; $seen = 0; $saved = 0; $next = 0; $waiting = 0; $rest = ''; $ended = $false; $opened = $false

# text of the log goes out line by line: only what the phone says of this
function Read-Text([byte[]]$bytes, [int]$from, [int]$count) {
    if ($count -le 0) { return }
    if ($script:log_file) { $script:log_file.Write($bytes, $from, $count) }
    $all = $script:rest + [Text.Encoding]::Latin1.GetString($bytes, $from, $count)
    $last = $all.LastIndexOf("`n")
    $script:rest = $all.Substring($last + 1)
    if ($last -lt 0) { return }
    foreach ($line in $all.Substring(0, $last).Split("`n")) {
        $line = $line.TrimEnd("`r")
        if ($line -match 'B2L USB: remote: (.*)$') {
            $said = $Matches[1]
            if ($said -match '^open') { $script:opened = $true }
            if ($said -match '^(refused|not yet)') { throw "the phone: $said" }
            if ($said -match '^(no|code|vault)') { Write-Output "the phone: $said" }
            if ($said -match '^no:') { $script:waiting-- }
            if ($said -match '^no picture') { $script:missed++ }
            if ($said -match '^idle after (\d+)') { $script:finished = [int]$Matches[1] }
        }
    }
}
$missed = 0; $finished = 0; $reader = $null
$until = (Get-Date).AddSeconds($Seconds)
try {
    $serial.Open()
    $reader = [B2LReader]::new($serial.BaseStream)
    $serial.Write("open $secret`r")
    while ((Get-Date) -lt $until) {
        if ($opened) {
            # a few at a time: the phone keeps 64
            # (a code, and what the vault is asked, by themselves: it keeps one of them until it is at it)
            while ($next -lt $Do.Count -and $waiting - $finished -lt 40 -and
                   ($finished -ge $waiting -or -not (@($Do[$next]; if ($next) { $Do[$next - 1] }) -match '^(code|vault)'))) { $serial.Write("$($Do[$next])`r"); $next++; $waiting++ }
            if ($next -ge $Do.Count -and $finished -ge $waiting -and ($saved + $missed) -ge $pictures) { $ended = $true; break }
        }
        $chunk = $reader.Take(); $read = $chunk.Length
        if ($read -eq 0) { Start-Sleep -Milliseconds 5; continue }
        if ($n + $read -gt $got.Length) { [Array]::Copy($got, $seen, $got, 0, $n - $seen); $n -= $seen; $seen = 0 }
        [Array]::Copy($chunk, 0, $got, $n, $read); $n += $read
        while ($true) {
            $at = [B2LRemote]::Find($got, $seen, $n)
            if ($at -lt 0) {
                $keep = [Math]::Min(16, $n - $seen)             # the mark may be cut in two
                Read-Text $got $seen ($n - $seen - $keep); $seen = $n - $keep
                if ($keep -and -not ([Text.Encoding]::Latin1.GetString($got, $seen, $keep).Contains('<'))) { Read-Text $got $seen $keep; $seen = $n }
                break
            }
            Read-Text $got $seen ($at - $seen); $seen = $at
            $end = [Array]::IndexOf($got, [byte]10, $at, [Math]::Min(96, $n - $at))
            if ($end -lt 0) { break }
            $head = [Text.Encoding]::Latin1.GetString($got, $at, $end - $at)
            if ($head -match '^<<B2L-PAPER (\d+) ([0-9a-f]{8})>>') {
                $bytes = [int]$Matches[1]; $sum = [Convert]::ToUInt32($Matches[2], 16)
                if ($bytes -gt 64) { $seen = $at + 1; continue }
                if ($n - ($end + 1) -lt $bytes) { break }
                # (to the window and not to the output, which may be on its way into a file)
                if ([B2LRemote]::Sum($got, $end + 1, $bytes) -ne $sum) {
                    Write-Host 'the number came damaged: ask for another with: vault paper'
                } else {
                    Write-Host "`n    $([Text.Encoding]::ASCII.GetString($got, $end + 1, $bytes))`n`nWrite it down now, on paper. It opens your files without the code, and is not shown again."
                }
                [Array]::Clear($got, $at, $end + 1 + $bytes - $at)
                $seen = $end + 1 + $bytes
                continue
            }
            if ($head -notmatch '^<<B2L-SCREEN (\d+) (\d+) (\d+) (\d+) (\d+) ([0-9a-f]{8})>>') { $seen = $at + 1; continue }
            $w, $h, $by, $torn, $bytes = 1..5 | ForEach-Object { [int]$Matches[$_] }
            $sum = [Convert]::ToUInt32($Matches[6], 16)
            if ($n - ($end + 1) -lt $bytes) { break }
            if ([B2LRemote]::Sum($got, $end + 1, $bytes) -ne $sum) {
                Write-Output 'a picture came damaged: not kept'; $missed++
                $seen = [B2LRemote]::Words($got, $end + 1, $end + 1 + $bytes)
                continue
            } else {
                $path = Join-Path $Out ('{0}-{1:000}-by{2}.png' -f (Get-Date -Format 'HHmmss'), $saved, $by)
                [B2LRemote]::Save($got, $end + 1, $w, $h, [IO.Path]::GetFullPath($path, $PWD.Path))
                Write-Output ("{0}  {1}x{2}, times {3}{4}" -f $path, $w, $h, $by, $(if ($torn) { ', drawn into meanwhile' } else { '' })); $saved++
            }
            $seen = $end + 1 + $bytes
        }
        if ($log_file) { $log_file.Flush() }
    }
    if (-not $opened) { throw 'the phone did not open' }
    if (-not $ended) { throw "not all of it was done in $Seconds s ($finished of $($Do.Count), $saved of $pictures pictures)" }
    Write-Output "done: $finished"
} finally {
    if ($serial.IsOpen) { try { $serial.Write("shut`r") } catch { } }
    if ($reader) { $reader.Stop() }
    if ($serial.IsOpen) { $serial.Close() }
    $serial.Dispose()
    if ($log_file) { $log_file.Dispose() }
}
