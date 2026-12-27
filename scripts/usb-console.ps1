# SPDX-License-Identifier: BSD-2-Clause
<#
The phone's log over USB while iOS runs (b2l_usb=5, docs/usb-bringup.md).

  pwsh scripts/usb-console.ps1                          the log, until Ctrl+C
  pwsh scripts/usb-console.ps1 -Out boot.txt            ... and into a file too
  pwsh scripts/usb-console.ps1 -Command stat -Seconds 5 one command, then what comes for 5 s
  pwsh scripts/usb-console.ps1 -Command recovery        restart into TWRP

The first one to open the port after a start gets the log from the kernel's first line; "log" sends all of it again.
#>
param(
    [string]$Out,
    [string[]]$Command,
    [int]$Seconds = 0,
    [string]$Port
)
$ErrorActionPreference = 'Stop'
Add-Type -Path (Join-Path $PSScriptRoot 'usb-reader.cs')

function Find-PhonePort {
    Get-CimInstance Win32_PnPEntity -Filter "DeviceID LIKE 'USB\\VID[_]1209&PID[_]0001%'" |
        ForEach-Object { if ($_.Name -match '\((COM\d+)\)') { $Matches[1] } } | Select-Object -First 1
}

$end = if ($Seconds -gt 0) { (Get-Date).AddSeconds($Seconds) } else { [datetime]::MaxValue }
$file = if ($Out) { [IO.File]::Open($Out, 'Append', 'Write', 'Read') } else { $null }
$console = [Console]::OpenStandardOutput()
$reader = $null
$told = $false
try {
    while ((Get-Date) -lt $end) {
        $name = if ($Port) { $Port } else { Find-PhonePort }
        if (-not $name) {
            if (-not $told) { [Console]::Error.WriteLine('waiting for the phone (USB 1209:0001)'); $told = $true }
            Start-Sleep -Milliseconds 500
            continue
        }
        $serial = [IO.Ports.SerialPort]::new($name, 115200)
        $serial.ReadBufferSize = 16MB
        $serial.ReadTimeout = 200
        $serial.WriteTimeout = 2000
        $serial.DtrEnable = $true       # the phone sends only while the port is open: DTR says so
        try {
            $serial.Open()
            [Console]::Error.WriteLine("$name open")
            $told = $false
            $reader = [B2LReader]::new($serial.BaseStream)
            foreach ($line in $Command) { $serial.Write("$line`r") }
            $Command = @()              # once, not again after a reconnection
            while ($serial.IsOpen -and (Get-Date) -lt $end) {
                $bytes = $reader.Take()
                if ($bytes.Length -eq 0) { Start-Sleep -Milliseconds 20; continue }
                if ($file) { $file.Write($bytes, 0, $bytes.Length); $file.Flush() }
                $console.Write($bytes, 0, $bytes.Length)
            }
        } catch [IO.IOException], [UnauthorizedAccessException], [InvalidOperationException], [ArgumentException] {
            [Console]::Error.WriteLine("$name went away: $($_.Exception.Message)")
            Start-Sleep -Milliseconds 500
        } finally {
            if ($reader) { $reader.Stop(); $reader = $null }
            $serial.Dispose()
        }
    }
} finally {
    if ($file) { $file.Dispose() }
}
