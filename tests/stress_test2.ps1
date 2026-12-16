# Stres test 2: jedan seeder, vise leecher-a
#
# Pokrece tracker, seeder sa fajlom od SizeMB MB i M leecher-a istovremeno (na localhost-u),
# meri vreme dok svi leecher-i ne preuzmu ceo fajl i prosecnu brzinu, pa poredi
# SHA-256 svakog preuzetog fajla sa originalom.
#
# Peer-ovi znaju samo adresu tracker-a i od njega dobijaju listu ostalih peer-ova.
#
# Pokretanje (iz foldera projekta, posle Build -> Release x64):
#   powershell -ExecutionPolicy Bypass -File tests\stress_test2.ps1
#   powershell -ExecutionPolicy Bypass -File tests\stress_test2.ps1 -Leechers "1,5" -SizeMB 100

param(
    [string] $Leechers = "1,5,10,20",      # lista odvojena zarezima, npr. "1,5"
    [int]    $SizeMB   = 500,
    [int]    $PieceKB  = 256,
    [int]    $BasePort = 7000,
    [int]    $TrackerPort = 6900,
    [string] $Exe      = "",
    [string] $WorkDir  = "$env:TEMP\beertorrent_stress2"
)

$ErrorActionPreference = 'Stop'

# "1,5" -> 1, 5 (sa -File PowerShell ne pravi niz od 1,5 nego broj 15)
$LeecherCounts = $Leechers -split '[,; ]+' | Where-Object { $_ -ne '' } | ForEach-Object { [int]$_ }

if ($Exe -eq "") {
    $candidates = @("$PSScriptRoot\..\x64\Release\Peer.exe", "$PSScriptRoot\..\x64\Debug\Peer.exe")
    $Exe = $candidates | Where-Object { Test-Path $_ } | Select-Object -First 1
    if (-not $Exe) { throw "Peer.exe nije pronadjen, uradi Build (Release x64)" }
}
$Exe = (Resolve-Path $Exe).Path
$TrackerExe = Join-Path (Split-Path $Exe) 'Tracker.exe'
if (-not (Test-Path $TrackerExe)) { throw "Ne postoji $TrackerExe, uradi Build" }
Write-Host "Peer.exe: $Exe"

New-Item -ItemType Directory -Force $WorkDir | Out-Null
Set-Location $WorkDir

# ---------- originalni fajl ----------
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
$origHash = (Get-FileHash $orig -Algorithm SHA256).Hash
$fileMB = (Get-Item $orig).Length / 1MB

$results = @()

foreach ($m in $LeecherCounts) {
    Write-Host ""
    Write-Host "=== $m leecher(a) ==="

    Copy-Item $orig (Join-Path $WorkDir 'seed.bin') -Force
    Remove-Item (Join-Path $WorkDir 'leech*.bin'), (Join-Path $WorkDir '*.log') -ErrorAction SilentlyContinue

    # ---------- tracker, seeder, leecher-i ----------
    $tracker = Start-Process $TrackerExe -PassThru -NoNewWindow -ArgumentList @('run', $TrackerPort) `
        -RedirectStandardOutput 'tracker.log' -RedirectStandardError 'tracker.err.log'
    Start-Sleep -Milliseconds 500
    if ($tracker.HasExited) { throw "Tracker se nije pokrenuo (da li je port $TrackerPort zauzet?), log: $WorkDir\tracker.log" }

    $seed = Start-Process $Exe -PassThru -NoNewWindow `
        -ArgumentList @('run', "`"$torrent`"", 'seed.bin', $BasePort, '--tracker', "127.0.0.1:$TrackerPort") `
        -RedirectStandardOutput 'seed.log' -RedirectStandardError 'seed.err.log'
    Start-Sleep -Milliseconds 500

    $wall = [Diagnostics.Stopwatch]::StartNew()

    $procs = foreach ($i in 1..$m) {
        $arguments = @('run', "`"$torrent`"", "leech$i.bin", ($BasePort + $i), '--tracker', "127.0.0.1:$TrackerPort", '--linger', '3')
        Start-Process $Exe -PassThru -NoNewWindow -ArgumentList $arguments `
            -RedirectStandardOutput "leech$i.log" -RedirectStandardError "leech$i.err.log"
    }

    $procs | Wait-Process -Timeout 1800 -ErrorAction SilentlyContinue
    $wall.Stop()
    Stop-Process -Id $seed.Id, $tracker.Id -ErrorAction SilentlyContinue

    # vreme svakog leecher-a iz njegovog loga: "RESULT time_ms=... bytes=..."
    $times = @()
    foreach ($i in 1..$m) {
        $line = Select-String -Path "leech$i.log" -Pattern 'RESULT time_ms=(\d+)' | Select-Object -First 1
        if ($line) { $times += [double]$line.Matches[0].Groups[1].Value / 1000.0 }
    }

    $identical = 0
    foreach ($i in 1..$m) {
        $file = Join-Path $WorkDir "leech$i.bin"
        if ((Test-Path $file) -and (Get-FileHash $file -Algorithm SHA256).Hash -eq $origHash) { $identical++ }
        Remove-Item $file -ErrorAction SilentlyContinue        # ne trosi disk za sledeci krug
    }

    if ($times.Count -gt 0) {
        $maxTime = ($times | Measure-Object -Maximum).Maximum
        $avgSpeed = ($times | ForEach-Object { $fileMB / $_ } | Measure-Object -Average).Average
    } else {
        $maxTime = [double]::NaN
        $avgSpeed = [double]::NaN
    }

    $results += [pscustomobject]@{
        'Broj leecher-a'          = $m
        'Vreme preuzimanja (s)'   = [math]::Round($maxTime, 2)
        'Prosecna brzina (MB/s)'  = [math]::Round($avgSpeed, 1)
        'Fajl identican originalu' = $(if ($identical -eq $m) { "DA ($identical/$m)" } else { "NE ($identical/$m)" })
    }
    Write-Host ("zavrseno za {0:N1} s (ukljucujuci gasenje)" -f $wall.Elapsed.TotalSeconds)
}

Write-Host ""
Write-Host "Rezultati stres testa 2 ($SizeMB MB, delovi $PieceKB KB):"
$results | Format-Table -AutoSize
$results | Export-Csv (Join-Path $WorkDir 'stress_test2_results.csv') -NoTypeInformation -Encoding UTF8
Write-Host "Logovi i CSV: $WorkDir"
