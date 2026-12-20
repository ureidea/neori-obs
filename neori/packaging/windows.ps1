# Run in a Visual Studio 2022 x64 developer environment. No system installs.
[CmdletBinding()]
param([string]$Output = "", [string]$MakeNSIS = "makensis.exe", [ValidateSet("plugin","engine","all")][string]$Component = "plugin")
$ErrorActionPreference = "Stop"
$root = (Resolve-Path "$PSScriptRoot/../..").Path
if (-not $Output) { $Output = Join-Path $root "release/neori-win-x64" }
$Output = [IO.Path]::GetFullPath($Output)
$cache = Join-Path $Output "deps"
$build = Join-Path $Output "build"
$stage = Join-Path $Output "neori"
if (Test-Path $stage) { throw "Choose an empty output directory using -Output" }
New-Item -ItemType Directory -Force -Path $cache | Out-Null

function Get-VerifiedFile([string]$url, [string]$hash) {
    $file = Join-Path $cache ($url.Split("/")[-1])
    if (!(Test-Path -LiteralPath $file)) {
        curl.exe --fail --location --retry 2 --output "$file.download" $url
        if ($LASTEXITCODE) { throw "Download failed: $url" }
        Move-Item -LiteralPath "$file.download" -Destination $file
    }
    if ((Get-FileHash -Algorithm SHA256 -LiteralPath $file).Hash -ne $hash) { throw "Check SHA256: $file" }
    return $file
}
$deps = Get-Content -Raw "$PSScriptRoot/dependencies.json" | ConvertFrom-Json
$version = (Get-Content "$root/neori/VERSION" -Raw).Trim()
function Installer([string]$part) {
    if ($part -ne "setup") {
        python -B "$PSScriptRoot/payload.py" $Output $part
        if ($LASTEXITCODE) { throw "Bad payload" }
        $script = "installer.nsi"
    } else { $script = "setup.nsi" }
    & $MakeNSIS /V2 "/DROOT=$Output" "/DCOMPONENT=$part" "/DNEORI_VERSION=$version" "$PSScriptRoot/$script"
    if ($LASTEXITCODE) { throw "NSIS failed" }
}
if ($Component -ne "engine") {
$obs = Get-VerifiedFile $deps.obs.url $deps.obs.sha256
$qt = Get-VerifiedFile $deps.qt.url $deps.qt.sha256
$src = ([IO.Path]::GetFileName($obs) -replace '\.tar\.gz$', '').ToLowerInvariant()
$qtDir = Join-Path $cache "qt"
New-Item -ItemType Directory -Force -Path $qtDir | Out-Null
tar.exe -xf $obs -C $cache "$src/libobs" "$src/frontend/api" "$src/deps/w32-pthreads"
if ($LASTEXITCODE) { throw "OBS headers" }
tar.exe -xf $qt -C $qtDir "include" "mkspecs/win32-msvc" "lib/Qt6Core.lib" "lib/Qt6Gui.lib" "lib/Qt6Widgets.lib" "lib/Qt6Network.lib"
if ($LASTEXITCODE) { throw "Qt headers" }
cmake -S "$root/neori" -B $build -G "Visual Studio 17 2022" -A x64 "-DOBS_SRC=$cache/$src" "-DOBS_QT=$qtDir"
if ($LASTEXITCODE) { throw "CMake configure" }
cmake --build $build --config Release --parallel
if ($LASTEXITCODE) { throw "CMake build" }
cmake --install $build --config Release --prefix $stage
if ($LASTEXITCODE) { throw "CMake install" }
$data = Join-Path $stage "data"
foreach ($name in @("app.neori.audio.json","GPL-2.0.txt","NOTICES.md")) {
    Copy-Item "$PSScriptRoot/$name" $data
}
python -B "$PSScriptRoot/check_chrome.py" $data
if ($LASTEXITCODE) { throw "Native Messaging registration mismatch" }
Installer "neori"
python -B "$PSScriptRoot/kit.py" --output $Output
if ($LASTEXITCODE) { throw "Source export failed" }
}
if ($Component -ne "plugin") {
$node = Get-VerifiedFile $deps.node.url $deps.node.sha256
$runtime = [IO.Path]::GetFileNameWithoutExtension($node)
tar.exe -xf $node -C $cache "$runtime/node.exe" "$runtime/LICENSE"
if ($LASTEXITCODE) { throw "Node runtime" }
$data = Join-Path $Output "engine"
if (Test-Path $data) { throw "Choose a new -Output" }
cmake -S "$root/neori/engine" -B "$Output/engine-build" -G "Visual Studio 17 2022" -A x64
if ($LASTEXITCODE) { throw "Engine configure" }
cmake --build "$Output/engine-build" --config Release
if ($LASTEXITCODE) { throw "Engine build" }
cmake --install "$Output/engine-build" --config Release --prefix $data
if ($LASTEXITCODE) { throw "Engine install" }
Copy-Item "$cache/$runtime/node.exe" $data
Copy-Item "$cache/$runtime/LICENSE" "$data/Node-LICENSE.txt"
foreach ($item in Get-Content "$PSScriptRoot/runtime.txt") {
    $target = Join-Path $data $item
    New-Item -ItemType Directory -Force -Path (Split-Path $target) | Out-Null
    Copy-Item -LiteralPath (Join-Path $root $item) -Destination $target
}
& "$data/neori-engine.exe" describe
if ($LASTEXITCODE) { throw "Runtime check" }
Installer "engine"
}
if ($Component -eq "all") { Installer "setup" }
Get-FileHash -Algorithm SHA256 "$Output/*.exe"
