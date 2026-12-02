# Update meshoptimizer sources from https://github.com/zeux/meshoptimizer

param(
    [string]$Ref = "",
    [switch]$IncludeClusterLod,
    [string]$Destination = "$PSScriptRoot\tools\baker\external\meshoptimizer",
    [string]$TempDir = "$env:TEMP\meshoptimizer-update"
)

$RepoUrl = "https://github.com/zeux/meshoptimizer.git"
$VersionPattern = '#define\s+MESHOPTIMIZER_VERSION\s+(\d+)'

function Get-MeshoptimizerVersion([string]$HeaderPath) {
    $match = Select-String -Path $HeaderPath -Pattern $VersionPattern | Select-Object -First 1
    if ($null -eq $match) {
        return $null
    }
    return $match.Matches[0].Groups[1].Value
}

function Remove-TempDirectory([string]$Path) {
    if (-not (Test-Path $Path)) {
        return
    }
    try {
        Remove-Item -Recurse -Force $Path -ErrorAction Stop
    }
    catch {
        Get-ChildItem -Path $Path -Recurse -Force | ForEach-Object { $_.Attributes = 'Normal' }
        Remove-Item -Recurse -Force $Path
    }
}

Write-Host "Updating meshoptimizer sources..." -ForegroundColor Cyan

$locationPushed = $false

try {
    $destinationHeader = Join-Path $Destination "meshoptimizer.h"
    if (-not (Test-Path $Destination -PathType Container) -or -not (Test-Path $destinationHeader -PathType Leaf)) {
        throw "Destination '$Destination' is not a meshoptimizer directory"
    }

    $oldVersion = Get-MeshoptimizerVersion $destinationHeader
    if ($null -eq $oldVersion) {
        $oldVersion = "unknown"
    }
    Write-Host "Destination: $Destination" -ForegroundColor Yellow

    if ([string]::IsNullOrEmpty($Ref)) {
        $latestTagLine = $null
        $lsRemoteOutput = & git ls-remote --tags --refs --sort=-v:refname $RepoUrl "v*"
        if ($LASTEXITCODE -eq 0 -and $lsRemoteOutput) {
            $latestTagLine = @($lsRemoteOutput)[0]
        }
        if ($latestTagLine) {
            $Ref = ($latestTagLine -split "\s+")[1] -replace '^refs/tags/', ''
        }
        else {
            $Ref = "master"
            Write-Host "Could not resolve the latest tag; falling back to master" -ForegroundColor Yellow
        }
    }
    Write-Host "Ref: $Ref" -ForegroundColor Yellow

    Remove-TempDirectory $TempDir
    New-Item -ItemType Directory -Path $TempDir | Out-Null

    Write-Host "Cloning meshoptimizer repository..." -ForegroundColor Yellow
    & git clone --filter=blob:none --sparse --branch $Ref $RepoUrl $TempDir
    if ($LASTEXITCODE -ne 0) { throw "Failed to clone repository at ref '$Ref'" }

    $sparsePaths = @("/src/")
    if ($IncludeClusterLod) {
        $sparsePaths += "/demo/clusterlod.h"
    }
    Push-Location $TempDir
    $locationPushed = $true
    & git sparse-checkout set --no-cone @sparsePaths
    if ($LASTEXITCODE -ne 0) { throw "Failed to sparse-checkout" }
    Pop-Location
    $locationPushed = $false

    $upstreamSrcDir = Join-Path $TempDir "src"
    $upstreamHeader = Join-Path $upstreamSrcDir "meshoptimizer.h"
    if (-not (Test-Path $upstreamHeader -PathType Leaf)) {
        throw "src/meshoptimizer.h does not exist at ref $Ref"
    }
    $newVersion = Get-MeshoptimizerVersion $upstreamHeader
    if ($null -eq $newVersion) {
        throw "src/meshoptimizer.h at ref $Ref has no MESHOPTIMIZER_VERSION macro"
    }

    $clusterLodSource = Join-Path $TempDir "demo\clusterlod.h"
    if ($IncludeClusterLod -and -not (Test-Path $clusterLodSource -PathType Leaf)) {
        throw "demo/clusterlod.h does not exist at ref $Ref"
    }

    $upstreamFiles = @(Get-ChildItem -Path $upstreamSrcDir -File | Where-Object { $_.Extension -in ".cpp", ".h" })
    $upstreamNames = @($upstreamFiles | ForEach-Object { $_.Name })
    $existingNames = @(Get-ChildItem -Path $Destination -File |
        Where-Object { $_.Extension -in ".cpp", ".h" -and $_.Name -ne "clusterlod.h" } |
        ForEach-Object { $_.Name })

    $addedUpstream = @($upstreamNames | Where-Object { $existingNames -notcontains $_ })
    $keptNotUpstream = @($existingNames | Where-Object { $upstreamNames -notcontains $_ })
    $updatedCount = @($upstreamNames | Where-Object { $existingNames -contains $_ }).Count

    Write-Host "Copying sources to $Destination..." -ForegroundColor Yellow
    foreach ($file in $upstreamFiles) {
        Copy-Item -Path $file.FullName -Destination (Join-Path $Destination $file.Name) -Force
    }
    if ($IncludeClusterLod) {
        Copy-Item -Path $clusterLodSource -Destination (Join-Path $Destination "clusterlod.h") -Force
    }

    Write-Host "meshoptimizer version: $oldVersion -> $newVersion" -ForegroundColor Green
    Write-Host "Updated files: $updatedCount" -ForegroundColor Green

    foreach ($name in $addedUpstream) {
        Write-Host "WARNING: $name was added upstream and is new in the destination" -ForegroundColor Yellow
        if ($name -like "*.cpp") {
            Write-Host "WARNING: Baker.vcxproj lists meshoptimizer sources explicitly; add a ClCompile item for $name with WarningLevel=TurnOffAllWarnings and SDLCheck=false (Tests.vcxproj picks it up via its wildcard)" -ForegroundColor Yellow
        }
    }
    foreach ($name in $keptNotUpstream) {
        Write-Host "WARNING: $name is not in upstream (local-only or removed upstream; left in place)" -ForegroundColor Yellow
        if ($name -like "*.cpp") {
            Write-Host "WARNING: $name is still compiled by Baker.vcxproj and the Tests wildcard; if it was removed upstream, delete it by hand together with its vcxproj item" -ForegroundColor Yellow
        }
    }

    if ($IncludeClusterLod) {
        Write-Host "clusterlod.h -> $Destination\clusterlod.h (header-only; include it from one .cpp with its implementation define to use it)" -ForegroundColor Yellow
    }

    Write-Host "[OK] meshoptimizer sources updated successfully!" -ForegroundColor Green
    Write-Host "Location: $Destination" -ForegroundColor Green
}
catch {
    Write-Host "[ERROR] $_" -ForegroundColor Red
    exit 1
}
finally {
    if ($locationPushed) {
        Pop-Location
    }
    Remove-TempDirectory $TempDir
}
