<#
Tests of the OXRMC AutoCal (OpenXR layer) installer and uninstaller. Nothing of the real system is touched:
the "distribution" and the installation folder are temporary folders, the OpenXR registry key is replaced by a
key of its own under HKCU\Software\OXRMC-AutoCal-Test, and the Start Menu is a temporary folder.
Windows PowerShell 5.1. Exit code 0 = all passed.
#>
$ErrorActionPreference = 'Stop'
$scripts = Join-Path $PSScriptRoot '..\scripts'
$common = Join-Path $PSScriptRoot '..\..\scripts\common.ps1'
$layer = 'XR_APILAYER_NOVENDOR_oxrmc_autocal'

$failures = 0
$passes = 0
function Check([bool]$ok, [string]$what) {
	if ($ok) { $script:passes++; Write-Host ('[PASS] ' + $what) }
	else { $script:failures++; Write-Host ('[FAIL] ' + $what) }
}

$root = Join-Path $env:TEMP ('oxrmc-install-test-' + $PID)
if (Test-Path $root) { Remove-Item -Recurse -Force $root }
$regBase = 'HKCU:\Software\OXRMC-AutoCal-Test'
$reg = $regBase + '\' + $PID + '\Implicit'
$env:OVRMC_NO_PAUSE = '1'

function New-Dist([string]$dir, [string]$version) {
	foreach ($d in 'scripts', 'layer', 'app\wizard', 'docs') { [void](New-Item -ItemType Directory -Force (Join-Path $dir $d)) }
	Copy-Item (Join-Path $scripts '*.ps1') (Join-Path $dir 'scripts')
	Copy-Item $common (Join-Path $dir 'scripts')
	Copy-Item (Join-Path $PSScriptRoot '..\install.bat'), (Join-Path $PSScriptRoot '..\uninstall.bat'), (Join-Path $PSScriptRoot '..\README.txt') $dir
	Set-Content (Join-Path $dir 'VERSION.txt') ("OXRMC AutoCal $version")
	Set-Content (Join-Path $dir "layer\$layer.dll") ('dll ' + $version)
	Set-Content (Join-Path $dir "layer\$layer.json") '{}'
	Set-Content (Join-Path $dir 'app\ovrmc-panel.exe') ('panel ' + $version)
	Set-Content (Join-Path $dir 'app\ovrmc-ctl.exe') 'ctl'
	Set-Content (Join-Path $dir 'app\ovrmc-screen.exe') 'screen'
	Set-Content (Join-Path $dir 'app\wizard\ovrmc-wizard.exe') 'wizard'
	Set-Content (Join-Path $dir 'docs\openxr.md') 'guide'
}

function Invoke-Script([string]$script, [string[]]$arguments) {
	$all = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $script) + $arguments
	$output = & powershell.exe @all 2>&1
	return New-Object PSObject -Property @{ Code = $LASTEXITCODE; Text = ($output | Out-String) }
}

function Get-RegValue([string]$name) {
	if (-not (Test-Path $reg)) { return $null }
	return (Get-Item $reg).GetValue($name)
}

