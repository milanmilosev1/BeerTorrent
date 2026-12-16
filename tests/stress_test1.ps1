# Stres test 1: veliki broj peer-ova na tracker-u
#
# Za svaki broj peer-ova pokrece nov tracker i TrackerStress.exe, koji simulira
# peer-ove u zasebnim threadovima: REGISTER, zatim ANNOUNCE i GET_PEERS na svakih
# IntervalMs ms, i na kraju UNREGISTER. Meri broj obradjenih zahteva u sekundi,
# prosecno vreme odgovora i broj gresaka (odbijene konekcije, poruke bez odgovora).
#
# Na kraju proverava da je HashMap na tracker-u prazan i da je tracker primio
# tacno onoliko zahteva koliko su peer-ovi poslali (nijedna poruka nije izgubljena).
#
# Pokretanje (iz foldera projekta, posle Build -> Release x64):
#   powershell -ExecutionPolicy Bypass -File tests\stress_test1.ps1
#   powershell -ExecutionPolicy Bypass -File tests\stress_test1.ps1 -Peers "10,50" -Seconds 5
#
# Izlazni kod: 0 = sve je proslo, 1 = bilo je gresaka

param(
    [string] $Peers      = "10,50,100,500",   # lista odvojena zarezima
    [int]    $Seconds    = 10,                # koliko dugo peer-ovi salju zahteve
    [int]    $IntervalMs = 100,
    [int]    $Port       = 6900,
    [string] $BinDir     = "",                # folder sa Tracker.exe i TrackerStress.exe
    [string] $WorkDir    = "$env:TEMP\beertorrent_stress1"
)

$ErrorActionPreference = 'Stop'

# "10,50" -> 10, 50 (sa -File PowerShell ne pravi niz)
$PeerCounts = $Peers -split '[,; ]+' | Where-Object { $_ -ne '' } | ForEach-Object { [int]$_ }

if ($BinDir -eq "") {
    $candidates = @("$PSScriptRoot\..\x64\Release", "$PSScriptRoot\..\x64\Debug")
    $BinDir = $candidates | Where-Object { (Test-Path "$_\Tracker.exe") -and (Test-Path "$_\TrackerStress.exe") } | Select-Object -First 1
    if (-not $BinDir) { throw "Tracker.exe i TrackerStress.exe nisu pronadjeni, uradi Build (Release x64)" }
}
$BinDir = (Resolve-Path $BinDir).Path
$TrackerExe = Join-Path $BinDir 'Tracker.exe'
$StressExe = Join-Path $BinDir 'TrackerStress.exe'
Write-Host "Programi: $BinDir"

New-Item -ItemType Directory -Force $WorkDir | Out-Null
Remove-Item (Join-Path $WorkDir '*.log') -ErrorAction SilentlyContinue

# "RESULT a=1 b=2.5" iz loga -> hashtable, $null ako linije nema
function Read-Result($log) {
    $line = Select-String -Path $log -Pattern '^RESULT ' | Select-Object -Last 1
    if (-not $line) { return $null }
    $values = @{}
    foreach ($m in [regex]::Matches($line.Line, '(\w+)=(\S+)')) {
        $values[$m.Groups[1].Value] = [double]$m.Groups[2].Value
    }
    return $values
}

$results = @()
$allOk = $true

foreach ($n in $PeerCounts) {
    Write-Host ""
    Write-Host "=== $n peer-ova ==="

    $trackerLog = Join-Path $WorkDir "tracker_$n.log"
    $stressLog = Join-Path $WorkDir "stress_$n.log"

    # tracker se sam regularno gasi, nekoliko sekundi posle kraja testa
    $tracker = Start-Process $TrackerExe -PassThru -NoNewWindow `
        -ArgumentList @('run', $Port, '--seconds', ($Seconds + 5)) `
        -RedirectStandardOutput $trackerLog -RedirectStandardError (Join-Path $WorkDir "tracker_$n.err.log")
    $null = $tracker.Handle       # Windows PowerShell: bez ovoga ExitCode ostaje prazan

    $ready = $false
    foreach ($i in 1..50) {
        if (Select-String -Path $trackerLog -Pattern '^Tracker on port' -Quiet) { $ready = $true; break }
        if ($tracker.HasExited) { break }
        Start-Sleep -Milliseconds 100
    }
    if (-not $ready) {
        if (-not $tracker.HasExited) { Stop-Process -Id $tracker.Id }
        throw "Tracker se nije pokrenuo (da li je port $Port zauzet?), log: $trackerLog"
    }

    $stress = Start-Process $StressExe -PassThru -NoNewWindow -Wait `
        -ArgumentList @("127.0.0.1:$Port", $n, '--seconds', $Seconds, '--interval', $IntervalMs) `
        -RedirectStandardOutput $stressLog -RedirectStandardError (Join-Path $WorkDir "stress_$n.err.log")
    $tracker.WaitForExit()

    $s = Read-Result $stressLog
    $t = Read-Result $trackerLog
    if ($null -eq $s -or $null -eq $t) { throw "Nema RESULT linije, logovi: $stressLog, $trackerLog" }

    $errors = $s.connect_errors + $s.reply_errors
    $empty = ($t.torrents -eq 0) -and ($t.peers -eq 0)
    $sameCount = ($t.requests -eq $s.requests)
    $ok = ($errors -eq 0) -and ($t.errors -eq 0) -and $empty -and $sameCount -and
          ($stress.ExitCode -eq 0) -and ($tracker.ExitCode -eq 0)
    if (-not $ok) { $allOk = $false }

    $results += [pscustomobject]@{
        'Broj peer-ova'                 = $n
        'Zahteva u sekundi'             = [math]::Round($s.requests_per_s, 1)
        'Prosecno vreme odgovora (ms)'  = [math]::Round($s.avg_ms, 2)
        'Najduze vreme odgovora (ms)'   = [math]::Round($s.max_ms, 2)
        'Greske'                        = [int]$errors
        'HashMap prazan'                = $(if ($empty) { "DA" } else { "NE ($($t.peers) peer-ova)" })
        'Sve poruke primljene'          = $(if ($sameCount) { "DA ($($t.requests))" } else { "NE ($($t.requests)/$($s.requests))" })
    }
    Write-Host ("{0} zahteva, {1} gresaka na peer-ovima, {2} na tracker-u" -f $s.requests, $errors, $t.errors)
}

Write-Host ""
Write-Host "Rezultati stres testa 1 ($Seconds s, ANNOUNCE i GET_PEERS na svakih $IntervalMs ms):"
$results | Format-Table -AutoSize | Out-String -Width 200 | Write-Host
$results | Export-Csv (Join-Path $WorkDir 'stress_test1_results.csv') -NoTypeInformation -Encoding UTF8
Write-Host "Logovi i CSV: $WorkDir"

if ($allOk) {
    Write-Host "Test je PROSAO"
    exit 0
}
Write-Host "Test NIJE PROSAO"
exit 1
