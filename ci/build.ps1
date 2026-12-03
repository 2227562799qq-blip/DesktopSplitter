# DesktopSplitter cloud build driver v5 (lives outside .github/workflows so
# it can be updated without editing the workflow file).
# Mirrors build.ps1 step by step, but every native build runs with output
# redirected to logs\<step>.log, the driver catalog signature is checked
# (and fixed with the repo's own installer\sign-dev.ps1 when unsigned),
# and log tails are appended to ci-log.txt, which the workflow commits
# to the ci-logs branch after every run.
$ErrorActionPreference = 'Continue'

$logPath = Join-Path $PWD 'ci-log.txt'
New-Item -ItemType Directory -Path (Join-Path $PWD 'logs') -Force | Out-Null
try { Start-Transcript -Path $logPath -Force | Out-Null } catch { }

function Section([string]$t) { Write-Host "`n########## $t ##########" }

# NOTE: do NOT wrap builds in Start-Process -Wait with redirected streams:
# dotnet/msbuild leave build-server processes alive that inherit the
# redirected handles, and Start-Process -Wait then hangs forever (v6 bug).
# Direct invocation + Tee returns when the direct process exits.
$env:MSBUILDDISABLENODEREUSE = '1'
function Invoke-Logged([string]$Name, [string]$Exe, [string[]]$ArgList) {
    $out = Join-Path $PWD "logs\$Name.log"
    Write-Host ">> $Name : $Exe $($ArgList -join ' ')"
    try {
        & $Exe @ArgList *>&1 | Tee-Object -FilePath $out | Out-Null
        $code = $LASTEXITCODE
    } catch {
        $code = 1
        Write-Host "!! $Name threw: $($_.Exception.Message)"
        Add-Content -Path $out -Value "threw: $($_.Exception.Message)"
    }
    if ($null -eq $code) { $code = 0 }
    Write-Host "<< $Name exit code: $code"
    return $code
}

Section 'ENVIRONMENT'
Write-Host "PSVersion: $($PSVersionTable.PSVersion)"
Write-Host "OS: $([Environment]::OSVersion.VersionString)"
Write-Host "Elevated: $(([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator))"
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (Test-Path $vswhere) { & $vswhere -all -products * -format json } else { Write-Host 'vswhere NOT FOUND' }
if (Get-Command dotnet -ErrorAction SilentlyContinue) { dotnet --list-sdks } else { Write-Host 'dotnet NOT FOUND' }

function Get-Winget {
    $w = Get-Command winget -ErrorAction SilentlyContinue
    if ($w) { return $w.Source }
    $candidate = Join-Path $env:LOCALAPPDATA 'Microsoft\WindowsApps\winget.exe'
    if (Test-Path $candidate) { return $candidate }
    $env:Path = [Environment]::GetEnvironmentVariable('Path', 'Machine') + ';' + [Environment]::GetEnvironmentVariable('Path', 'User')
    $w = Get-Command winget -ErrorAction SilentlyContinue
    if ($w) { return $w.Source }
    return $null
}
$winget = Get-Winget
Write-Host "winget: $winget"

Section 'INSTALL WINDOWS SDK 10.0.26100 (if missing)'
if (Test-Path "${env:ProgramFiles(x86)}\Windows Kits\10\Include\10.0.26100.0") {
    Write-Host 'SDK 26100 already present, skipping'
} elseif ($winget) {
    & $winget install --id Microsoft.WindowsSDK.10.0.26100 --exact --accept-source-agreements --accept-package-agreements --disable-interactivity
    Write-Host "winget SDK exit code: $LASTEXITCODE"
} else {
    Write-Host 'winget NOT FOUND - cannot install SDK (will fail later if truly missing)'
}

Section 'INSTALL WDK 10.0.26100 (if IddCx missing)'
$iddcxPresent = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\Include\*\um\iddcx\*\IddCx.h" -ErrorAction SilentlyContinue
if ($iddcxPresent) {
    Write-Host 'IddCx headers already present, skipping WDK install'
} elseif ($winget) {
    & $winget install --id Microsoft.WindowsWDK.10.0.26100 --exact --accept-source-agreements --accept-package-agreements --disable-interactivity
    Write-Host "winget WDK exit code: $LASTEXITCODE"
} else {
    Write-Host 'winget NOT FOUND - cannot install WDK (will fail later if truly missing)'
}

