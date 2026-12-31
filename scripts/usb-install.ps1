# SPDX-License-Identifier: BSD-2-Clause
<#
An app put on the phone from the PC's command line, over the cable, while iOS runs (docs/ipa-installer.md, "From the PC").

  pwsh scripts/usb-install.ps1 -Key KEYFILE app.ipa
  pwsh scripts/usb-install.ps1 -Key KEYFILE one.ipa two.ipa "C:\Downloads\*.ipa"

An .ipa is installed at once, whoever made it and whatever signature it has or has not: the owner's key is the yes that the phone
asks for otherwise. Any other file is put in Files' Downloads. The phone says how it went; two kinds of app it refuses, the App
Store's encrypted ones and those with that protection taken away. The key is read from its file and never printed.
A file named weights.b2lw (scripts/weights-pack.py) is unpacked by the phone's kernel, for the analysis of photographs.
#>
[CmdletBinding(PositionalBinding = $false)]
param(
    [Parameter(Mandatory)][string]$Key,
    [string]$Port,
    [int]$Minutes = 10,             # for one app, once it is on the phone
    [Parameter(Mandatory, ValueFromRemainingArguments)][string[]]$Files
)
$ErrorActionPreference = 'Stop'
Add-Type -Path (Join-Path $PSScriptRoot 'usb-reader.cs')
Add-Type -TypeDefinition @'
public static class B2LSum {
    static readonly uint[] table = Make();
    static uint[] Make() {
        var t = new uint[256];
        for (uint i = 0; i < 256; i++) { uint c = i; for (int k = 0; k < 8; k++) c = (c & 1) != 0 ? c >> 1 ^ 0xedb88320u : c >> 1; t[i] = c; }
        return t;
    }
    // CRC-32 as zlib goes on with it: 0 at the beginning
    public static uint More(uint sum, byte[] b, int n) {
        uint c = ~sum;
        for (int i = 0; i < n; i++) c = table[(c ^ b[i]) & 255] ^ c >> 8;
        return ~c;
    }
}
'@
[Console]::OutputEncoding = [Text.Encoding]::UTF8
$utf8 = [Text.UTF8Encoding]::new($false)
$secret = (Get-Content -LiteralPath $Key -Raw).Trim()
if ($secret -cnotmatch '^[0-9a-f]{64}$') { throw 'il file della chiave non contiene 64 cifre' }

# what is to go: names with brackets are names, those with a star are looked for
$all = @(foreach ($one in $Files) {
    if (Test-Path -LiteralPath $one -PathType Leaf) { Get-Item -LiteralPath $one }
    elseif (Test-Path -LiteralPath $one -PathType Container) { throw "«$one» è una cartella: serve un file" }
    else {
        $found = @(if ($one -match '[*?]') { Get-ChildItem -Path $one -File })
        if (-not $found) { throw "«$one» non c'è" }
        $found
    }
})

# what the PC can see by itself is said before the cable is touched; $null: nothing wrong
function Get-Wrong($file) {
    if ($file.Length -eq 0) { return 'è vuoto' }
    if ($file.Length -gt 8GB) { return 'è più grande di 8 GB' }
    if ($utf8.GetByteCount($file.Name) -gt 255 -or $file.Name.StartsWith('.')) { return 'ha un nome che il telefono non accetta' }
    if ($file.Extension -notin '.ipa', '.tipa') { return $null }
    try { $zip = [IO.Compression.ZipFile]::OpenRead($file.FullName) } catch { return 'è incompleto o danneggiato già sul PC: scaricalo di nuovo' }
    try {
        if (-not ($zip.Entries | Where-Object { $_.FullName -match '^(\./)*Payload/[^/]+\.app/Info\.plist$' })) { return "non contiene un'app per iPhone" }
    } finally { $zip.Dispose() }
    return $null
}

if (-not $Port) {
    $Port = Get-CimInstance Win32_PnPEntity -Filter "DeviceID LIKE 'USB\\VID[_]1209&PID[_]0001%'" |
        ForEach-Object { if ($_.Name -match '\((COM\d+)\)') { $Matches[1] } } | Select-Object -First 1
}
if (-not $Port) { throw 'il telefono non si vede: iOS deve essere acceso e il cavo collegato' }

