# Make a TornadoXP release: build, put together a clean TornadoXP folder with only what the plugin needs to run,
# check it, and zip it.
#   .\make_release.ps1                     -> ..\TornadoXP_Release\TornadoXP  and  ..\TornadoXP_Release\TornadoXP-1.0.zip
#   .\make_release.ps1 -Version 1.1
#   .\make_release.ps1 -SkipBuild          use the binaries already in build\ (no compile)
# X-Plane is never touched (build.ps1 -NoDeploy). The release folder is made fresh every time; it is only deleted
# if it carries the marker file this script writes (.tornadoxp_release), so a folder of yours is never removed.
param(
    [string]$Version = "1.0.3",
    [string]$OutDir = (Join-Path (Split-Path $PSScriptRoot -Parent) "TornadoXP_Release"),
    [switch]$SkipBuild
)
$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
$stage = Join-Path $OutDir "TornadoXP"
$zip = Join-Path $OutDir "TornadoXP-$Version.zip"
$marker = ".tornadoxp_release"

function Step($text) { Write-Host ""; Write-Host "== $text" -ForegroundColor Cyan }

# 1. build ---------------------------------------------------------------------------------------------------
if (-not $SkipBuild) {
    Step "Building (X-Plane is not touched)"
    & "$root\build.ps1" -NoDeploy
}
$xpl = "$root\build\TornadoXP\win_x64\TornadoXP.xpl"
$helper = "$root\build\tools\tornadoxp_live.exe"
foreach ($f in $xpl, $helper) { if (-not (Test-Path $f)) { throw "Missing build output: $f (run without -SkipBuild)" } }

# 2. a fresh release folder ----------------------------------------------------------------------------------
Step "Putting together $stage"
New-Item -ItemType Directory -Force $OutDir | Out-Null
if (Test-Path $stage) {
    if (-not (Test-Path (Join-Path $stage $marker))) {
        throw "$stage exists but was not made by this script (no $marker file). Move or delete it yourself, then run again."
    }
    Remove-Item $stage -Recurse -Force
}
New-Item -ItemType Directory -Force $stage | Out-Null

function CopyFiles($from, $toSub, [string[]]$names) {
    $to = Join-Path $stage $toSub
    New-Item -ItemType Directory -Force $to | Out-Null
    foreach ($n in $names) {
        $src = Join-Path $from $n
        if (-not (Test-Path $src)) { throw "Missing: $src" }
        Copy-Item $src $to -Force
    }
}

# plugin and live feed helper
CopyFiles (Split-Path $xpl) "win_x64" @("TornadoXP.xpl")
CopyFiles (Split-Path $helper) "tools" @("tornadoxp_live.exe")
# art: everything the generator makes, minus the parts the plugin no longer loads
$artSkip = @("anvil_ring.obj", "funnel_band.png", "rain_shaft.png", "rain_shaft_s.obj", "rain_shaft_m.obj", "rain_shaft_l.obj", "rain_shafts.txt")
New-Item -ItemType Directory -Force "$stage\art" | Out-Null
Get-ChildItem "$root\art" -File | Where-Object { $artSkip -notcontains $_.Name } | Copy-Item -Destination "$stage\art" -Force
# map data, sounds, siren positions (only the data file; the sirens folder also holds build scripts)
CopyFiles "$root\map" "map" @("airports.txt", "counties.bin", "icons.png", "places.txt")
CopyFiles "$root\sounds" "sounds" @("roar_0km.wav", "roar_3km.wav", "roar_6km.wav", "siren.wav")
CopyFiles "$root\sirens" "sirens" @("sirens_us.txt")
# scenarios: what the plugin reads (radar frames + index, warnings + texts, outlook, scenario.json); not the
# builder's reports, summaries and quick-look pictures
foreach ($sc in Get-ChildItem "$root\scenarios" -Directory) {
    $d = "$stage\scenarios\$($sc.Name)"
    robocopy $sc.FullName $d /E /XD looks looks_storms /XF report.txt report_tracks.csv summary.txt *.log /NFL /NDL /NJH /NJS /NP | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "Scenario copy failed: $($sc.Name)" }
    $global:LASTEXITCODE = 0
}
# documents
Copy-Item "$root\README.md", "$root\USER_GUIDE.md", "$root\CREDITS.txt" $stage -Force
Copy-Item "$root\LICENSE" "$stage\LICENSE.txt" -Force
Set-Content -Path (Join-Path $stage $marker) -Value "TornadoXP $Version release folder, made by make_release.ps1 $(Get-Date -Format s)" -Encoding ASCII
(Get-Item (Join-Path $stage $marker)).Attributes = "Hidden"