try {
	$dist1 = Join-Path $root 'dist1'
	$dist2 = Join-Path $root 'dist2'
	$install = Join-Path $root 'Program Files\OXRMC-AutoCal'
	$menu = Join-Path $root 'StartMenu'
	$config = Join-Path $root 'config'
	New-Dist $dist1 '1.0.0-rc1'
	New-Dist $dist2 '1.0.0-rc2'
	[void](New-Item -ItemType Directory -Force $menu, $config)
	Set-Content (Join-Path $config 'OXRMC-AutoCal.ini') 'settings'

	# Another motion-compensation layer and an unrelated layer are registered and switched on.
	$other = 'C:\Program Files\OpenXR-MotionCompensation\XR_APILAYER_NOVENDOR_motion_compensation.json'
	$unrelated = 'C:\Program Files\OpenXR-Toolkit\XR_APILAYER_MBUCCHIA_toolkit.json'
	[void](New-Item -Path $reg -Force)
	Set-ItemProperty -Path $reg -Name $other -Value 0 -Type DWord
	Set-ItemProperty -Path $reg -Name $unrelated -Value 0 -Type DWord

	# ---- 1. incomplete download
	$broken = Join-Path $root 'broken'
	New-Dist $broken 'x'
	Remove-Item (Join-Path $broken "layer\$layer.dll")
	$r = Invoke-Script (Join-Path $broken 'scripts\install-openxr.ps1') @('-InstallDir', $install, '-StartMenuDir', $menu, '-RegistryRoot', $reg, '-NoElevate', '-Yes')
	Check ($r.Code -ne 0 -and $r.Text -match 'incomplete') '1. an incomplete download is refused'
	Check (-not (Test-Path $install)) '1. ... and nothing was installed'

	# ---- 2. install
	$r = Invoke-Script (Join-Path $dist1 'scripts\install-openxr.ps1') @('-InstallDir', $install, '-StartMenuDir', $menu, '-RegistryRoot', $reg, '-NoElevate', '-Yes')
	if ($r.Code -ne 0) { Write-Host $r.Text }
	Check ($r.Code -eq 0) '2. install succeeds'
	$manifest = Join-Path $install "layer\$layer.json"
	Check ((Test-Path (Join-Path $install "layer\$layer.dll")) -and (Test-Path $manifest)) '2. the layer is copied'
	Check ((Test-Path (Join-Path $install 'app\ovrmc-panel.exe')) -and (Test-Path (Join-Path $install 'app\wizard\ovrmc-wizard.exe'))) '2. the programs are copied'
	Check ((Test-Path (Join-Path $install 'uninstall.bat')) -and (Test-Path (Join-Path $install 'scripts\uninstall-openxr.ps1')) -and (Test-Path (Join-Path $install 'scripts\common.ps1'))) '2. the uninstaller is copied'
	Check ((Get-RegValue $manifest) -eq 0) '2. the layer is registered and switched on'
	Check ((Get-RegValue $other) -eq 1) '2. the other motion-compensation layer was switched off'
	Check ((Get-RegValue $unrelated) -eq 0) '2. an unrelated layer is left alone'
	$folder = Join-Path $menu 'OXRMC AutoCal'
	Check ((Test-Path (Join-Path $folder 'OXRMC AutoCal Setup.lnk')) -and (Test-Path (Join-Path $folder 'OXRMC AutoCal Desktop App.lnk')) -and (Test-Path (Join-Path $folder 'Uninstall OXRMC AutoCal.lnk'))) '2. Start Menu shortcuts exist'
	$shell = New-Object -ComObject WScript.Shell
	$link = $shell.CreateShortcut((Join-Path $folder 'OXRMC AutoCal Setup.lnk'))
	Check ($link.TargetPath -eq (Join-Path $install 'app\wizard\ovrmc-wizard.exe') -and $link.Arguments -eq '--openxr --force') '2. the setup shortcut starts the wizard in OpenXR mode'
	$link = $shell.CreateShortcut((Join-Path $folder 'OXRMC AutoCal Desktop App.lnk'))
	Check ($link.Arguments -eq '--openxr') '2. the desktop app shortcut selects the OpenXR backend'
	$screenExe = Join-Path $install 'app\ovrmc-screen.exe'
	if (Test-Path -LiteralPath $screenExe) {
		Check ((Test-Path (Join-Path $folder 'OVRMC Screen Correction.lnk')) -and -not (Test-Path (Join-Path $folder 'Screen Correction.lnk'))) '2. the screen correction shortcut is called "OVRMC Screen Correction"'
	}
	$marker = Get-Content (Join-Path $install 'oxrmc-autocal.json') -Raw | ConvertFrom-Json
	Check ($marker.version -match 'rc1' -and @($marker.disabledLayers) -contains $other -and $marker.manifest -eq $manifest) '2. the install record names version, manifest and the layer it switched off'

	# ---- 3. update over the existing installation
	$r = Invoke-Script (Join-Path $dist2 'scripts\install-openxr.ps1') @('-InstallDir', $install, '-StartMenuDir', $menu, '-RegistryRoot', $reg, '-NoElevate', '-Yes')
	Check ($r.Code -eq 0) '3. installing a newer version over it succeeds'
	Check ((Get-Content (Join-Path $install "layer\$layer.dll") -Raw) -match 'rc2') '3. the layer was replaced'
	$marker = Get-Content (Join-Path $install 'oxrmc-autocal.json') -Raw | ConvertFrom-Json
	Check ($marker.version -match 'rc2' -and @($marker.disabledLayers) -contains $other) '3. the record still knows which layer the first install switched off'
	Check (@((Get-Item $reg).GetValueNames() | Where-Object { $_ -match 'oxrmc_autocal' }).Count -eq 1) '3. the layer is registered once'

	# ---- 4. a layer file in use blocks the update
	$dll = Join-Path $install "layer\$layer.dll"
	$lock = [System.IO.File]::Open($dll, 'Open', 'Read', 'Read')
	try {
		$r = Invoke-Script (Join-Path $dist1 'scripts\install-openxr.ps1') @('-InstallDir', $install, '-StartMenuDir', $menu, '-RegistryRoot', $reg, '-NoElevate', '-Yes')
		Check ($r.Code -ne 0 -and $r.Text -match 'in use') '4. a layer that is loaded into a game blocks the update with a clear message'
		Check ((Get-Content $dll -Raw) -match 'rc2') '4. ... and nothing was changed'
		$r = Invoke-Script (Join-Path $install 'scripts\uninstall-openxr.ps1') @('-InstallDir', $install, '-ConfigDir', $config, '-NoElevate', '-Yes')
		Check ($r.Code -ne 0 -and (Test-Path $dll) -and (Get-RegValue $manifest) -eq 0) '4. ... and blocks the uninstall the same way'
	} finally {
		$lock.Close()
	}

	# ---- 5. keeping the other layer on request
	$install2 = Join-Path $root 'second\OXRMC-AutoCal'
	$reg2 = $regBase + '\' + $PID + '\Second'
	[void](New-Item -Path $reg2 -Force)
	Set-ItemProperty -Path $reg2 -Name $other -Value 0 -Type DWord
	$r = Invoke-Script (Join-Path $dist1 'scripts\install-openxr.ps1') @('-InstallDir', $install2, '-StartMenuDir', (Join-Path $root 'menu2'), '-RegistryRoot', $reg2, '-NoElevate', '-Yes', '-OtherLayers', 'keep', '-Shortcuts', 'no')
	Check ($r.Code -eq 0 -and (Get-Item $reg2).GetValue($other) -eq 0) '5. -OtherLayers keep leaves the other layer switched on'
	Check (-not (Test-Path (Join-Path $root 'menu2\OXRMC AutoCal'))) '5. -Shortcuts no creates none'

	# ---- 6. uninstall, run from a copy of the scripts as uninstall.bat does
	$copy = Join-Path $root 'uninstall-copy'
	[void](New-Item -ItemType Directory -Force $copy)
	Copy-Item (Join-Path $install 'scripts\*.ps1') $copy
	$r = Invoke-Script (Join-Path $copy 'uninstall-openxr.ps1') @('-InstallDir', $install, '-ConfigDir', $config, '-NoElevate', '-Yes')
	if ($r.Code -ne 0) { Write-Host $r.Text }
	Check ($r.Code -eq 0) '6. uninstall succeeds'
	Check (-not (Test-Path $install)) '6. the installation folder is gone'
	Check ($null -eq (Get-RegValue $manifest)) '6. the registration is gone'
	Check ((Get-RegValue $other) -eq 0) '6. the other motion-compensation layer is switched on again'
	Check ((Get-RegValue $unrelated) -eq 0) '6. the unrelated layer is untouched'
	Check (-not (Test-Path $folder)) '6. the Start Menu folder is gone'
	Check (Test-Path (Join-Path $config 'OXRMC-AutoCal.ini')) '6. the settings were kept'

	# ---- 7. uninstall with nothing installed; -RemoveSettings
	$r = Invoke-Script (Join-Path $copy 'uninstall-openxr.ps1') @('-InstallDir', $install, '-ConfigDir', $config, '-NoElevate', '-Yes')
	Check ($r.Code -ne 0 -and $r.Text -match 'No OXRMC AutoCal installation') '7. uninstalling twice says there is nothing to remove'
	$r = Invoke-Script (Join-Path $install2 'scripts\uninstall-openxr.ps1') @('-InstallDir', $install2, '-ConfigDir', $config, '-NoElevate', '-Yes', '-RemoveSettings')
	Check ($r.Code -eq 0 -and -not (Test-Path $config)) '7. -RemoveSettings removes the settings folder'
} catch {
	$failures++
	Write-Host ('[FAIL] exception: ' + $_.Exception.Message)
	Write-Host $_.ScriptStackTrace
} finally {
	if (Test-Path ($regBase + '\' + $PID)) { Remove-Item -Recurse -Force ($regBase + '\' + $PID) }
	if ((Test-Path $regBase) -and @(Get-ChildItem $regBase).Count -eq 0) { Remove-Item -Force $regBase }
	if (Test-Path $root) { Remove-Item -Recurse -Force $root -ErrorAction SilentlyContinue }
}

Write-Host ("{0} passed, {1} failed" -f $passes, $failures)
if ($failures -gt 0) { exit 1 }
exit 0