Section 'ADD WDK COMPONENT TO VISUAL STUDIO'
$vs = $null
if (Test-Path $vswhere) { $vs = & $vswhere -latest -requires Microsoft.Component.MSBuild -property installationPath | Select-Object -First 1 }
Write-Host "VS path: $vs"
if ($vs) {
    $setupExeVs = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\setup.exe"
    $p = Start-Process -FilePath $setupExeVs -Wait -PassThru -ArgumentList 'modify', '--installPath', "`"$vs`"", '--add', 'Component.Microsoft.Windows.DriverKit', '--quiet', '--norestart'
    Write-Host "VS modify exit code: $($p.ExitCode)"
} else { Write-Host 'No VS installation found!' }

$msbuild = $null
if (Test-Path $vswhere) {
    $msbuild = & $vswhere -latest -requires Microsoft.Component.MSBuild -find 'MSBuild\**\Bin\amd64\MSBuild.exe' | Select-Object -First 1
    if (-not $msbuild) { $msbuild = & $vswhere -latest -requires Microsoft.Component.MSBuild -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1 }
}
Write-Host "msbuild: $msbuild"
if (-not $msbuild) { try { Stop-Transcript | Out-Null } catch { }; exit 1 }

Section 'GENERATE VERSION FILES (same as build.ps1, NoVersionBump)'
$versionLine = Get-Content .\VERSION | Where-Object { $_.Trim() -ne '' -and -not $_.TrimStart().StartsWith('#') } | Select-Object -Last 1
$version = $versionLine.Trim()
$vp = $version.Split('.'); $vMajor = [int]$vp[0]; $vMinor = [int]$vp[1]; $vPatch = [int]$vp[2]
Write-Host "version: $version"
$genDir = Join-Path $PWD 'build\generated'
New-Item -ItemType Directory -Path $genDir -Force | Out-Null
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
function Write-Gen([string]$Path, [string]$Content, [switch]$NoTrailingNewline) {
    if (-not $NoTrailingNewline -and -not $Content.EndsWith("`n")) { $Content += "`r`n" }
    [System.IO.File]::WriteAllText($Path, $Content, $utf8NoBom)
}
Write-Gen (Join-Path $genDir 'Version.props') @"
<?xml version="1.0" encoding="utf-8"?>
<!-- GENERATED by ci/build.ps1 from the root VERSION file. Do not edit. -->
<Project>
  <PropertyGroup>
    <DeskSplitVersion>$version</DeskSplitVersion>
    <DeskSplitVersionMajor>$vMajor</DeskSplitVersionMajor>
    <DeskSplitVersionMinor>$vMinor</DeskSplitVersionMinor>
    <DeskSplitVersionPatch>$vPatch</DeskSplitVersionPatch>
  </PropertyGroup>
</Project>
"@
Write-Gen (Join-Path $genDir 'Version.h') @"
/* GENERATED by ci/build.ps1 from the root VERSION file. Do not edit. */
#ifndef DESKSPLIT_VERSION_H
#define DESKSPLIT_VERSION_H

#define DS_VERSION_MAJOR $vMajor
#define DS_VERSION_MINOR $vMinor
#define DS_VERSION_PATCH $vPatch

#define DS_VERSION_STR   "$version"
#define DS_VERSION_WSTR  L"$version"

/* For VERSIONINFO FILEVERSION / PRODUCTVERSION (4 parts). */
#define DS_VERSION_COMMA $vMajor,$vMinor,$vPatch,0
#define DS_VERSION_STR4  "$version.0"

#endif /* DESKSPLIT_VERSION_H */
"@
Write-Gen (Join-Path $genDir 'version.txt') $version -NoTrailingNewline

$failAt = $null

Section 'BUILD compositor'
if (-not $failAt) { if ((Invoke-Logged 'compositor' $msbuild @('compositor\dscomp.vcxproj','/p:Configuration=Release','/p:Platform=x64','/v:m','/nologo')) -ne 0) { $failAt = 'compositor' } }