$script:taken = $false          # the installer has the file
$script:weights = $null         # what the phone said of a pack of weights
$script:rest = [byte[]]@()
$script:lines = [Collections.Generic.Queue[string]]::new()
# the next line of the phone's log that one of $wanted fits, with what it caught; $null after $seconds
function Wait-Line([string[]]$wanted, [double]$seconds) {
    $until = [DateTime]::UtcNow.AddSeconds($seconds)
    while ($true) {
        while ($lines.Count) {
            $line = $lines.Dequeue()
            foreach ($w in $wanted) { if ($line -match $w) { return [pscustomobject]@{ What = $w; Text = $Matches[1] } } }
        }
        $chunk = $reader.Take()
        if ($chunk.Length) {
            $bytes = [byte[]]($script:rest + $chunk)
            $last = [Array]::LastIndexOf($bytes, [byte]10)
            if ($last -lt 0) { $script:rest = $bytes; continue }
            foreach ($l in $utf8.GetString($bytes, 0, $last).Split("`n")) { $lines.Enqueue($l.TrimEnd("`r")) }
            $script:rest = [byte[]]@(if ($last + 1 -lt $bytes.Length) { $bytes[($last + 1)..($bytes.Length - 1)] })
        } elseif ([DateTime]::UtcNow -gt $until) { return $null } else { Start-Sleep -Milliseconds 5 }
    }
}

# one file, whole, onto the phone; what is wrong, or $null
function Send-File($file) {
    $name = $utf8.GetBytes($file.Name)
    $piece = [byte[]]::new(65536)
    $stream = $file.OpenRead()
    try {
        $sum = [B2LSum]::More(0, $name, $name.Length)
        while (($n = $stream.Read($piece, 0, $piece.Length)) -gt 0) { $sum = [B2LSum]::More($sum, $piece, $n) }
        $length = $stream.Position
        $serial.Write(("send {0} {1} {2:x8}`r" -f $name.Length, $length, $sum))
        $go = Wait-Line 'B2L USB: send: (go)$', 'B2L USB: send: NOT there: (.*)$', 'B2L USB: send: no: (.*)$', '(remote: shut)', '(send: not a command)', '(remote: no: )' 20
        if (-not $go) { return 'il telefono non risponde' }
        if ($go.Text -ne 'go') { return Get-Words $go.Text }
        $stream.Position = 0
        # the name first, then the file, in one row of whole pieces: only the last may be shorter
        [Array]::Copy($name, $piece, $name.Length)
        $have = $name.Length; $sent = 0; $total = $length + $name.Length
        $clock = [Diagnostics.Stopwatch]::StartNew(); $shown = -1
        while ($sent -lt $total) {
            while ($have -lt $piece.Length -and ($n = $stream.Read($piece, $have, $piece.Length - $have)) -gt 0) { $have += $n }
            if ($have -eq 0) { return 'il file è cambiato mentre lo mandavo' }
            try { $serial.BaseStream.Write($piece, 0, $have) } catch [TimeoutException] {
                $said = Wait-Line 'B2L USB: send: NOT there: (.*)$' 1
                return $said ? (Get-Words $said.Text) : 'il telefono ha smesso di ricevere'
            }
            $sent += $have; $have = 0
            $percent = [int][Math]::Floor(100 * $sent / $total)
            if ($percent -ne $shown) {
                $shown = $percent
                Write-Progress -Activity $file.Name -Status ('{0} % - {1:0.0} MB/s' -f $percent, ($sent / 1e6 / [Math]::Max(0.001, $clock.Elapsed.TotalSeconds))) -PercentComplete $percent
            }
        }
        # (the installer may speak before the kernel has said that all of it is there)
        $words = @('B2L USB: send: (there): ', 'B2L USB: send: NOT there: (.*)$', 'ipa: (one from the PC), ')
        if ($file.Name -ceq 'weights.b2lw') { $words = @('B2L WEIGHTS: (.*)$') + $words }
        $end = Wait-Line $words 120
        if ($end -and $end.What -eq 'B2L WEIGHTS: (.*)$') {     # (its own words; those of any other file follow)
            $script:weights = $end.Text
            $null = Wait-Line 'B2L USB: send: (there): ', 'B2L USB: send: NOT there: (.*)$' 20
            return $end.Text -match '^done: ' ? $null : "il telefono non ha accettato i pesi: $($end.Text)"
        }
        if ($file.Name -ceq 'weights.b2lw' -and $end -and $end.Text -eq 'there') { return 'la build di iOS sul telefono non conosce i pesi (serve la 166 o una più nuova): il file è finito nei Download' }
        if (-not $end) { return 'il telefono non ha confermato di aver ricevuto tutto' }
        $script:taken = $end.Text -eq 'one from the PC'
        if (-not $taken -and $end.Text -ne 'there') { return Get-Words $end.Text }
        return $null
    } finally { $stream.Dispose(); Write-Progress -Activity $file.Name -Completed }
}

