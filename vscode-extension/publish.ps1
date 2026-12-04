<#
.SYNOPSIS
Publishes the native Ardens VSIX packages from the latest GitHub release.

.PARAMETER AzureCredential
Uses Microsoft Entra credentials. By default, vsce uses VSCE_PAT or a Marketplace token saved by vsce login.

.EXAMPLE
.\vscode-extension\publish.ps1 -WhatIf

Downloads and validates the packages without publishing.
#>
[CmdletBinding(SupportsShouldProcess)]
param(
    [string]$Repository = 'tiberiusbrown/Ardens',
    [switch]$AzureCredential
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Get-VsixIdentity {
    param([string]$Path)

    $archive = [System.IO.Compression.ZipFile]::OpenRead($Path)
    try {
        $entry = $archive.GetEntry('extension.vsixmanifest')
        if ($null -eq $entry) {
            throw "Missing extension.vsixmanifest in $Path."
        }
        $reader = [System.IO.StreamReader]::new($entry.Open())
        try {
            $manifest = [xml]$reader.ReadToEnd()
        } finally {
            $reader.Dispose()
        }
        $identity = $manifest.SelectSingleNode(
            '/*[local-name()="PackageManifest"]/*[local-name()="Metadata"]/*[local-name()="Identity"]')
        if ($null -eq $identity) {
            throw "Missing package identity in $Path."
        }
        return [pscustomobject]@{
            Publisher = $identity.GetAttribute('Publisher')
            Name = $identity.GetAttribute('Id')
            Version = $identity.GetAttribute('Version')
            Target = $identity.GetAttribute('TargetPlatform')
        }
    } finally {
        $archive.Dispose()
    }
}

$extension = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'package.json') -Raw | ConvertFrom-Json
$extensionId = "$($extension.publisher).$($extension.name)"
$targets = 'win32-x64', 'linux-x64', 'darwin-x64', 'darwin-arm64'
$github = Get-Command gh -ErrorAction Stop

# With no tag, gh selects GitHub's latest release. Use its exact tag for the download.
$releaseJson = & $github release view --repo $Repository --json tagName,assets
if ($LASTEXITCODE -ne 0) {
    throw "GitHub CLI could not look up the latest release from $Repository (exit code $LASTEXITCODE)."
}
$release = ($releaseJson -join "`n") | ConvertFrom-Json
$tag = $release.tagName
$assetNames = foreach ($asset in $release.assets) { $asset.name }
$missing = foreach ($target in $targets) {
    $filename = "Ardens_$target.vsix"
    if ($filename -cnotin $assetNames) { $filename }
}
if ($missing) {
    throw "GitHub release $tag is missing native VSIX assets: $($missing -join ', ')."
}

Add-Type -AssemblyName System.IO.Compression.FileSystem
$stage = Join-Path ([System.IO.Path]::GetTempPath()) "ardens-vsix-$([guid]::NewGuid().ToString('N'))"
$null = [System.IO.Directory]::CreateDirectory($stage)
try {
    $patterns = foreach ($target in $targets) { '--pattern'; "Ardens_$target.vsix" }
    & $github release download $tag --repo $Repository --dir $stage @patterns
    if ($LASTEXITCODE -ne 0) {
        throw "Could not download the VSIX packages for GitHub release $tag."
    }

    $version = $null
    $packages = foreach ($target in $targets) {
        $packagePath = Join-Path $stage "Ardens_$target.vsix"
        $identity = Get-VsixIdentity -Path $packagePath
        if ($identity.Publisher -cne $extension.publisher -or $identity.Name -cne $extension.name) {
            throw "Expected $extensionId in $packagePath. Found $($identity.Publisher).$($identity.Name)."
        }
        if ($identity.Target -cne $target) {
            throw "Expected target $target in $packagePath. Found '$($identity.Target)'."
        }
        if (-not $identity.Version -or ($version -and $identity.Version -cne $version)) {
            throw "The VSIX packages for GitHub release $tag must all have the same version."
        }
        $version = $identity.Version
        $packagePath
    }

    Write-Host "Validated all four $extensionId $version packages from GitHub release $tag."
    if (!$PSCmdlet.ShouldProcess("$extensionId $version", 'Publish four native VSIX packages to the Marketplace')) {
        return
    }

    $vsce = Get-Command vsce.cmd -ErrorAction SilentlyContinue
    if (!$vsce) { $vsce = Get-Command vsce -ErrorAction Stop }
    $authorization = @()
    if ($AzureCredential) {
        $authorization = @('--azure-credential')
        # vsce checks VSCE_PAT before --azure-credential.
        $savedVscePat = $env:VSCE_PAT
        $env:VSCE_PAT = $null
    }

    try {
        & $vsce verify-pat $extension.publisher @authorization
        if ($LASTEXITCODE -ne 0) {
            throw "Could not verify Marketplace access for $($extension.publisher). Check your publishing credentials."
        }

        # An interrupted publish can be retried for the same version and targets.
        & $vsce publish @authorization --skip-duplicate --packagePath @packages
        if ($LASTEXITCODE -ne 0) {
            throw "Marketplace publishing failed for $extensionId $version. Re-run to publish any remaining targets."
        }
    } finally {
        if ($AzureCredential) { $env:VSCE_PAT = $savedVscePat }
    }
} finally {
    try {
        foreach ($file in [System.IO.Directory]::EnumerateFiles($stage)) {
            [System.IO.File]::Delete($file)
        }
        [System.IO.Directory]::Delete($stage)
    } catch {
        Write-Warning "Could not clean up temporary VSIX files in $stage. $($_.Exception.Message)"
    }
}