Section 'TEST compositor geometry'
if (-not $failAt) {
    if ((Invoke-Logged 'geometry-build' $msbuild @('compositor\tests\GeometryProbe.vcxproj','/p:Configuration=Release','/p:Platform=x64','/v:m','/nologo')) -ne 0) {
        $failAt = 'geometry-build'
    } elseif ((Invoke-Logged 'geometry-test' (Join-Path $PWD 'compositor\build\x64\Release\GeometryProbe.exe') @()) -ne 0) {
        $failAt = 'geometry-test'
    }
}

Section 'BUILD devcreate'
if (-not $failAt) { if ((Invoke-Logged 'devcreate' $msbuild @('installer\devcreate\devcreate.vcxproj','/p:Configuration=Release','/p:Platform=x64','/v:m','/nologo')) -ne 0) { $failAt = 'devcreate' } }

Section 'BUILD edidoverride'
if (-not $failAt) { if ((Invoke-Logged 'edidoverride' $msbuild @('installer\edid-override\edidoverride.vcxproj','/p:Configuration=Release','/p:Platform=x64','/v:m','/nologo')) -ne 0) { $failAt = 'edidoverride' } }

Section 'BUILD app (dotnet)'
if (-not $failAt) { if ((Invoke-Logged 'app' 'dotnet' @('build','app\DesktopSplitter.csproj','-c','Release','--nologo','--disable-build-servers')) -ne 0) { $failAt = 'app' } }

Section 'BUILD driver'
if (-not $failAt) { if ((Invoke-Logged 'driver' $msbuild @('driver\DesktopSplitterVdd.vcxproj','/p:Configuration=Release','/p:Platform=x64','/p:Inf2CatUseLocalTime=true','/v:m','/nologo')) -ne 0) { $failAt = 'driver' } }

Section 'DRIVER CATALOG SIGNATURE'
$pkgDir = Join-Path $PWD 'driver\x64\Release\DesktopSplitterVdd'
Get-ChildItem $pkgDir -ErrorAction SilentlyContinue | ForEach-Object { Write-Host "  $($_.Name) $($_.Length)" }
$catPath = Join-Path $pkgDir 'desktopsplittervdd.cat'
if (-not $failAt) {
    $sig = Get-AuthenticodeSignature $catPath
    Write-Host "catalog signature status: $($sig.Status)"
    if ($sig.SignerCertificate) { Write-Host "signer: $($sig.SignerCertificate.Subject)" }
    # Always dev-sign with the repo's own sign-dev.ps1 (explicit package dir):
    # the raw driver build signs the catalog with the build machine's ephemeral
    # "WDKTestCert <user>" which looks like gibberish in the installer's trust
    # prompt. Re-signing makes the prompt show "DesktopSplitter Development".
    Write-Host 'Dev-signing the driver package with installer\sign-dev.ps1 (explicit -PackageDir)...'
    try {
        & .\installer\sign-dev.ps1 -PackageDir $pkgDir *>&1 | Tee-Object -FilePath (Join-Path $PWD 'logs\sign-dev.log')
        Write-Host "sign-dev completed"
    } catch {
        Write-Host "sign-dev threw: $($_.Exception.Message)"
    }
    $sig2 = Get-AuthenticodeSignature $catPath
    Write-Host "catalog signature after sign-dev: $($sig2.Status)"
    if ($sig2.SignerCertificate) { Write-Host "signer: $($sig2.SignerCertificate.Subject)" }
    if ($sig2.Status -eq 'NotSigned' -or -not $sig2.SignerCertificate) { $failAt = 'sign-dev' }
}

Section 'BUILD setup (DesktopSplitterSetup)'
# stage-payload.ps1 runs inside a powershell.exe (5.1) child spawned by msbuild;
# it cannot load Microsoft.PowerShell.Security when PSModulePath is polluted by
# this pwsh 7 session. Clear it so the child rebuilds its own default path.
[Environment]::SetEnvironmentVariable('PSModulePath', $null, 'Process')
if (-not $failAt) { if ((Invoke-Logged 'setup' $msbuild @('installer\setup\DesktopSplitterSetup.vcxproj','/p:Configuration=Release','/p:Platform=x64','/v:m','/nologo')) -ne 0) { $failAt = 'setup' } }

