<#
.SYNOPSIS
Builds a native Ardens VS Code extension package.

.PARAMETER NativePath
Packages an existing Ardens.exe, Ardens executable, AppImage, or macOS app bundle.
When omitted, the script builds the desktop debugger with CMake.

.PARAMETER Target
Selects the VS Code platform target. Defaults to the host OS and architecture.

.PARAMETER OutputPath
Sets the output filename. Defaults to out/Ardens_<target>.vsix in the repository.

.EXAMPLE
.\vscode-extension\build.ps1

.EXAMPLE
.\vscode-extension\build.ps1 -NativePath .\build\Release\Ardens.exe
#>
[CmdletBinding()]
param(
    [ValidateSet('win32-x64', 'linux-x64', 'darwin-x64', 'darwin-arm64')]
    [string]$Target,
    [string]$NativePath,
    [string]$OutputPath
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repo = Split-Path -Parent $PSScriptRoot
$platform = [System.Runtime.InteropServices.RuntimeInformation]
$isWindowsHost = $platform::IsOSPlatform([System.Runtime.InteropServices.OSPlatform]::Windows)
$hostOs = if ($isWindowsHost) { 'win32' }
    elseif ($platform::IsOSPlatform([System.Runtime.InteropServices.OSPlatform]::OSX)) { 'darwin' }
    elseif ($platform::IsOSPlatform([System.Runtime.InteropServices.OSPlatform]::Linux)) { 'linux' }
    else { throw 'Native VSIX packaging is supported on Windows, macOS, and Linux.' }
$hostTarget = "$hostOs-$($platform::OSArchitecture.ToString().ToLowerInvariant())"
if (!$Target) {
    $Target = $hostTarget
} else {
    $Target = $Target.ToLowerInvariant()
}
if ($isWindowsHost -and $Target -notlike 'win32-*') {
    throw 'Package macOS and Linux builds on a Unix host so vsce preserves executable permissions.'
}

$binaryName = switch -Wildcard ($Target) {
    'win32-*' { 'Ardens.exe' }
    'darwin-*' { 'Ardens.app' }
    'linux-*' { 'Ardens' }
}
$vsce = if ($isWindowsHost) { Get-Command vsce.cmd -ErrorAction SilentlyContinue }
if (!$vsce) { $vsce = Get-Command vsce -ErrorAction Stop }

if (!$NativePath) {
    if ($Target -ne $hostTarget -and !($hostOs -eq 'darwin' -and $Target -like 'darwin-*')) {
        throw "Use -NativePath with a prebuilt Ardens debugger to package $Target on $hostTarget."
    }
    $buildDir = Join-Path $repo "build-vsix/$Target"
    $configure = @('-S', $repo, '-B', $buildDir, '-DCMAKE_BUILD_TYPE=Release',
        '-DARDENS_DEBUGGER=ON', '-DARDENS_ELF_DEBUG=ON', '-DARDENS_LIBRETRO=OFF',
        '-DARDENS_PLAYER=OFF', '-DARDENS_FLASHCART=OFF')
    if ($Target -like 'darwin-*') {
        $arch = if ($Target -eq 'darwin-arm64') { 'arm64' } else { 'x86_64' }
        $configure += "-DCMAKE_OSX_ARCHITECTURES=$arch"
    }
    & cmake @configure
    if ($LASTEXITCODE -ne 0) { throw 'CMake configuration failed.' }
    & cmake --build $buildDir --config Release --target Ardens --parallel
    if ($LASTEXITCODE -ne 0) { throw 'The Ardens desktop debugger build failed.' }

    $NativePath = Join-Path $buildDir "Release/$binaryName"
    if (!(Test-Path -LiteralPath $NativePath)) { $NativePath = Join-Path $buildDir $binaryName }
}

$nativeItem = Get-Item -LiteralPath $NativePath
if ($Target -eq 'linux-x64' -and $nativeItem.Extension -ieq '.AppImage') {
    $binaryName = 'Ardens.AppImage'
}
$executableName = $binaryName
if ($binaryName -eq 'Ardens.app') {
    if (!$nativeItem.PSIsContainer -or !(Test-Path -LiteralPath (Join-Path $nativeItem.FullName 'Contents/MacOS/Ardens') -PathType Leaf)) {
        throw 'The macOS package requires an Ardens.app bundle containing Contents/MacOS/Ardens.'
    }
    $executableName = 'Ardens.app/Contents/MacOS/Ardens'
} elseif ($nativeItem.PSIsContainer) {
    throw "The $Target package requires a native executable file."
}

if (!$OutputPath) { $OutputPath = Join-Path $repo "out/Ardens_$Target.vsix" }
$output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputPath)
if ([System.IO.Path]::GetExtension($output) -ine '.vsix') { throw 'OutputPath must end in .vsix.' }
$outputDir = [System.IO.Directory]::CreateDirectory([System.IO.Path]::GetDirectoryName($output)).FullName
$stage = Join-Path $outputDir "ardens-vsix-$([guid]::NewGuid().ToString('N'))"
$null = [System.IO.Directory]::CreateDirectory($stage)
try {
    $manifestPath = Join-Path $PSScriptRoot 'package.json'
    $manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
    Copy-Item -LiteralPath $manifestPath -Destination $stage
    foreach ($entry in $manifest.files) {
        if ($entry -ne 'bin/') {
            Copy-Item -LiteralPath (Join-Path $PSScriptRoot $entry) -Destination $stage -Recurse
        }
    }
    $bin = Join-Path $stage 'bin'
    $null = [System.IO.Directory]::CreateDirectory($bin)
    Copy-Item -LiteralPath $nativeItem.FullName -Destination (Join-Path $bin $binaryName) -Recurse
    if ($Target -notlike 'win32-*') {
        & chmod +x (Join-Path $bin $executableName)
        if ($LASTEXITCODE -ne 0) { throw 'Could not mark the staged Ardens binary executable.' }
    }

    $package = Join-Path $stage 'Ardens.vsix'
    Push-Location -LiteralPath $stage
    try {
        & $vsce package --no-dependencies --target $Target --out $package
        if ($LASTEXITCODE -ne 0) { throw "VSIX packaging failed for $Target." }
    } finally {
        Pop-Location
    }
    Move-Item -LiteralPath $package -Destination $output -Force
    Write-Host "Built $output"
} finally {
    $stageItem = Get-Item -LiteralPath $stage -ErrorAction SilentlyContinue
    if ($stageItem -and $stageItem.PSIsContainer -and $stageItem.FullName -ceq $stage -and
        !($stageItem.Attributes -band [System.IO.FileAttributes]::ReparsePoint)) {
        Remove-Item -LiteralPath $stageItem.FullName -Recurse -Force
    }
}
