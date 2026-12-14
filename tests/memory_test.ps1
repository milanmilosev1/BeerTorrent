# Test curenja memorije: seeder i dva leecher-a (Debug build)
#
# Pokrece seeder i dva leecher-a, koji preuzimaju ceo fajl i salju delove jedan
# drugom (HAVE poruke izmedju peer-ova i ka TT redu). Svi procesi se gase
# regularno (--linger), ne ubijaju se. Za svaki proces meri memoriju (Private
# Bytes, kao "Process Memory" u Diagnostic Tools) na pocetku, najvise tokom rada
# i poslednje merenje pred izlazak, i cita CRT izvestaj o neoslobodjenoj
# memoriji (_CrtSetDbgFlag ... _CRTDBG_LEAK_CHECK_DF) koji Debug build ispisuje
# na stderr pri izlasku.
#
# Tracker jos nije gotov, pa se peer-ovi povezuju preko adresa iz komandne linije.
#
# Pokretanje (iz foldera projekta, posle Build -> Debug x64):
#   powershell -ExecutionPolicy Bypass -File tests\memory_test.ps1
#   powershell -ExecutionPolicy Bypass -File tests\memory_test.ps1 -SizeMB 200

param(
    [int]    $SizeMB   = 100,
    [int]    $PieceKB  = 256,
    [int]    $BasePort = 7600,
    [int]    $SeedSeconds  = 25,     # seeder se gasi posle ovoliko sekundi
    [int]    $LeechLinger  = 8,      # leecher-i rade jos ovoliko sekundi posle preuzimanja
    [string] $Exe      = "$PSScriptRoot\..\x64\Debug\Peer.exe",
    [string] $WorkDir  = "$env:TEMP\beertorrent_memtest"
)

$ErrorActionPreference = 'Stop'

if (-not (Test-Path $Exe)) { throw "Ne postoji $Exe, uradi Build (Debug x64)" }
$Exe = (Resolve-Path $Exe).Path
Write-Host "Peer.exe: $Exe"

New-Item -ItemType Directory -Force $WorkDir | Out-Null
Set-Location $WorkDir
Remove-Item (Join-Path $WorkDir 'leech*.bin'), (Join-Path $WorkDir '*.log') -ErrorAction SilentlyContinue

# ---------- fajl i torrent ----------
$orig = Join-Path $WorkDir 'orig.bin'
if (-not (Test-Path $orig) -or (Get-Item $orig).Length -ne [int64]$SizeMB * 1MB) {
    Write-Host "Pravim fajl od $SizeMB MB..."
    $rng = [System.Security.Cryptography.RandomNumberGenerator]::Create()
    $buffer = New-Object byte[] (1MB)
    $stream = [System.IO.File]::Create($orig)
    for ($i = 0; $i -lt $SizeMB; $i++) {
        $rng.GetBytes($buffer)
        $stream.Write($buffer, 0, $buffer.Length)
    }
    $stream.Close()
}
& $Exe create $orig $PieceKB | Out-Null
$torrent = "$orig.torrent"
Copy-Item $orig (Join-Path $WorkDir 'seed.bin') -Force

# ---------- pokretanje ----------
function Start-Peer($name, $arguments) {
    $p = Start-Process $Exe -PassThru -NoNewWindow -ArgumentList $arguments `
        -RedirectStandardOutput "$name.log" -RedirectStandardError "$name.err.log"
    $null = $p.Handle       # Windows PowerShell: bez ovoga ExitCode ostaje prazan
    return [pscustomobject]@{ Name = $name; Process = $p; Start = $null; Max = 0; Last = 0 }
}

$seedPort = $BasePort
$l1Port = $BasePort + 1
$l2Port = $BasePort + 2

$peers = @()
$peers += Start-Peer 'Seeder' @('run', "`"$torrent`"", 'seed.bin', $seedPort, '--linger', $SeedSeconds)
Start-Sleep -Milliseconds 800
$peers += Start-Peer 'Leecher 1' @('run', "`"$torrent`"", 'leech1.bin', $l1Port, "127.0.0.1:$seedPort", "127.0.0.1:$l2Port", '--linger', $LeechLinger)
$peers += Start-Peer 'Leecher 2' @('run', "`"$torrent`"", 'leech2.bin', $l2Port, "127.0.0.1:$seedPort", "127.0.0.1:$l1Port", '--linger', $LeechLinger)

# ---------- merenje memorije dok procesi rade ----------
Write-Host "Merim memoriju (seeder se gasi posle $SeedSeconds s)..."
while ($peers | Where-Object { -not $_.Process.HasExited }) {
    foreach ($peer in $peers) {
        $p = $peer.Process
        if ($p.HasExited) { continue }
        try {
            $p.Refresh()
            $mb = $p.PrivateMemorySize64 / 1MB
            if ($null -eq $peer.Start) { $peer.Start = $mb }
            if ($mb -gt $peer.Max) { $peer.Max = $mb }
            $peer.Last = $mb
        } catch { }
    }
    Start-Sleep -Milliseconds 200
}

# ---------- rezultati ----------
$origHash = (Get-FileHash $orig -Algorithm SHA256).Hash
$rows = @()
foreach ($peer in $peers) {
    $name = $peer.Name
    $errFile = "$name.err.log"
    $err = if (Test-Path $errFile) { Get-Content $errFile -Raw } else { "" }
    if ($null -eq $err) { $err = "" }

    if ($err -match 'Detected memory leaks') {
        $blocks = ([regex]::Matches($err, 'normal block')).Count
        $leaks = "DA ($blocks blokova)"
    } else {
        $leaks = "NE"
    }

    $rows += [pscustomobject]@{
        'Proces'                       = $name
        'Memorija na pocetku (MB)'     = [math]::Round([double]$peer.Start, 2)
        'Memorija tokom rada (MB)'     = [math]::Round([double]$peer.Max, 2)
        'Memorija pri gasenju (MB)'    = [math]::Round([double]$peer.Last, 2)
        'Leak-ovi'                     = $leaks
        'Izlazni kod'                  = $peer.Process.ExitCode
    }
}

Write-Host ""
Write-Host "Rezultati testa memorije ($SizeMB MB):"
$rows | Format-Table -AutoSize

foreach ($i in 1, 2) {
    $file = Join-Path $WorkDir "leech$i.bin"
    $ok = (Test-Path $file) -and ((Get-FileHash $file -Algorithm SHA256).Hash -eq $origHash)
    Write-Host ("Leecher {0}: fajl identican originalu: {1}" -f $i, $(if ($ok) { "DA" } else { "NE" }))
}

$rows | Export-Csv (Join-Path $WorkDir 'memory_test_results.csv') -NoTypeInformation -Encoding UTF8
Write-Host "Logovi (stdout i stderr sa CRT izvestajem) i CSV: $WorkDir"
Write-Host "Za snimke ekrana iz specifikacije: pokreni jedan peer iz VS-a (F5) sa istim argumentima i koristi Diagnostic Tools."