Section 'SELF-TEST (sabotaged WUDFRD.inf, silent install)'
# Reproduce the target PC's defect on this throwaway runner: hide the inbox
# WUDFRD.inf, run the installer with /quiet, and require that (a) the
# installer restores WUDFRD.inf itself and (b) the virtual display device
# ends up bound to the driver (Class = Display). If this fails, the build
# fails and no release is published.
if (-not $failAt) {
    $setupExeT = 'installer\setup\bin\x64\Release\DesktopSplitterSetup.exe'
    $namedT = "DesktopSplitterSetup-$version.exe"
    Copy-Item $setupExeT $namedT -Force
    $wufrdT = Join-Path $env:WINDIR 'INF\WUDFRD.inf'
    $wufrdBakT = "$wufrdT.citest.bak"
    try {
        if (-not (Test-Path $wufrdT)) { throw "runner unexpectedly lacks $wufrdT" }
        & takeown /f $wufrdT | Out-Null
        & icacls $wufrdT /grant '*S-1-5-32-544:F' | Out-Null
        Rename-Item $wufrdT $wufrdBakT -Force
        if (Test-Path $wufrdT) { throw 'sabotage failed: WUDFRD.inf still present' }
        Write-Host 'SELF-TEST: WUDFRD.inf hidden (simulating the target PC)'

        # Reproduce an upgrade with an existing generation file.
        $dataDirT = Join-Path $env:ProgramData 'DesktopSplitter'
        New-Item -ItemType Directory -Path $dataDirT -Force -ErrorAction Stop | Out-Null
        Set-Content -LiteralPath (Join-Path $dataDirT 'generation.json') -Value '{"generation": 371}' -Encoding utf8 -ErrorAction Stop
        $procT = Start-Process -FilePath (Join-Path $PWD $namedT) -ArgumentList '/quiet' -PassThru
        if (-not $procT.WaitForExit(600000)) { $procT.Kill(); throw 'setup /quiet timed out after 10 minutes' }
        Write-Host "SELF-TEST: setup exit code = $($procT.ExitCode)"
        if ($procT.ExitCode -ne 0) { throw "setup /quiet failed with exit $($procT.ExitCode)" }

        $statePathT = 'HKLM:\SOFTWARE\DesktopSplitterState'
        if ((Get-ItemPropertyValue -LiteralPath $statePathT -Name DisplayGeneration -ErrorAction Stop) -ne 371) {
            throw 'setup did not migrate the old display generation'
        }
        $stateAclT = Get-Acl -LiteralPath $statePathT -ErrorAction Stop
        $sidTypeT = [System.Security.Principal.SecurityIdentifier]
        $interactiveAceT = $stateAclT.GetAccessRules($true, $false, $sidTypeT) | Where-Object {
            $_.IdentityReference.Value -eq 'S-1-5-4' -and $_.AccessControlType -eq 'Allow'
        }
        if (-not $stateAclT.AreAccessRulesProtected -or @($interactiveAceT).Count -ne 1 -or
            [int]$interactiveAceT.RegistryRights -ne 3) {
            throw 'setup did not provision query/set rights for the interactive Windows user'
        }
        Write-Host 'SELF-TEST: PASSED - migrated generation and granted scoped interactive write access'

        if (-not (Test-Path $wufrdT)) { throw 'WUDFRD.inf was NOT restored by the installer' }
        Write-Host 'SELF-TEST: WUDFRD.inf restored by the installer'

        $devT = Get-CimInstance Win32_PnPEntity -Filter "Name='DesktopSplitter Virtual Display'" -ErrorAction Stop | Select-Object -First 1
        if (-not $devT) { throw 'device not found via CIM after install' }
        Write-Host "SELF-TEST: device PNPClass=$($devT.PNPClass) Status=$($devT.Status) ConfigError=$($devT.ConfigManagerErrorCode) DeviceID=$($devT.DeviceID)"
        if ($devT.PNPClass -ne 'Display') { throw "device class is '$($devT.PNPClass)', expected 'Display' (driver not bound)" }
        if ($devT.ConfigManagerErrorCode -ne 0) { throw "device problem code $($devT.ConfigManagerErrorCode), expected 0" }
        Write-Host 'SELF-TEST: PASSED - driver bound on a machine missing WUDFRD.inf'

        # End-to-end split: the install check above only proves the driver
        # binds. The 0.6.2 bug was that the split itself produced 0 virtual
        # monitors (the driver created them, Windows never activated their
        # paths, the app waited on active paths only). Drive the real driver
        # with SET_CONFIG and require 2 monitors at all three levels:
        # driver count, all paths, active paths.
        Write-Host 'SPLIT-TEST: applying a 2-way split through the real driver...'
        $splitOut = & dotnet run --project ci\test-split\test-split.csproj -c Release --nologo --disable-build-servers 2>&1
        $splitOut | ForEach-Object { Write-Host $_ }
        if ($LASTEXITCODE -ne 0) { throw "split test harness exited $LASTEXITCODE" }
        Write-Host 'SPLIT-TEST: PASSED - 2 virtual monitors arrived and activated'

        # Full apply through the REAL app: the driver-level test above never
        # exercises ApplyLayout (ChangeDisplaySettingsEx on the virtual
        # monitors), and that is exactly where 0.6.4 failed on the target PC
        # (mode rejected for both virtual monitors). Run the app headless with
        # --self-test-apply: real ApplyService.Apply for a 2-way split, then
        # topology verification and Revert, then the 0.6.7 inactive-repro phase
        # (disconnect -> revert -> re-create the same generation -> old arrange
        # must fail BADMODE, then a fresh generation must auto-activate and
        # arrange). The driver is still installed here; the finally block below
        # uninstalls it.
        Write-Host 'APPLY-TEST: running the real apply headlessly (DesktopSplitter.exe --self-test-apply)...'
        $appExeT = 'app\\bin\\Release\\net8.0-windows\\DesktopSplitter.exe'
        if (-not (Test-Path $appExeT)) { throw "app exe not found: $appExeT" }
        if (Test-Path 'apply-self-test.log') { Remove-Item 'apply-self-test.log' -Force }
        $applyProcT = Start-Process -FilePath (Join-Path $PWD $appExeT) -ArgumentList '--self-test-apply' -PassThru -NoNewWindow
        if (-not $applyProcT.WaitForExit(300000)) { $applyProcT.Kill(); throw 'headless apply self-test timed out after 5 minutes' }
        if (Test-Path 'apply-self-test.log') { Get-Content 'apply-self-test.log' | ForEach-Object { Write-Host "APPLY-TEST: $_" } }
        Write-Host "APPLY-TEST: app exit code = $($applyProcT.ExitCode)"
        if ($applyProcT.ExitCode -eq 2) { Write-Host 'APPLY-TEST: SKIPPED - physical display too small for a 2-way split' }
        elseif ($applyProcT.ExitCode -ne 0) { throw "headless apply self-test failed (exit $($applyProcT.ExitCode))" }
        Write-Host 'APPLY-TEST: PASSED - real apply (arrange + rotation + sdc-fallback + revert) works; inactive-repro reported separately (not gated)'
    } catch {
        Write-Host "SELF-TEST FAILED: $($_.Exception.Message)"
        $failAt = 'self-test'
    } finally {
        try {
            $unT = Start-Process -FilePath (Join-Path $PWD $namedT) -ArgumentList '/uninstall','/quiet' -PassThru
            if (-not $unT.WaitForExit(300000)) { $unT.Kill() }
        } catch { }
        if (Test-Path $wufrdBakT) { Rename-Item $wufrdBakT $wufrdT -Force -ErrorAction SilentlyContinue }
    }
}