# 3. check -----------------------------------------------------------------------------------------------------
Step "Checking"
$must = @(
    "win_x64\TornadoXP.xpl", "tools\tornadoxp_live.exe",
    "art\tornado.cfg", "art\tornado.pss", "art\storm_cell.txt", "art\funnel_ring.obj", "art\debris_ring.obj",
    "art\wall_ring.obj", "art\flash.obj", "art\flash_light.obj", "art\puff.png",
    "map\airports.txt", "map\counties.bin", "map\icons.png", "map\places.txt",
    "sounds\siren.wav", "sirens\sirens_us.txt",
    "README.md", "USER_GUIDE.md", "CREDITS.txt", "LICENSE.txt"
)
$problems = @()
foreach ($m in $must) { if (-not (Test-Path (Join-Path $stage $m))) { $problems += "missing $m" } }
foreach ($shape in "rope", "cone", "wedge", "ropecone1", "ropecone2", "ropecone3", "conewedge1", "conewedge2", "conewedge3") {
    foreach ($ext in ".png", "_nml.png", ".txt") {
        if (-not (Test-Path "$stage\art\impostor_$shape$ext")) { $problems += "missing art\impostor_$shape$ext" }
    }
}
$scen = Get-ChildItem "$stage\scenarios" -Directory
if ($scen.Count -lt 1) { $problems += "no scenarios" }
foreach ($sc in $scen) {
    foreach ($m in "scenario.json", "outlook.json", "radar\index.json", "warnings\events.geojson") {
        if (-not (Test-Path (Join-Path $sc.FullName $m))) { $problems += "missing scenarios\$($sc.Name)\$m" }
    }
}
# nothing from development or testing
$bad = Get-ChildItem $stage -Recurse -Force | Where-Object {
    $_.Name -like "*.old*" -or $_.Name -like "*.py" -or $_.Name -like "*.pdb" -or $_.Name -like "*.log" -or
    @("test_warnings", "feed", "live", "art_live", "looks", "looks_storms", "__pycache__") -contains $_.Name
}
foreach ($b in $bad) { $problems += "should not ship: $($b.FullName.Substring($stage.Length + 1))" }
if ($problems.Count) {
    $problems | ForEach-Object { Write-Host "  $_" -ForegroundColor Red }
    throw "Release check failed ($($problems.Count) problems)"
}
$files = Get-ChildItem $stage -Recurse -File
$mb = [math]::Round(($files | Measure-Object Length -Sum).Sum / 1MB)
Write-Host "  OK: $($files.Count) files, $mb MB, $($scen.Count) scenarios"

# 4. zip -------------------------------------------------------------------------------------------------------
Step "Zipping $zip"
if (Test-Path $zip) { Remove-Item $zip -Force }
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
# one top folder, TornadoXP, so it unzips straight into Resources\plugins; entry names use "/" (the zip standard:
# .NET Framework's CreateFromDirectory writes "\", which other unzip tools can mangle); the marker stays out
$fs = [System.IO.File]::Open($zip, [System.IO.FileMode]::CreateNew)
$za = New-Object System.IO.Compression.ZipArchive($fs, [System.IO.Compression.ZipArchiveMode]::Create)
try {
    foreach ($f in Get-ChildItem $stage -Recurse -File -Force) {
        if ($f.Name -eq $marker) { continue }
        $rel = "TornadoXP/" + $f.FullName.Substring($stage.Length + 1).Replace("\", "/")
        [void][System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile($za, $f.FullName, $rel, [System.IO.Compression.CompressionLevel]::Optimal)
    }
} finally {
    $za.Dispose()
    $fs.Dispose()
}
$hash = (Get-FileHash $zip -Algorithm SHA256).Hash
Set-Content -Path "$zip.sha256.txt" -Value "$hash  TornadoXP-$Version.zip" -Encoding ASCII
Write-Host "  $zip  ($([math]::Round((Get-Item $zip).Length / 1MB)) MB)"
Write-Host "  SHA-256 $hash"

Step "Done: TornadoXP $Version"
Write-Host "  Folder: $stage"
Write-Host "  Zip:    $zip"