function Get-Words([string]$said) {
    switch -regex ($said) {
        'not a command|^remote: no'  { return "la build di iOS sul telefono non sa ricevere file dal PC (serve la 161 o una più nuova)" }
        'no installer yet'           { return "l'installatore sul telefono non è ancora pronto: aspetta circa un minuto dopo l'accensione e riprova" }
        'the one before'             { return "il telefono sta ancora guardando il file di prima, o l'installatore è fermo: riprova, e se continua riavvia il telefono" }
        'no room'                    { return 'sul telefono non c''è abbastanza spazio' }
        'came damaged'               { return 'il file è arrivato danneggiato: riprova, magari con un altro cavo o un''altra porta' }
        'remote: shut'               { return 'la chiave non è stata accettata' }
        default                      { return "il telefono dice: $said" }
    }
}

# what the installer does with it, to its last word; what is wrong, or $null
function Wait-Installed([ref]$done) {
    $until = [DateTime]::UtcNow.AddMinutes($Minutes); $wrong = $null; $codes = @(); $told = $false
    while ([DateTime]::UtcNow -lt $until) {
        if ($taken -and -not $told) { $told = $true; Write-Host '  sul telefono: ci lavora...' }
        $l = Wait-Line 'ipa: (one from the PC), ', 'ipa: refused: (.*)$', "ipa: iOS's installation: (done|refused)", 'ipa: \.\.\. (\S+ -?\d+)', 'ipa: not an app: (it is in Downloads)', 'ipa: the one from the PC: (over)' ($taken ? 5 : 30)
        if (-not $l) {
            if (-not $taken) { return "il telefono ha il file ma nessuno lo prende: se c'è una finestra dell'installatore aperta, rispondi; altrimenti riavvia il telefono" }
            continue
        }
        if ($l.Text -eq 'one from the PC') { $script:taken = $true; continue }
        if (-not $taken) { continue }           # (of something the phone did before)
        switch -regex ($l.Text) {
            '^done$'                 { $done.Value = 'installata' }
            '^refused$'              { $wrong = 'iOS non l''ha accettata' }
            '^it is in Downloads$'   { $done.Value = 'è nei Download dell''app File' }
            '^over$'                 { return $wrong ? $wrong + $(if ($codes) { ' (' + ($codes -join ', ') + ')' }) : $null }
            default                  { if ($l.What -match 'refused: ') { $wrong = $l.Text } else { $codes += $l.Text } }
        }
    }
    return "dopo $Minutes minuti il telefono non ha ancora finito"
}

$serial = [IO.Ports.SerialPort]::new($Port, 115200)
$serial.ReadBufferSize = 4MB
$serial.ReadTimeout = 100
$serial.WriteTimeout = 30000        # (the phone lets the PC wait while its disk is busy)
$serial.DtrEnable = $true
$reader = $null; $bad = 0
try {
    try { $serial.Open() } catch { throw "la porta $Port è occupata da un altro programma" }
    $reader = [B2LReader]::new($serial.BaseStream)
    $serial.Write("open $secret`r")
    $opened = Wait-Line 'B2L USB: remote: (open), ', 'B2L USB: remote: (refused|not yet)' 10
    if (-not $opened) { throw 'il telefono non risponde' }
    if ($opened.Text -ne 'open') { throw ($opened.Text -eq 'refused' ? 'il telefono non accetta la chiave' : 'il telefono chiede di aspettare due secondi: riprova') }
    foreach ($file in $all) {
        Write-Host ('{0} ({1:0.0} MB)' -f $file.Name, ($file.Length / 1e6))
        $done = ''; $script:weights = $null
        $wrong = Get-Wrong $file
        if (-not $wrong) {
            $wrong = Send-File $file
            $broken = [bool]$wrong          # (the port may still be waiting for the rest of it)
            if (-not $wrong) { if ($weights) { $done = "pesi delle reti: $weights" } else { $wrong = Wait-Installed ([ref]$done) } }
        } else { $broken = $false }
        if ($wrong) { $bad++; Write-Host "  NO: $wrong" -ForegroundColor Red } else { Write-Host "  OK: $done" -ForegroundColor Green }
        if ($broken) { break }
    }
} finally {
    if ($reader) { $reader.Stop() }
    if ($serial.IsOpen) { $serial.Close() }
    $serial.Dispose()
}
if ($all.Count -gt 1) { Write-Host ('{0} su {1} a posto' -f ($all.Count - $bad), $all.Count) }
exit [int]($bad -ne 0)