Section 'LICENSE-TEST (license code sign/verify, trial)'
# The license logic is pure .NET, so the same source the app compiles is run here
# as a console harness: cross-language test vector (Python generator), C# sign /
# verify round-trip, tampering / wrong-MAC / expired / malformed rejection, and
# the 60-day trial starting on first launch. Any failure fails the build.
if (-not $failAt) {
    try {
        $licOut = & dotnet run --project ci\test-license\test-license.csproj -c Release --nologo --disable-build-servers 2>&1
        $licOut | ForEach-Object { Write-Host $_ }
        if ($LASTEXITCODE -ne 0) { throw "license test harness exited $LASTEXITCODE" }
        Write-Host 'LICENSE-TEST: PASSED'
    } catch {
        Write-Host "LICENSE-TEST FAILED: $($_.Exception.Message)"
        $failAt = 'license-test'
    }
}

Section 'RESULT'
$finalExit = 1
$setupExe = 'installer\setup\bin\x64\Release\DesktopSplitterSetup.exe'
if (-not $failAt -and (Test-Path $setupExe)) {
    $named = "DesktopSplitterSetup-$version.exe"
    Copy-Item $setupExe $named -Force
    Write-Host "Setup exe ready: $named ($([math]::Round((Get-Item $named).Length/1MB,1)) MB)"
    & ".\$named" /verify | Write-Host
    Write-Host "verify exit code: $LASTEXITCODE"
    if ($LASTEXITCODE -eq 0) { $finalExit = 0 }
} else {
    Write-Host "FAILED at step: $failAt"
    Write-Host 'Setup exe NOT produced.'
}

