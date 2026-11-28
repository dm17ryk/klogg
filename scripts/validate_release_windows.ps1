# Validates the Windows packages of one architecture: each installer runs, so this runs on a
# host of that architecture (ci-release.yml: x64 on windows-2022, arm64 on windows-11-arm).
param(
    [ValidateSet("x64", "arm64")]
    [string]$Architecture = "x64"
)

$ErrorActionPreference = "Stop"
$preinstalledValidator = Join-Path $PSScriptRoot "plugins/validate_preinstalled.py"
# Exit code of a setup started on a PC it was not built for (cilogg.nsi, #215).
$wrongPlatformExitCode = 8

function Assert-PathExists {
    param(
        [string]$Path,
        [string]$Message
    )

    if (-not (Test-Path -LiteralPath $Path)) {
        throw $Message
    }
}

function Expand-ArchiveWith7Zip {
    param(
        [string]$Archive,
        [string]$Destination
    )

    if (Test-Path -LiteralPath $Destination) {
        Remove-Item -LiteralPath $Destination -Recurse -Force
    }

    New-Item -ItemType Directory -Path $Destination | Out-Null
    if (Get-Command 7z -ErrorAction SilentlyContinue) {
        & 7z x "-o$Destination" -y $Archive | Out-Null
        if ($LASTEXITCODE -ne 0) {
            throw "Failed to extract archive: $Archive"
        }
    } else {
        # A runner image without 7-Zip (windows-11-arm): the portable package is a plain zip.
        Expand-Archive -LiteralPath $Archive -DestinationPath $Destination -Force
    }
}

