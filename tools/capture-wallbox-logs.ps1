#Requires -Version 7.0
<#
.SYNOPSIS
Captures the Wallbox gateway's Telnet logs without sending commands.
.DESCRIPTION
Writes timestamped lines to the terminal and a new file in the repository's
logs directory. Press Ctrl+C to stop. Connection loss ends the capture without
reconnecting. Timestamps reflect local receive time, not gateway event time.
.EXAMPLE
pwsh -NoProfile -File .\tools\capture-wallbox-logs.ps1
.EXAMPLE
pwsh -NoProfile -File .\tools\capture-wallbox-logs.ps1 -IPAddress 192.168.1.216 -Port 23
#>
[CmdletBinding()]
param(
    [System.Net.IPAddress]$IPAddress = [System.Net.IPAddress]::Parse('192.168.1.216'),
    [ValidateRange(1, 65535)]
    [int]$Port = 23
)

$ErrorActionPreference = 'Stop'
$client = [System.Net.Sockets.TcpClient]::new($IPAddress.AddressFamily)
$reader = $null
$file = $null
$writer = $null

try {
    try {
        $connection = $client.ConnectAsync($IPAddress, $Port)
        $deadline = [DateTimeOffset]::UtcNow.AddSeconds(10)
        while (-not $connection.IsCompleted) {
            if ([DateTimeOffset]::UtcNow -ge $deadline) {
                throw 'Connection timed out after 10 seconds.'
            }
            Start-Sleep -Milliseconds 100
        }
        $null = $connection.GetAwaiter().GetResult()
    }
    catch {
        throw "Could not connect to ${IPAddress}:$Port. $($_.Exception.Message)"
    }

    $logDirectory = Join-Path (Split-Path -Parent $PSScriptRoot) 'logs'
    [System.IO.Directory]::CreateDirectory($logDirectory) | Out-Null
    $logPath = Join-Path $logDirectory (
        'wallbox-runtime-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff') + '.log'
    )
    $file = [System.IO.File]::Open(
        $logPath, [System.IO.FileMode]::CreateNew,
        [System.IO.FileAccess]::Write, [System.IO.FileShare]::Read
    )
    $writer = [System.IO.StreamWriter]::new(
        $file, [System.Text.UTF8Encoding]::new($false)
    )
    $writer.AutoFlush = $true
    $reader = [System.IO.StreamReader]::new(
        $client.GetStream(), [System.Text.Encoding]::UTF8
    )

    Write-Host "Connected to ${IPAddress}:$Port. Saving logs to $logPath"
    Write-Host 'Press Ctrl+C to stop. Connection loss will end the capture.'
    $pending = $reader.ReadLineAsync()
    while ($true) {
        if (-not $pending.IsCompleted) {
            Start-Sleep -Milliseconds 100
            continue
        }
        try {
            $line = $pending.GetAwaiter().GetResult()
        }
        catch {
            throw "Telnet connection to ${IPAddress}:$Port lost. $($_.Exception.Message)"
        }
        if ($null -eq $line) {
            throw "Telnet connection to ${IPAddress}:$Port closed. Capture stopped; no reconnect."
        }
        $entry = '{0} {1}' -f [DateTimeOffset]::Now.ToString('o'), $line
        $writer.WriteLine($entry)
        Write-Host $entry
        $pending = $reader.ReadLineAsync()
    }
}
finally {
    if ($writer) { $writer.Dispose() }
    if ($file) { $file.Dispose() }
    if ($reader) { $reader.Dispose() }
    $client.Dispose()
}