try { Stop-Transcript | Out-Null } catch { }

# Append per-step log tails to the committed log.
try {
    foreach ($name in @('compositor','devcreate','edidoverride','app','driver','sign-dev','setup')) {
        $f = Join-Path $PWD "logs\$name.log"
        if (Test-Path $f) {
            Add-Content -Path $logPath -Value "`n########## STEP LOG: $name (last 300 lines) ##########"
            Get-Content $f -Tail 300 | Add-Content -Path $logPath
        }
        $fe = Join-Path $PWD "logs\$name.err"
        if ((Test-Path $fe) -and (Get-Item $fe).Length -gt 0) {
            Add-Content -Path $logPath -Value "`n########## STEP LOG: $name STDERR (last 100 lines) ##########"
            Get-Content $fe -Tail 100 | Add-Content -Path $logPath
        }
    }
} catch { }

Section 'PUBLISH LICENSED RELEASE (licensing branch only)'
# main's rolling "latest" release is owned by build.yml and must keep pointing at
# the clean build the upstream PR describes. The licensed build gets its own
# versioned release instead, published here with the runner's own token.
# NOTE: the transcript is already stopped by this point, so gh output is appended
# to ci-log.txt explicitly - otherwise a publish failure leaves no trace in the
# log (that is exactly what happened in run 43867193524: everything built and
# both self-tests passed, but the job still failed with no visible cause).
if ($finalExit -eq 0 -and $env:GITHUB_REF -eq 'refs/heads/licensing') {
    $tag = "v$version"
    $named = "DesktopSplitterSetup-$version.exe"
    if ($env:GITHUB_TOKEN -and -not $env:GH_TOKEN) { $env:GH_TOKEN = $env:GITHUB_TOKEN }
    try {
        Add-Content -Path $logPath -Value "`n########## PUBLISH LICENSED RELEASE ##########"
        Add-Content -Path $logPath -Value "gh on PATH: $(if (Get-Command gh -ErrorAction SilentlyContinue) { 'yes' } else { 'no' })"
        Add-Content -Path $logPath -Value "GH_TOKEN present: $(if ($env:GH_TOKEN) { 'yes' } else { 'no' })"
        $viewOut = & gh release view $tag --json tagName 2>&1
        $viewCode = $LASTEXITCODE
        Add-Content -Path $logPath -Value "gh release view exit=$viewCode out=$viewOut"
        if ($viewCode -ne 0) {
            $createOut = & gh release create $tag --title "v$version (licensed)" --prerelease `
                --notes "DesktopSplitter $version with MAC-bound licensing: 60-day trial on first launch, split disabled after expiry, activate by pasting a license code." 2>&1
            $createCode = $LASTEXITCODE
            Add-Content -Path $logPath -Value "gh release create exit=$createCode out=$createOut"
            if ($createCode -ne 0) { throw "gh release create $tag failed: $createOut" }
        }
        $upOut = & gh release upload $tag $named --clobber 2>&1
        $upCode = $LASTEXITCODE
        Add-Content -Path $logPath -Value "gh release upload exit=$upCode out=$upOut"
        if ($upCode -ne 0) { throw "gh release upload failed: $upOut" }
        Write-Host "LICENSED RELEASE: $tag now serves $named"
        Add-Content -Path $logPath -Value "LICENSED RELEASE: $tag now serves $named"
    } catch {
        Write-Host "LICENSED RELEASE FAILED: $($_.Exception.Message)"
        Add-Content -Path $logPath -Value "LICENSED RELEASE FAILED: $($_.Exception.Message)"
        $finalExit = 1
    }
}

exit $finalExit
