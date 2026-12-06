# Build TornadoXP and deploy it into X-Plane 12.
#   .\build.ps1            build + regenerate art + deploy
#   .\build.ps1 -ArtOnly   regenerate art + deploy art only (works while X-Plane is running; art live-reloads)
#   .\build.ps1 -NoDeploy  regenerate art + build only, X-Plane untouched (make_release.ps1 uses this)
param(
    [switch]$ArtOnly,
    [switch]$NoDeploy,
    [string]$XPlane = ""
)
$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
# The X-Plane 12 folder: -XPlane, else TORNADOXP_XPLANE, else the first line of xplane_path.txt in the project folder
# (a local file, not in git). Only needed to deploy.
if (-not $XPlane) { $XPlane = "$env:TORNADOXP_XPLANE".Trim() }
if (-not $XPlane -and (Test-Path "$root\xplane_path.txt")) { $XPlane = (Get-Content "$root\xplane_path.txt" -TotalCount 1).Trim() }
if (-not $XPlane -and -not $NoDeploy) {
    throw "Set your X-Plane 12 folder: put its path in xplane_path.txt in the project folder (or use -XPlane / TORNADOXP_XPLANE)."
}
$dest = if ($XPlane) { Join-Path $XPlane "Resources\plugins\TornadoXP" } else { "" }

python "$root\tools\gen_art.py" "$root\art"
if ($LASTEXITCODE -ne 0) { throw "Art generation failed" }
python "$root\tools\gen_map_icons.py" "$root\map\icons.png" | Out-Null
if ($LASTEXITCODE -ne 0) { throw "Map icon generation failed" }
# County / state outlines for the Radar Station window (US Census, public domain); made once
if (-not (Test-Path "$root\map\counties.bin")) { python "$root\tools\make_counties.py" | Out-Null }
# Town names for the Radar Station scope (US Census places + population, public domain); made once
if (-not (Test-Path "$root\map\places.txt")) { python "$root\tools\make_places.py" | Out-Null }
# Simulated test warnings (offline; tools/gen_warnings.py). Kept once made: delete the folder for new ones.
if (-not (Test-Path "$root\test_warnings")) {
    python "$root\tools\gen_warnings.py" "$root\test_warnings" | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "Test warning generation failed" }
}

if (-not $ArtOnly) {
    $cmake = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
    if (-not (Test-Path $cmake)) { $cmake = "cmake" }
    & $cmake -S $root -B "$root\build" -G "Visual Studio 17 2022" -A x64 | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed" }
    & $cmake --build "$root\build" --config Release | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "Build failed" }
}
if ($NoDeploy) { return }

New-Item -ItemType Directory -Force "$dest\art" | Out-Null
Copy-Item "$root\art\*" "$dest\art\" -Force
Write-Host "Art deployed to $dest\art"
if (Test-Path "$dest\test_warnings") { Remove-Item "$dest\test_warnings" -Recurse -Force }
Copy-Item "$root\test_warnings" "$dest\test_warnings" -Recurse -Force
Write-Host "Test warnings deployed to $dest\test_warnings"
# Historical radar scenarios (tools/radarscen.py; real past data, replayed offline). Mirrored: only changes copy.
if (Test-Path "$root\scenarios") {
    robocopy "$root\scenarios" "$dest\scenarios" /MIR /NFL /NDL /NJH /NJS /NP | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "Scenario copy failed" }
    $global:LASTEXITCODE = 0
    Write-Host "Scenarios deployed to $dest\scenarios"
}
New-Item -ItemType Directory -Force "$dest\map", "$dest\feed" | Out-Null
Copy-Item "$root\map\*" "$dest\map\" -Force
Copy-Item "$root\CREDITS.txt" "$dest\CREDITS.txt" -Force
Copy-Item "$root\README.md" "$dest\README.md" -Force
Copy-Item "$root\USER_GUIDE.md" "$dest\USER_GUIDE.md" -Force
Copy-Item "$root\LICENSE" "$dest\LICENSE.txt" -Force
# Tornado roar (our own, voicetest/roar_synth.py; src/roar.cpp)
New-Item -ItemType Directory -Force "$dest\sounds" | Out-Null
Copy-Item "$root\sounds\*.wav" "$dest\sounds\" -Force
# Outdoor warning sirens: positions (tools/sirens_build.py; OpenStreetMap ODbL + X-Plane streets), src/sirens.cpp
New-Item -ItemType Directory -Force "$dest\sirens" | Out-Null
Copy-Item "$root\sirens\sirens_us.txt" "$dest\sirens\" -Force
New-Item -ItemType Directory -Force "$dest\tools" | Out-Null
# Live mode (Go live): the live feed helper tools/tornadoxp_live.exe (C++, docs/PLAN_livefeed_cpp.md). No Python is
# shipped any more: remove the old scripts and the radar tool from earlier installs.
foreach ($old in "warnsim.py", "gen_warnings.py", "livefeed.py", "radarscen.py", "outlook.py", "tornadoxp_radar.exe", "__pycache__") {
    if (Test-Path "$dest\tools\$old") { Remove-Item "$dest\tools\$old" -Recurse -Force; Write-Host "Removed old $dest\tools\$old" }
}
Get-ChildItem "$dest\tools\tornadoxp_live.exe.old*" -ErrorAction SilentlyContinue | ForEach-Object {
    try { Remove-Item $_.FullName -Force -ErrorAction Stop } catch {}  # still running: leave it for next time
}
if (Test-Path "$root\build\tools\tornadoxp_live.exe") {
    try {
        Copy-Item "$root\build\tools\tornadoxp_live.exe" "$dest\tools\" -Force -ErrorAction Stop
    } catch {
        # the helper is running (live mode): move the running copy aside, the next Go live uses the new one
        Rename-Item "$dest\tools\tornadoxp_live.exe" ("tornadoxp_live.exe.old" + [DateTime]::Now.Ticks)
        Copy-Item "$root\build\tools\tornadoxp_live.exe" "$dest\tools\" -Force
    }
}
Write-Host "Map icons deployed; live feed helper in $dest\tools"
# Leftovers of the removed raymarched storm (2026-11-30): its shaders, slice bakes and noise cache.
foreach ($old in "shaders", "slices", "cache") {
    if (Test-Path "$dest\$old") { Remove-Item "$dest\$old" -Recurse -Force; Write-Host "Removed old $dest\$old" }
}

if (-not $ArtOnly) {
    New-Item -ItemType Directory -Force "$dest\win_x64" | Out-Null
    Get-ChildItem "$dest\win_x64\TornadoXP.xpl.old*" -ErrorAction SilentlyContinue | ForEach-Object {
        try { Remove-Item $_.FullName -Force -ErrorAction Stop } catch {}  # still loaded: leave it for next time
    }
    try {
        Copy-Item "$root\build\TornadoXP\win_x64\TornadoXP.xpl" "$dest\win_x64\TornadoXP.xpl" -Force -ErrorAction Stop
        Write-Host "Plugin deployed to $dest\win_x64"
    } catch {
        # X-Plane is running and has the plugin open. Windows still allows renaming a loaded DLL,
        # so move it aside and put the new one in place; X-Plane loads it on its next start.
        $old = "$dest\win_x64\TornadoXP.xpl.old" + (Get-Date -Format "HHmmss")
        Rename-Item "$dest\win_x64\TornadoXP.xpl" $old
        Copy-Item "$root\build\TornadoXP\win_x64\TornadoXP.xpl" "$dest\win_x64\TornadoXP.xpl" -Force
        Write-Warning "X-Plane is running: new plugin is in place, restart X-Plane to load it."
    }
}