# The operating system's architecture, also when this PowerShell runs emulated.
function Get-HostArchitecture {
    $value = (Get-ItemProperty -LiteralPath 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Environment').PROCESSOR_ARCHITECTURE
    switch ($value) {
        "AMD64" { return "x64" }
        "ARM64" { return "arm64" }
        default { return $value }
    }
}

function Assert-KloggDeployment {
    param(
        [string]$Root,
        [string]$Context
    )

    Assert-PathExists (Join-Path $Root "cilogg.exe") "$Context is missing cilogg.exe"
    Assert-PathExists (Join-Path $Root "Qt6Sql.dll") "$Context is missing Qt6Sql.dll"
    Assert-PathExists (Join-Path $Root "sqldrivers\\qsqlite.dll") "$Context is missing qsqlite.dll"
    Assert-PathExists (Join-Path $Root "python_runtime\\klogg\\__init__.py") "$Context is missing python_runtime"
    Assert-PathExists (Join-Path $Root "platforms\\qwindows.dll") "$Context is missing qwindows.dll"
    & python $preinstalledValidator (Join-Path $Root "plugins")
    if ($LASTEXITCODE -ne 0) {
        throw "$Context has an invalid preinstalled plugin payload"
    }
}

function Resolve-KloggRoot {
    param(
        [string]$ExtractedRoot,
        [string]$Context
    )

    $candidates = @(
        $ExtractedRoot,
        (Join-Path $ExtractedRoot "release")
    ) | Where-Object { Test-Path -LiteralPath $_ }

    foreach ($candidate in $candidates) {
        if (Test-Path -LiteralPath (Join-Path $candidate "cilogg.exe")) {
            return $candidate
        }
    }

    $nested = Get-ChildItem -Path $ExtractedRoot -Recurse -Filter "cilogg.exe" -File -ErrorAction SilentlyContinue |
        Select-Object -First 1 -ExpandProperty DirectoryName
    if ($nested) {
        return $nested
    }

    throw "$Context is missing cilogg.exe"
}

# After a failed silent install, prints the end of setup's own log (cilogg.nsi writes it in
# UTF-16 into the installation folder) and its report of blocking processes, so the failing step
# shows in the job output instead of only an exit code (#221).
function Write-InstallerLog {
    param(
        [string]$InstallDir,
        [string]$Context,
        [int]$Tail = 80
    )

    $log = Join-Path $InstallDir "cilogg-installer.log"
    if (Test-Path -LiteralPath $log) {
        $lines = @(Get-Content -LiteralPath $log -Encoding Unicode)
        $shown = [Math]::Min($Tail, $lines.Count)
        Write-Host "----- $Context installer log ($log), last $shown of $($lines.Count) lines -----"
        $lines | Select-Object -Last $Tail | ForEach-Object { Write-Host $_ }
        Write-Host "----- end of $Context installer log -----"
    } else {
        Write-Host "$Context wrote no installer log ($log): setup stopped before preparing the folder."
    }

    $report = Join-Path $InstallDir "cilogg-installer-report.txt"
    if (Test-Path -LiteralPath $report) {
        Write-Host "----- $Context installer report ($report) -----"
        Get-Content -LiteralPath $report -Encoding UTF8 | ForEach-Object { Write-Host $_ }
        Write-Host "----- end of $Context installer report -----"
    }
}

$hostArchitecture = Get-HostArchitecture
if ($hostArchitecture -ne $Architecture) {
    throw "The $Architecture packages run their installer: validate them on a $Architecture host, not on this $hostArchitecture one"
}

$allPackageDirs = @(Get-ChildItem -Path "." -Directory -Filter "packages-windows-*")
if (-not $allPackageDirs) {
    throw "No Windows package directories found"
}
$packageDirs = @($allPackageDirs | Where-Object { $_.Name -like "packages-windows-$Architecture-*" })
if (-not $packageDirs) {
    throw "No $Architecture Windows package directory found among: $($allPackageDirs.Name -join ', ')"
}

# On an x64 PC, an arm64 setup must refuse at once with its own exit code, before writing
# anything (#215). Its full validation runs on an arm64 host.
if ($Architecture -eq "x64") {
    foreach ($packageDir in @($allPackageDirs | Where-Object { $_.Name -like "packages-windows-arm64-*" })) {
        $installer = Get-ChildItem -Path $packageDir.FullName -Filter "*-setup.exe" | Select-Object -First 1
        if (-not $installer) {
            throw "Installer not found in $($packageDir.FullName)"
        }
        $refusedDir = Join-Path $env:RUNNER_TEMP ("refused_" + $packageDir.Name)
        if (Test-Path -LiteralPath $refusedDir) {
            Remove-Item -LiteralPath $refusedDir -Recurse -Force
        }
        $process = Start-Process -FilePath $installer.FullName -ArgumentList "/S", "/D=$refusedDir" -Wait -PassThru
        if ($process.ExitCode -ne $wrongPlatformExitCode) {
            Write-InstallerLog -InstallDir $refusedDir -Context $installer.Name
            throw "$($installer.Name) on this x64 host should exit with $wrongPlatformExitCode (wrong platform), got $($process.ExitCode)"
        }
        if ((Test-Path -LiteralPath $refusedDir) -and @(Get-ChildItem -LiteralPath $refusedDir -Recurse -Force).Count -ne 0) {
            throw "$($installer.Name) wrote into $refusedDir although it refused to install"
        }
        Write-Host "$($installer.Name) refused this x64 host with exit code $wrongPlatformExitCode, as expected."
    }
}

foreach ($packageDir in $packageDirs) {
    $portableZip = Get-ChildItem -Path $packageDir.FullName -Filter "*-portable.zip" | Select-Object -First 1
    $installer = Get-ChildItem -Path $packageDir.FullName -Filter "*-setup.exe" | Select-Object -First 1

    if (-not $portableZip) {
        throw "Portable archive not found in $($packageDir.FullName)"
    }
    if (-not $installer) {
        throw "Installer not found in $($packageDir.FullName)"
    }

    $portableExtractDir = Join-Path $env:RUNNER_TEMP ("portable_" + $packageDir.Name)
    Expand-ArchiveWith7Zip -Archive $portableZip.FullName -Destination $portableExtractDir
    $portableRoot = Resolve-KloggRoot -ExtractedRoot $portableExtractDir -Context "$($portableZip.Name) portable package"
    Assert-KloggDeployment -Root $portableRoot -Context "$($portableZip.Name) portable package"

    $installDir = Join-Path $env:RUNNER_TEMP ("install_" + $packageDir.Name)
    if (Test-Path -LiteralPath $installDir) {
        Remove-Item -LiteralPath $installDir -Recurse -Force
    }
    New-Item -ItemType Directory -Path $installDir | Out-Null

    $process = Start-Process -FilePath $installer.FullName `
                             -ArgumentList "/S", "/D=$installDir" `
                             -Wait `
                             -PassThru
    if ($process.ExitCode -ne 0) {
        Write-InstallerLog -InstallDir $installDir -Context $installer.Name
        throw "Silent install failed for $($installer.Name) with exit code $($process.ExitCode)"
    }

    Assert-KloggDeployment -Root $installDir -Context "$($installer.Name) installed image"

    $uninstaller = Join-Path $installDir "Uninstall.exe"
    if (Test-Path -LiteralPath $uninstaller) {
        Start-Process -FilePath $uninstaller -ArgumentList "/S" -Wait | Out-Null
    }
}

Write-Host "Windows $Architecture release validation passed."
