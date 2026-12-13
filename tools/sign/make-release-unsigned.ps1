<#
  make-release-unsigned.ps1 - replicate make-release.ps1 staging+zip WITHOUT the YubiKey gate.
  x64 only. Uses existing bin\Release (app binaries + cached signed drivers).
  Output: bin\Release\AppSandbox-0.1.16-win-x64.zip (unsigned app binaries).
#>
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$bin  = Join-Path $repo 'bin\Release'
$props = Get-Content (Join-Path $repo 'Directory.Build.props') -Raw
$m = [regex]::Match($props, '<AsbVersion>(\$\(AsbVersionMajor\)\.\$\(AsbVersionMinor\)\.\$\(AsbVersionPatch\)\.\$\(AsbVersionRevision\))</AsbVersion>')
if (-not $m.Success) { throw 'Cannot derive version from Directory.Build.props' }
function V($name) { [regex]::Match($props, "<$name>([0-9]+)</$name>").Groups[1].Value }
$Version = "$(V 'AsbVersionMajor').$(V 'AsbVersionMinor').$(V 'AsbVersionPatch').$(V 'AsbVersionRevision')"
$Short   = "$(V 'AsbVersionMajor').$(V 'AsbVersionMinor').$(V 'AsbVersionPatch')"
Write-Host "Version $Version (short $Short)"

$stageRoot = Join-Path $bin '_package'
$stage = Join-Path $stageRoot 'AppSandbox'
if (Test-Path $stageRoot) { Remove-Item $stageRoot -Recurse -Force }
New-Item -ItemType Directory -Force -Path $stage | Out-Null

$rootBins = @('AppSandbox.exe', 'appsandbox_core.dll', 'iso-patch.exe', 'WebView2Loader.dll', 'appsandbox-cuda-updater.exe')
foreach ($b in $rootBins) {
    $src = Join-Path $bin $b
    if (-not (Test-Path $src)) { throw "Missing required root binary $b under $bin." }
    Copy-Item $src (Join-Path $stage $b) -Force
}

foreach ($sub in @('resources', 'drivers', 'web')) {
    $srcSub = Join-Path $bin $sub
    if (-not (Test-Path $srcSub)) { throw "Missing required folder $sub under $bin." }
    robocopy $srcSub (Join-Path $stage $sub) /E /XF *.pdb *.lib *.exp *.ilk *.iobj *.ipdb *.log *.cer | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "robocopy $sub failed (exit $LASTEXITCODE)." }
    $global:LASTEXITCODE = 0
}

$sdkSrc = Join-Path $repo 'tools\headless-api'
$sdkDst = Join-Path $stage 'headless-api'
New-Item -ItemType Directory -Force -Path $sdkDst | Out-Null
foreach ($f in @('asb.py', 'README.md')) {
    $fsrc = Join-Path $sdkSrc $f
    if (-not (Test-Path $fsrc)) { throw "Missing headless-api file $f under $sdkSrc." }
    Copy-Item $fsrc (Join-Path $sdkDst $f) -Force
}
foreach ($sub in @('examples', 'tests')) {
    robocopy (Join-Path $sdkSrc $sub) (Join-Path $sdkDst $sub) /E /XD __pycache__ /XF *.pyc | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "robocopy headless-api\$sub failed (exit $LASTEXITCODE)." }
    $global:LASTEXITCODE = 0
}

$upgradeZip = Join-Path 'vm-upgrade' ("VM-Upgrade-{0}-win-x64.zip" -f $Short)
New-Item -ItemType Directory -Force -Path (Join-Path $stage 'vm-upgrade') | Out-Null
$upgradeTool = Join-Path $bin 'appsandbox-upgrade.exe'
$upgradeFiles = @(
    'resources\appsandbox-agent.exe', 'resources\appsandbox-input.exe',
    'resources\appsandbox-displays.exe', 'resources\appsandbox-clipboard.exe',
    'resources\appsandbox-clipboard-reader.exe', 'resources\appsandbox-audio.exe',
    'drivers\devcon.exe',
    'drivers\AppSandboxVDD.inf', 'drivers\AppSandboxVDD.cat', 'drivers\AppSandboxVDD.dll',
    'drivers\AppSandboxVAD.inf', 'drivers\AppSandboxVAD.cat', 'drivers\AppSandboxVAD.sys',
    'drivers\AppSandboxSHM.inf', 'drivers\AppSandboxSHM.cat', 'drivers\AppSandboxSHM.sys'
)
if (-not (Test-Path -LiteralPath $upgradeTool -PathType Leaf)) { throw "Missing upgrade tool: $upgradeTool" }
foreach ($file in $upgradeFiles) {
    if (-not (Test-Path -LiteralPath (Join-Path $stage $file) -PathType Leaf)) { throw "Missing upgrade payload: $file" }
}
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$upgradeArchive = [IO.Compression.ZipFile]::Open((Join-Path $stage $upgradeZip), [IO.Compression.ZipArchiveMode]::Create)
try {
    [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($upgradeArchive, $upgradeTool, 'appsandbox-upgrade.exe') | Out-Null
    foreach ($file in $upgradeFiles) {
        [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($upgradeArchive, (Join-Path $stage $file), $file.Replace('\', '/')) | Out-Null
    }
} finally {
    $upgradeArchive.Dispose()
}
Write-Host "Guest upgrade package: $upgradeZip"

$required = @(
    'AppSandbox.exe', 'appsandbox_core.dll', 'iso-patch.exe', 'WebView2Loader.dll',
    'drivers\AppSandboxVDD.dll', 'drivers\AppSandboxVDD.inf', 'drivers\AppSandboxVDD.cat',
    'drivers\AppSandboxVAD.sys', 'drivers\AppSandboxVAD.inf', 'drivers\AppSandboxVAD.cat',
    'drivers\AppSandboxSHM.sys', 'drivers\AppSandboxSHM.inf', 'drivers\AppSandboxSHM.cat',
    'drivers\devcon.exe', 'resources', 'web', $upgradeZip,
    'headless-api\asb.py', 'headless-api\README.md', 'headless-api\examples', 'headless-api\tests',
    'appsandbox-cuda-updater.exe',
    'resources\nvidia\appsandbox-nvidia-vk-gl-shim.dll', 'resources\nvidia\appsandbox-nvidia-vk-gl-shim32.dll',
    'resources\nvidia\appsandbox-nvidia-dlss-shim.dll',
    'resources\nvidia\appsandbox-nvidia-cuda-shim.dll', 'resources\nvidia\appsandbox-nvidia-opencl-shim.dll'
)
$missing = @($required | Where-Object { -not (Test-Path (Join-Path $stage $_)) })
if ($missing.Count) { throw "Refusing to package - missing expected artifacts: $($missing -join ', ')" }

$files = Get-ChildItem $stage -Recurse -File
$mb = [math]::Round((($files | Measure-Object Length -Sum).Sum) / 1MB, 1)
Write-Host ("--- {0} files, {1} MB ---" -f $files.Count, $mb)

$zip = Join-Path $bin ("AppSandbox-{0}-win-x64.zip" -f $Version)
if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zip
Remove-Item $stageRoot -Recurse -Force

Write-Host ""
Write-Host "==================== RELEASE READY (UNSIGNED) ===================="
Write-Host "ZIP: $zip"
Write-Host "NOTE: app binaries are NOT EV-signed (no YubiKey). Drivers are the cached MS-signed set."
