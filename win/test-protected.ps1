# Crash-protected plugin smoke test for Windows.  Run next to tinydaw.exe with the test fixtures
# in .\build.  It checks the protected export is byte-identical to native, and that crash/hang/orphan
# hosts do not take the parent down.
$ErrorActionPreference = 'Stop'
$exe = Join-Path $PSScriptRoot 'tinydaw.exe'
$fixtures = Join-Path $PSScriptRoot 'build'
$tmp = Join-Path $env:TEMP ("tinydaw-protected-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force $tmp | Out-Null
$env:CLAP_PATH = $fixtures
$env:TINYDAW_SCAN_TIMEOUT_MS = '2000'
function Project([string]$id, [bool]$protected, [string]$state, [string]$file) {
    $p = if ($protected) { "plugprotected 0 1`n" } else { "" }
    $s = if ($state) { "plugstate 0 $state`n" } else { "" }
    $text = "tinydaw-project 1`nsaved-by test title protected smoke`nrate 48000`nbpm 120`na4 440`nmaster 0.8`n" +
      "loop 0 0 0`nplayhead 0`ninstrument -1 60 0`n" +
      "plugin 0 $id tinydaw protected test`n" + $p + $s +
      "track 0.8 0 0 Track`nrack 100 1 0 0 0 0 0 0`ntrackfx 0 0 1200 0.2 0 0 0 0 0 0 0`n" +
      "track 0.5 0 0 Other`n" +
      "sample gen 0`ngen 0 60 1 0.8 5 60 440 120`nend`n" +
      "clip 0 0 0 0 24000 0 0 0 1 60`nnote 1 60 0 24000 0.8`n" +
      "clip 0 1 0 0 24000 0 0 0 0 60`n"
    [IO.File]::WriteAllText($file, $text)
}
function Run([string]$cmdline) {   # ($args is PowerShell's own variable)
    $p = Start-Process -FilePath $exe -ArgumentList $cmdline -NoNewWindow -PassThru -Wait
    return $p.ExitCode
}
try {
    $native = Join-Path $tmp 'native.tdaw'; $protected = Join-Path $tmp 'protected.tdaw'
    $nw = Join-Path $tmp 'native.wav'; $pw = Join-Path $tmp 'protected.wav'
    Project 'org.tinydaw.protected-gain' $false 'Z2FpbiAtNi4wMjA2' $native
    Project 'org.tinydaw.protected-gain' $true  'Z2FpbiAtNi4wMjA2' $protected
    if ((Run "`"$native`" --export `"$nw`"") -ne 0) { throw 'native export failed' }
    if ((Run "`"$protected`" --export `"$pw`"") -ne 0) { throw 'protected export failed' }
    if ((Get-FileHash $nw).Hash -ne (Get-FileHash $pw).Hash) { throw 'protected export differs from native' }
    Write-Output '  ok (protected export byte-identical to native)'

    # An install path outside the ANSI code page: copy the app and exercise the W spawn/path APIs.
    $odd = Join-Path $tmp ([string][char]0x5B89 + [char]0x88C5 + ' ' + [char]0x8DEF)   # built from codes: the script stays ASCII
    New-Item -ItemType Directory -Force $odd | Out-Null
    Copy-Item (Join-Path $PSScriptRoot '*') -Destination $odd -Recurse -Force
    $oddExe = Join-Path $odd 'tinydaw.exe'
    $oddProj = Join-Path $tmp 'odd-protected.tdaw'
    $oddOut = Join-Path $tmp 'odd-protected.wav'
    Project 'org.tinydaw.protected-gain' $true 'Z2FpbiAtNi4wMjA2' $oddProj
    $env:CLAP_PATH = Join-Path $odd 'build'
    & $oddExe $oddProj --export $oddOut | Out-Null
    if ($LASTEXITCODE -ne 0 -or !(Test-Path $oddOut)) { throw 'protected export from a non-ANSI path failed' }
    $env:CLAP_PATH = $fixtures
    Write-Output '  ok (protected export works from a non-ANSI install path)'

    $crash = Join-Path $tmp 'crash.tdaw'; $cw = Join-Path $tmp 'crash.wav'
    Project 'org.tinydaw.protected-crash-process' $true '' $crash
    $log = Join-Path $tmp 'crash.log'
    $p = Start-Process -FilePath $exe -ArgumentList "`"$crash`" --export `"$cw`"" -NoNewWindow -PassThru -RedirectStandardOutput $log -RedirectStandardError "$log.err"
    $null = $p.Handle    # without this PowerShell forgets the exit code of a process it did not -Wait for
    $p.WaitForExit(15000) | Out-Null
    if (!$p.HasExited) { $p.Kill(); throw 'crash export hung' }
    if ($p.ExitCode -ne 0) { throw 'tinydaw died on a plugin crash' }
    if (!(Test-Path $cw) -or (Get-Item $cw).Length -eq 0) { throw 'the other track went silent' }
    if (-not ((Get-Content $log -Raw) + (Get-Content "$log.err" -Raw) | Select-String 'crashed during export')) { throw 'no crash warning' }
    Write-Output '  ok (parent survived a crash)'

    $hang = Join-Path $tmp 'hang.tdaw'; $hw = Join-Path $tmp 'hang.wav'
    Project 'org.tinydaw.protected-hang-process' $true '' $hang
    $p = Start-Process -FilePath $exe -ArgumentList "`"$hang`" --export `"$hw`"" -NoNewWindow -PassThru
    $null = $p.Handle
    if (!$p.WaitForExit(15000)) { $p.Kill(); throw 'hang export did not finish' }
    if ($p.ExitCode -ne 0 -or !(Test-Path $hw)) { throw 'tinydaw did not survive a plugin hang' }
    Write-Output '  ok (parent survived a hang)'

    # Orphan check: the child job must die with the parent.
    $env:CLAP_PATH = $fixtures
    $env:TINYDAW_STRESS_ONLY = 'tinydaw protected gain:clap,tinydaw protected gain:clap'
    $env:TINYDAW_STRESS_PROTECTED = '1'; $env:TINYDAW_AUDIO_FRAMES = '256'
    $env:SDL_VIDEODRIVER = 'dummy'; $env:SDL_AUDIODRIVER = 'dummy'
    $stress = Start-Process -FilePath $exe -ArgumentList '--stress-plugins 30' -NoNewWindow -PassThru
    Start-Sleep -Seconds 3
    $stress.Kill()
    Start-Sleep -Seconds 2
    $left = Get-CimInstance Win32_Process -Filter "Name = 'tinydaw.exe'" |
      Where-Object { $_.CommandLine -match '--plugin-host' }
    if ($left) { throw "orphan plugin hosts left: $($left.Count)" }
    Write-Output '  ok (no orphan host after the parent died)'
} finally {
    Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue
}
