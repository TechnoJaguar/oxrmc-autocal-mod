<#
Tests for install.ps1 / uninstall.ps1. Everything happens in fake directory trees below
%TEMP%\ovrmc-pack-test-<pid>: a fake SteamVR with a fake "original OVRMC" driver, fake legacy options, fake
settings, fake Start Menu / Desktop and a fake distribution made of small dummy files. The real SteamVR, Start
Menu, Desktop, %LOCALAPPDATA%, %APPDATA% and the registry are never used: every location is passed as an override,
and as a second line of defence LOCALAPPDATA / APPDATA point into the fake tree while the tests run.

  powershell -NoProfile -ExecutionPolicy Bypass -File packaging\tests\test_install.ps1
      [-DistDir <real dist folder>]   use a real distribution instead of the dummy one
      [-Keep]                         keep the scratch folder
Prints PASS/FAIL per assertion; exit code 0 only if all pass.
#>
param(
	[string]$DistDir = '',
	[switch]$Keep
)
$ErrorActionPreference = 'Stop'

$packaging = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$root = Join-Path ([System.IO.Path]::GetTempPath()) ('ovrmc-pack-test-' + $PID)
$script:Pass = 0
$script:Fail = 0
$script:Failed = @()
$driverName = '00vrmotioncompensation'

function Check([string]$name, [bool]$condition, [string]$detail = '') {
	if ($condition) { $script:Pass++; Write-Host ('PASS  ' + $name) }
	else {
		$script:Fail++; $script:Failed += $name
		Write-Host ('FAIL  ' + $name + $(if ($detail) { '   [' + $detail + ']' } else { '' })) -ForegroundColor Red
	}
}

function Section([string]$name) { Write-Host ''; Write-Host ('---- ' + $name) -ForegroundColor Cyan }

function Write-Bytes([string]$path, [int]$count, [int]$seed) {
	[void][System.IO.Directory]::CreateDirectory((Split-Path -Parent $path))
	$bytes = New-Object byte[] $count
	(New-Object System.Random($seed)).NextBytes($bytes)
	[System.IO.File]::WriteAllBytes($path, $bytes)
}

function Write-Text([string]$path, [string]$text) {
	[void][System.IO.Directory]::CreateDirectory((Split-Path -Parent $path))
	[System.IO.File]::WriteAllText($path, $text)
}

# relative path -> SHA256 for every file below $dir
function Get-Hashes([string]$dir) {
	$map = @{}
	if (-not [System.IO.Directory]::Exists($dir)) { return $map }
	$base = [System.IO.Path]::GetFullPath($dir).TrimEnd('\')
	foreach ($file in [System.IO.Directory]::GetFiles($base, '*', [System.IO.SearchOption]::AllDirectories)) {
		$map[$file.Substring($base.Length + 1).ToLower()] = (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash
	}
	return $map
}

function Same-Hashes($a, $b, [string[]]$ignore = @()) {
	$ka = @($a.Keys | Where-Object { $ignore -notcontains $_ })
	$kb = @($b.Keys | Where-Object { $ignore -notcontains $_ })
	if ($ka.Count -ne $kb.Count) { return $false }
	foreach ($k in $ka) { if (-not $b.ContainsKey($k) -or $b[$k] -ne $a[$k]) { return $false } }
	return $true
}

# $a is contained in $b with identical content
function Contains-Hashes($a, $b) {
	foreach ($k in $a.Keys) { if (-not $b.ContainsKey($k) -or $b[$k] -ne $a[$k]) { return $false } }
	return $true
}

function Read-Json([string]$path) {
	if (-not [System.IO.File]::Exists($path)) { return $null }
	return ([System.IO.File]::ReadAllText($path) | ConvertFrom-Json)
}

function Get-LinkInfo([string]$path) {
	$shell = New-Object -ComObject WScript.Shell
	$link = $shell.CreateShortcut($path)
	$info = @{ target = $link.TargetPath; workingDir = $link.WorkingDirectory; icon = $link.IconLocation }
	[void][System.Runtime.InteropServices.Marshal]::ReleaseComObject($shell)
	return $info
}

# Runs one of the scripts in a child Windows PowerShell with no console input. Returns @{ code; output }.
function Run-Script([string]$script, [string[]]$arguments) {
	$previous = $ErrorActionPreference
	$ErrorActionPreference = 'Continue'
	$output = $null | & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $script @arguments 2>&1 | Out-String
	$code = $LASTEXITCODE
	$ErrorActionPreference = $previous
	return @{ code = $code; output = $output }
}

# ---------------------------------------------------------------- fake distribution

function New-FakeDist([string]$dist) {
	foreach ($name in 'install.bat', 'uninstall.bat', 'README.txt') {
		[void][System.IO.Directory]::CreateDirectory($dist)
		Copy-Item -LiteralPath (Join-Path $packaging $name) -Destination (Join-Path $dist $name)
	}
	[void][System.IO.Directory]::CreateDirectory((Join-Path $dist 'scripts'))
	foreach ($name in 'install.ps1', 'uninstall.ps1', 'common.ps1') {
		Copy-Item -LiteralPath (Join-Path $packaging ('scripts\' + $name)) -Destination (Join-Path $dist ('scripts\' + $name))
	}
	Write-Text (Join-Path $dist 'VERSION.txt') "OVRMC AutoCal 9.8.7`r`nsource: test`r`n"
	Write-Text (Join-Path $dist 'LICENSE') 'fake licence'
	Write-Text (Join-Path $dist 'THIRD-PARTY.md') 'fake third party'
	$d = Join-Path $dist ('driver\' + $driverName)
	Write-Text (Join-Path $d 'driver.vrdrivermanifest') '{ "name": "00vrmotioncompensation" }'
	Write-Bytes (Join-Path $d 'bin\win64\driver_00vrmotioncompensation.dll') 5000 11
	Write-Text (Join-Path $d 'resources\driver.vrresources') '{}'
	Write-Text (Join-Path $d 'resources\settings\default.vrsettings') '{}'
	Write-Bytes (Join-Path $d 'resources\sounds\audiocue.wav') 900 12
	Write-Bytes (Join-Path $d 'wizard\ovrmc-wizard.exe') 4000 13
	Write-Bytes (Join-Path $d 'wizard\openvr_api.dll') 1000 14
	Write-Bytes (Join-Path $d 'wizard\Qt6Core.dll') 3000 15
	Write-Bytes (Join-Path $d 'wizard\platforms\qwindows.dll') 2000 16
	$a = Join-Path $dist 'app'
	Write-Bytes (Join-Path $a 'ovrmc-panel.exe') 4100 21
	Write-Bytes (Join-Path $a 'ovrmc-screen.exe') 4200 22
	Write-Bytes (Join-Path $a 'ovrmc-ctl.exe') 1300 23
	Write-Bytes (Join-Path $a 'freetrackclient64.dll') 700 24
	Write-Bytes (Join-Path $a 'freetrackclient.dll') 600 25
	Write-Bytes (Join-Path $a 'NPClient64.dll') 800 26
	Write-Bytes (Join-Path $a 'NPClient.dll') 750 27
	Write-Bytes (Join-Path $a 'TrackIR.exe') 500 28
	Write-Text (Join-Path $a 'THIRD-PARTY.md') 'fake third party'
	Write-Bytes (Join-Path $a 'Qt6Core.dll') 3000 29
	Write-Bytes (Join-Path $a 'platforms\qwindows.dll') 2000 30
}

# ---------------------------------------------------------------- fake world

# Creates a fake machine below $root\<name>. $originalDriver: put a fake original OVRMC driver into SteamVR.
function New-World([string]$name, [bool]$originalDriver = $true, [bool]$secondLibrary = $false) {
	$base = Join-Path $root $name
	$w = @{
		base      = $base
		local     = Join-Path $base 'Users\Test User\AppData\Local'
		roaming   = Join-Path $base 'Users\Test User\AppData\Roaming'
		steam     = Join-Path $base 'Program Files (x86)\Steam'
		startMenu = Join-Path $base 'Users\Test User\Start Menu (fake)\Programs'
		desktop   = Join-Path $base 'Users\Test User\Desktop (fake)'
	}
	$w.steamVR = Join-Path $w.steam 'steamapps\common\SteamVR'
	if ($secondLibrary) { $w.steamVR = Join-Path $base 'Games (D)\SteamLibrary\steamapps\common\SteamVR' }
	$w.drivers = Join-Path $w.steamVR 'drivers'
	$w.driver = Join-Path $w.drivers $driverName
	$w.vrpath = Join-Path $w.local 'openvr\openvrpaths.vrpath'
	$w.config = Join-Path $w.local 'OpenVR-MotionCompensation'
	$w.legacy = Join-Path $w.roaming 'OVRMC'
	$w.install = Join-Path $w.local 'Programs\OVRMC-AutoCal'
	foreach ($dir in $w.local, $w.roaming, $w.startMenu, $w.desktop, $w.drivers, (Join-Path $w.steam 'steamapps')) {
		[void][System.IO.Directory]::CreateDirectory($dir)
	}
	Write-Bytes (Join-Path $w.steamVR 'bin\win64\vrserver.exe') 300 1
	Write-Text (Join-Path $w.drivers 'otherdriver\driver.vrdrivermanifest') '{ "name": "other" }'
	if ($originalDriver) {
		Write-Text (Join-Path $w.driver 'driver.vrdrivermanifest') '{ "name": "00vrmotioncompensation", "original": true }'
		Write-Bytes (Join-Path $w.driver 'bin\win64\driver_00vrmotioncompensation.dll') 7777 2
		Write-Bytes (Join-Path $w.driver 'resources\sounds\audiocue.wav') 1234 3
		Write-Text (Join-Path $w.driver 'resources\settings\default.vrsettings') '{ "driver_00vrmotioncompensation": {} }'
		Write-Text (Join-Path $w.driver 'resources\empty (keep)\note.txt') ''
	}
	$runtime = $w.steamVR.Replace('\', '\\')
	Write-Text $w.vrpath ("{`r`n  `"config`" : [ `"x`" ],`r`n  `"runtime`" : [ `"" + $runtime + "`" ],`r`n  `"version`" : 1`r`n}")
	$vdf = "`"libraryfolders`"`r`n{`r`n`t`"0`"`r`n`t{`r`n`t`t`"path`"`t`t`"" + $w.steam.Replace('\', '\\') + "`"`r`n`t}`r`n"
	if ($secondLibrary) {
		$vdf += "`t`"1`"`r`n`t{`r`n`t`t`"path`"`t`t`"" + (Join-Path $base 'Games (D)\SteamLibrary').Replace('\', '\\') + "`"`r`n`t}`r`n"
	}
	Write-Text (Join-Path $w.steam 'steamapps\libraryfolders.vdf') ($vdf + "}`r`n")
	Write-Text (Join-Path $w.legacy 'OpenVRMotionCompensation.ini') "[driver]`r`nlpf_beta=0.4`r`n"
	Write-Text (Join-Path $w.legacy 'OpenVRMotionCompensation\extra.ini') "[x]`r`ny=1`r`n"
	Write-Text (Join-Path $w.config 'OpenVR-MotionCompensation.ini') "[general]`r`nenabled=1`r`n; user edit`r`n"
	Write-Text (Join-Path $w.config 'ScreenCorrection.ini') "[screen]`r`nprofile=mine`r`n"
	Write-Text (Join-Path $w.config 'autocal\result.json') '{ "cor": [1,2,3] }'
	return $w
}

function Use-World($w) {
	# Defaults derived from the environment land in the fake tree as well.
	$env:LOCALAPPDATA = $w.local
	$env:APPDATA = $w.roaming
}

# Arguments that pin every location into the fake world.
function World-Args($w, [bool]$forUninstall = $false) {
	$a = @('-ConfigDir', $w.config, '-InstallDir', $w.install, '-LegacySettingsDir', $w.legacy,
	       '-StartMenuDir', $w.startMenu, '-DesktopDir', $w.desktop,
	       '-OpenVRPathsFile', $w.vrpath, '-SteamDir', $w.steam, '-SkipRunningCheck')
	if (-not $forUninstall) { $a += @('-SourceDir', $script:Dist, '-NoElevate') }
	return $a
}

function Get-Backups($w) {
	$dir = Join-Path $w.config 'backup'
	if (-not [System.IO.Directory]::Exists($dir)) { return @() }
	return @([System.IO.Directory]::GetDirectories($dir) | Sort-Object)
}

# ================================================================ run

$savedLocal = $env:LOCALAPPDATA
$savedRoaming = $env:APPDATA
$env:OVRMC_NO_PAUSE = '1'
$deniedDir = ''
try {
	if ([System.IO.Directory]::Exists($root)) { [System.IO.Directory]::Delete($root, $true) }
	[void][System.IO.Directory]::CreateDirectory($root)
	Write-Host ("scratch folder: $root")

	if ($DistDir) {
		$script:Dist = [System.IO.Path]::GetFullPath($DistDir).TrimEnd('\')
		Write-Host ("using the real distribution $($script:Dist)")
	} else {
		$script:Dist = Join-Path $root 'Downloads (new)\OVRMC-AutoCal'
		New-FakeDist $script:Dist
	}
	$install = Join-Path $script:Dist 'scripts\install.ps1'
	$uninstall = Join-Path $script:Dist 'scripts\uninstall.ps1'
	$distDriver = Get-Hashes (Join-Path $script:Dist ('driver\' + $driverName))
	$distApp = Get-Hashes (Join-Path $script:Dist 'app')
	$distVersion = '9.8.7'
	if ($DistDir) {
		$line = @([System.IO.File]::ReadAllLines((Join-Path $script:Dist 'VERSION.txt')))[0]
		if ($line -match '(\d+(\.\d+)+\S*)') { $distVersion = $Matches[1] }
	}

	# ------------------------------------------------------------ 1
	Section '1. first install over a fake original OVRMC (-Yes -Shortcuts yes, SteamVR from openvrpaths.vrpath)'
	$w = New-World 'w1'
	Use-World $w
	$origDriver = Get-Hashes $w.driver
	$origLegacy = Get-Hashes $w.legacy
	$origConfig = Get-Hashes $w.config
	$r = Run-Script $install ((World-Args $w) + @('-Yes', '-Shortcuts', 'yes'))
	Check 'install exits with code 0' ($r.code -eq 0) $r.output
	Check 'output is ASCII only' (-not ($r.output -match '[^\x00-\x7F]'))
	Check 'output names the SteamVR folder' ($r.output.Contains($w.steamVR))
	$nowDriver = Get-Hashes $w.driver
	Check 'driver folder holds the new driver, byte-identical' (Same-Hashes $distDriver $nowDriver @('ovrmc-autocal.json'))
	Check 'no file of the old driver is left' (-not $nowDriver.ContainsKey('resources\empty (keep)\note.txt'))
	$marker = Read-Json (Join-Path $w.driver 'ovrmc-autocal.json')
	Check 'marker file has product and version' ($marker -and $marker.product -eq 'OVRMC AutoCal' -and $marker.version -eq $distVersion) ($marker | Out-String)
	Check 'other drivers untouched' (Test-Path -LiteralPath (Join-Path $w.drivers 'otherdriver\driver.vrdrivermanifest'))
	$backups = @(Get-Backups $w)
	Check 'exactly one backup folder' ($backups.Count -eq 1)
	$b1 = $backups[0]
	Check 'backup folder name is a time stamp' ((Split-Path -Leaf $b1) -match '^\d{8}-\d{6}(-\d+)?$')
	Check 'backup: original driver byte-identical' (Same-Hashes $origDriver (Get-Hashes (Join-Path $b1 ('driver\' + $driverName))))
	Check 'backup: legacy options byte-identical' (Same-Hashes $origLegacy (Get-Hashes (Join-Path $b1 'legacy-settings')))
	$bc = Get-Hashes (Join-Path $b1 'config')
	Check 'backup: both ini files byte-identical' ($bc.Count -eq 2 -and $bc['openvr-motioncompensation.ini'] -eq $origConfig['openvr-motioncompensation.ini'] -and $bc['screencorrection.ini'] -eq $origConfig['screencorrection.ini'])
	$bj = Read-Json (Join-Path $b1 'backup.json')
	Check 'backup.json: previous driver detected as original/unknown' ($bj -and $bj.previousDriver.present -eq $true -and $bj.previousDriver.kind -eq 'original-or-unknown')
	Check 'backup.json: lists driver, legacy options and 2 config files' ($bj -and @($bj.items | Where-Object { $_.what -eq 'driver' }).Count -eq 1 -and @($bj.items | Where-Object { $_.what -eq 'legacy-settings' }).Count -eq 1 -and @($bj.items | Where-Object { $_.what -eq 'config' }).Count -eq 2)
	Check 'backup.json: driver item records source and file count' ($bj -and (@($bj.items | Where-Object { $_.what -eq 'driver' })[0].source -eq $w.driver) -and (@($bj.items | Where-Object { $_.what -eq 'driver' })[0].files -eq $origDriver.Count))
	$cfgNow = Get-Hashes $w.config
	Check 'user ini files untouched' ($cfgNow['openvr-motioncompensation.ini'] -eq $origConfig['openvr-motioncompensation.ini'] -and $cfgNow['screencorrection.ini'] -eq $origConfig['screencorrection.ini'] -and $cfgNow['autocal\result.json'] -eq $origConfig['autocal\result.json'])
	Check 'legacy options untouched' (Same-Hashes $origLegacy (Get-Hashes $w.legacy))
	$ij = Read-Json (Join-Path $w.config 'install.json')
	Check 'install.json: version, SteamVR path, driver dir' ($ij -and $ij.version -eq $distVersion -and $ij.steamVRPath -eq $w.steamVR -and $ij.driverDir -eq $w.driver)
	Check 'install.json: install dir, config dir, backup dir' ($ij -and $ij.installDir -eq $w.install -and $ij.configDir -eq $w.config -and $ij.backupDir -eq $b1)
	Check 'install.json has no byte order mark' ([System.IO.File]::ReadAllBytes((Join-Path $w.config 'install.json'))[0] -eq 0x7B)
	$appNow = Get-Hashes $w.install
	Check 'programs copied byte-identical' (Contains-Hashes $distApp $appNow)
	Check 'uninstaller copied into the programs folder' ($appNow.ContainsKey('uninstall.bat') -and $appNow.ContainsKey('scripts\uninstall.ps1') -and $appNow.ContainsKey('scripts\common.ps1'))
	Check 'install.log written' ($appNow.ContainsKey('install.log') -and (Get-Item -LiteralPath (Join-Path $w.install 'install.log')).Length -gt 200)
	$menu = Join-Path $w.startMenu 'OVRMC AutoCal'
	$lnkPanel = Join-Path $menu 'OVRMC Desktop App.lnk'
	$lnkScreen = Join-Path $menu 'OVRMC Screen Correction.lnk'
	$lnkUninstall = Join-Path $menu 'Uninstall OVRMC AutoCal.lnk'
	$lnkDesktop = Join-Path $w.desktop 'OVRMC Desktop App.lnk'
	Check 'four shortcuts exist' ((Test-Path -LiteralPath $lnkPanel) -and (Test-Path -LiteralPath $lnkScreen) -and (Test-Path -LiteralPath $lnkUninstall) -and (Test-Path -LiteralPath $lnkDesktop))
	if (Test-Path -LiteralPath $lnkPanel) {
		$li = Get-LinkInfo $lnkPanel
		Check 'Start Menu shortcut -> ovrmc-panel.exe, working dir, icon' ($li.target -eq (Join-Path $w.install 'ovrmc-panel.exe') -and $li.workingDir -eq $w.install -and $li.icon -eq ((Join-Path $w.install 'ovrmc-panel.exe') + ',0')) ($li | Out-String)
	} else { Check 'Start Menu shortcut -> ovrmc-panel.exe, working dir, icon' $false }
	if (Test-Path -LiteralPath $lnkScreen) { Check 'Screen Correction shortcut -> ovrmc-screen.exe' ((Get-LinkInfo $lnkScreen).target -eq (Join-Path $w.install 'ovrmc-screen.exe')) } else { Check 'Screen Correction shortcut -> ovrmc-screen.exe' $false }
	if (Test-Path -LiteralPath $lnkUninstall) { Check 'Uninstall shortcut -> installed uninstall.bat' ((Get-LinkInfo $lnkUninstall).target -eq (Join-Path $w.install 'uninstall.bat')) } else { Check 'Uninstall shortcut -> installed uninstall.bat' $false }
	if (Test-Path -LiteralPath $lnkDesktop) { Check 'Desktop shortcut -> ovrmc-panel.exe' ((Get-LinkInfo $lnkDesktop).target -eq (Join-Path $w.install 'ovrmc-panel.exe')) } else { Check 'Desktop shortcut -> ovrmc-panel.exe' $false }
	Check 'Desktop has only the one shortcut' (@([System.IO.Directory]::GetFileSystemEntries($w.desktop)).Count -eq 1)
	Check 'install.json records the 4 shortcuts' ($ij -and @($ij.shortcuts).Count -eq 4 -and (@($ij.shortcuts) -contains $lnkDesktop))
	Check 'summary mentions backup, uninstall.bat, the wizard and the legacy overlay' ($r.output.Contains($b1) -and $r.output.Contains('uninstall.bat') -and $r.output -match 'setup wizard opens by itself' -and $r.output -match 'Startup Overlay Apps')

	# ------------------------------------------------------------ 2
	Section '2. second install over itself'
	Write-Text (Join-Path $w.config 'OpenVR-MotionCompensation.ini') "[general]`r`nenabled=0`r`n; changed between installs`r`n"
	$cfgBefore2 = Get-Hashes $w.config
	$r = Run-Script $install ((World-Args $w) + @('-Yes', '-Shortcuts', 'no'))
	Check 'second install exits with code 0' ($r.code -eq 0) $r.output
	$backups = @(Get-Backups $w)
	Check 'two backup folders, the first one kept' ($backups.Count -eq 2 -and ($backups -contains $b1))
	$b2 = @($backups | Where-Object { $_ -ne $b1 })[0]
	$bj2 = Read-Json (Join-Path $b2 'backup.json')
	Check 'second backup: previous driver detected as ours' ($bj2 -and $bj2.previousDriver.kind -eq 'ovrmc-autocal' -and $bj2.previousDriver.version -eq $distVersion)
	Check 'second backup: remembers the first installation and its backup' ($bj2 -and $bj2.previousInstall.backupDir -eq $b1)
	Check 'second backup: contains our driver incl. marker' ((Get-Hashes (Join-Path $b2 ('driver\' + $driverName))).ContainsKey('ovrmc-autocal.json'))
	Check 'second backup: has the changed ini' ((Get-Hashes (Join-Path $b2 'config'))['openvr-motioncompensation.ini'] -eq $cfgBefore2['openvr-motioncompensation.ini'])
	Check 'first backup still holds the original driver' (Same-Hashes $origDriver (Get-Hashes (Join-Path $b1 ('driver\' + $driverName))))
	Check 'user ini untouched by the second install' ((Get-Hashes $w.config)['openvr-motioncompensation.ini'] -eq $cfgBefore2['openvr-motioncompensation.ini'])
	$ij = Read-Json (Join-Path $w.config 'install.json')
	Check 'install.json now points to the second backup' ($ij -and $ij.backupDir -eq $b2)
	Check 'shortcuts of the first install stay recorded (-Shortcuts no)' ($ij -and @($ij.shortcuts).Count -eq 4)
	Check 'driver still complete' (Same-Hashes $distDriver (Get-Hashes $w.driver) @('ovrmc-autocal.json'))

	# ------------------------------------------------------------ 3
	Section '3. uninstall -List, refusal while running'
	$r = Run-Script $uninstall @('-ConfigDir', $w.config, '-List')
	Check '-List exits 0 and shows both backups' ($r.code -eq 0 -and $r.output.Contains((Split-Path -Leaf $b1)) -and $r.output.Contains((Split-Path -Leaf $b2)))
	$before = Get-Hashes $w.base
	$r = Run-Script $uninstall (@('-ConfigDir', $w.config, '-InstallDir', $w.install, '-LegacySettingsDir', $w.legacy, '-Yes', '-PretendRunning', 'vrserver'))
	Check 'uninstall refuses while vrserver runs (non-zero exit)' ($r.code -ne 0 -and $r.output -match 'vrserver\.exe')
	Check 'refused uninstall changed nothing' (Same-Hashes $before (Get-Hashes $w.base))

	# ------------------------------------------------------------ 4
	Section '4. uninstall after two installs: back to the ORIGINAL driver'
	$r = Run-Script $uninstall ((World-Args $w $true) + @('-Yes'))
	Check 'uninstall exits with code 0' ($r.code -eq 0) $r.output
	Check 'original driver restored byte-identical' (Same-Hashes $origDriver (Get-Hashes $w.driver))
	Check 'no marker file in the restored driver' (-not (Test-Path -LiteralPath (Join-Path $w.driver 'ovrmc-autocal.json')))
	Check 'shortcuts removed' (-not (Test-Path -LiteralPath $lnkPanel) -and -not (Test-Path -LiteralPath $lnkScreen) -and -not (Test-Path -LiteralPath $lnkUninstall) -and -not (Test-Path -LiteralPath $lnkDesktop))
	Check 'Start Menu folder removed, Programs folder kept' (-not (Test-Path -LiteralPath $menu) -and (Test-Path -LiteralPath $w.startMenu))
	Check 'programs folder removed' (-not (Test-Path -LiteralPath $w.install))
	Check 'settings kept by default' ((Get-Hashes $w.config)['openvr-motioncompensation.ini'] -eq $cfgBefore2['openvr-motioncompensation.ini'] -and (Test-Path -LiteralPath (Join-Path $w.config 'autocal\result.json')))
	Check 'both backups kept' (@(Get-Backups $w).Count -eq 2)
	Check 'install.json removed' (-not (Test-Path -LiteralPath (Join-Path $w.config 'install.json')))
	Check 'legacy options still identical' (Same-Hashes $origLegacy (Get-Hashes $w.legacy))
	Check 'other drivers untouched' (Test-Path -LiteralPath (Join-Path $w.drivers 'otherdriver\driver.vrdrivermanifest'))

	Section '5. uninstall again (idempotent)'
	$before = Get-Hashes $w.base
	$r = Run-Script $uninstall ((World-Args $w $true) + @('-Yes'))
	Check 'second uninstall exits with code 0' ($r.code -eq 0) $r.output
	Check 'second uninstall says there is nothing to do' ($r.output -match 'Nothing to do')
	Check 'second uninstall changed nothing (except its log)' (Same-Hashes $before (Get-Hashes $w.base) @(((Join-Path $w.config 'uninstall.log').Substring($w.base.Length + 1)).ToLower()))

	# ------------------------------------------------------------ 6
	Section '6. install once, uninstall the first install; legacy options restored when missing'
	$w = New-World 'w2 (first)'
	Use-World $w
	$origDriver = Get-Hashes $w.driver
	$origLegacy = Get-Hashes $w.legacy
	# Only -StartMenuDir / -DesktopDir / -SteamDir given: the other locations come from (fake) LOCALAPPDATA / APPDATA.
	$r = Run-Script $install @('-StartMenuDir', $w.startMenu, '-DesktopDir', $w.desktop, '-SteamDir', $w.steam, '-SkipRunningCheck', '-NoElevate', '-Yes')
	Check 'install with default locations exits 0 (-Yes implies shortcuts)' ($r.code -eq 0) $r.output
	Check 'default InstallDir = %LOCALAPPDATA%\Programs\OVRMC-AutoCal' (Test-Path -LiteralPath (Join-Path $w.install 'ovrmc-panel.exe'))
	Check 'default ConfigDir = %LOCALAPPDATA%\OpenVR-MotionCompensation' (Test-Path -LiteralPath (Join-Path $w.config 'install.json'))
	Check 'shortcuts created under -Yes with -Shortcuts ask' ((Test-Path -LiteralPath (Join-Path $w.desktop 'OVRMC Desktop App.lnk')) -and (Test-Path -LiteralPath (Join-Path $w.startMenu 'OVRMC AutoCal\OVRMC Desktop App.lnk')))
	[System.IO.Directory]::Delete($w.legacy, $true)
	$r = Run-Script $uninstall @('-Yes', '-SkipRunningCheck')
	Check 'uninstall with everything from install.json exits 0' ($r.code -eq 0) $r.output
	Check 'original driver restored byte-identical' (Same-Hashes $origDriver (Get-Hashes $w.driver))
	Check 'missing legacy options restored byte-identical' (Same-Hashes $origLegacy (Get-Hashes $w.legacy))
	Check 'programs folder and shortcuts removed' (-not (Test-Path -LiteralPath $w.install) -and -not (Test-Path -LiteralPath (Join-Path $w.desktop 'OVRMC Desktop App.lnk')) -and -not (Test-Path -LiteralPath (Join-Path $w.startMenu 'OVRMC AutoCal')))

	# ------------------------------------------------------------ 7
	Section '7. changed legacy options: kept under -Yes, overwritten with -RestoreLegacySettings yes; -RemoveSettings; -PurgeAll'
	$w = New-World 'w3'
	Use-World $w
	$origLegacy = Get-Hashes $w.legacy
	$r = Run-Script $install ((World-Args $w) + @('-Yes', '-Shortcuts', 'no'))
	Check 'install (-Shortcuts no) exits 0' ($r.code -eq 0) $r.output
	Check 'no shortcuts created with -Shortcuts no' (-not (Test-Path -LiteralPath (Join-Path $w.startMenu 'OVRMC AutoCal')) -and @([System.IO.Directory]::GetFileSystemEntries($w.desktop)).Count -eq 0)
	Write-Text (Join-Path $w.legacy 'OpenVRMotionCompensation.ini') "[driver]`r`nlpf_beta=0.9`r`n"
	$changedLegacy = Get-Hashes $w.legacy
	$r = Run-Script $uninstall ((World-Args $w $true) + @('-Yes'))
	Check 'uninstall exits 0' ($r.code -eq 0) $r.output
	Check 'changed legacy options kept under -Yes' (Same-Hashes $changedLegacy (Get-Hashes $w.legacy))
	$r = Run-Script $install ((World-Args $w) + @('-Yes', '-Shortcuts', 'no'))
	Check 're-install exits 0' ($r.code -eq 0) $r.output
	$firstBackup = @(Get-Backups $w)[0]
	$r = Run-Script $uninstall ((World-Args $w $true) + @('-Yes', '-Backup', (Split-Path -Leaf $firstBackup), '-RestoreLegacySettings', 'yes', '-RemoveSettings', 'yes'))
	Check 'uninstall -Backup <name> -RestoreLegacySettings yes -RemoveSettings yes exits 0' ($r.code -eq 0) $r.output
	Check 'legacy options overwritten from the chosen backup' (Same-Hashes $origLegacy (Get-Hashes $w.legacy))
	Check 'settings deleted, backups kept' (-not (Test-Path -LiteralPath (Join-Path $w.config 'OpenVR-MotionCompensation.ini')) -and -not (Test-Path -LiteralPath (Join-Path $w.config 'autocal')) -and @(Get-Backups $w).Count -eq 2)
	$r = Run-Script $uninstall ((World-Args $w $true) + @('-Yes', '-PurgeAll'))
	Check '-PurgeAll exits 0 and deletes the settings folder with the backups' ($r.code -eq 0 -and -not (Test-Path -LiteralPath $w.config)) $r.output

	# ------------------------------------------------------------ 8
	Section '8. no previous driver; -NoRestore; unknown backup'
	$w = New-World 'w4' $false
	Use-World $w
	$r = Run-Script $install ((World-Args $w) + @('-Yes', '-Shortcuts', 'no', '-SteamVRPath', $w.steamVR))
	Check 'install into a SteamVR without the driver exits 0 (-SteamVRPath)' ($r.code -eq 0) $r.output
	$bj = Read-Json (Join-Path (@(Get-Backups $w)[0]) 'backup.json')
	Check 'backup.json records that there was no previous driver' ($bj -and $bj.previousDriver.present -eq $false -and $bj.previousDriver.kind -eq 'none')
	$before = Get-Hashes $w.base
	$r = Run-Script $uninstall ((World-Args $w $true) + @('-Yes', '-Backup', 'no-such-backup'))
	Check 'unknown -Backup fails with non-zero exit and changes nothing' ($r.code -ne 0 -and (Same-Hashes $before (Get-Hashes $w.base)))
	$r = Run-Script $uninstall ((World-Args $w $true) + @('-Yes'))
	Check 'uninstall exits 0 and removes the driver folder completely' ($r.code -eq 0 -and -not (Test-Path -LiteralPath $w.driver)) $r.output
	$w = New-World 'w5'
	Use-World $w
	$r = Run-Script $install ((World-Args $w) + @('-Yes', '-Shortcuts', 'no'))
	$r2 = Run-Script $uninstall ((World-Args $w $true) + @('-Yes', '-NoRestore'))
	Check '-NoRestore removes our driver and puts nothing back' ($r.code -eq 0 -and $r2.code -eq 0 -and -not (Test-Path -LiteralPath $w.driver)) $r2.output

	# ------------------------------------------------------------ 9
	Section '9. refusals: running programs, SteamVR not found, bad path, incomplete download, no write permission'
	$w = New-World 'w6'
	Use-World $w
	$before = Get-Hashes $w.base
	$args9 = @(World-Args $w | Where-Object { $_ -ne '-SkipRunningCheck' })
	$r = Run-Script $install ($args9 + @('-Yes', '-Shortcuts', 'yes', '-PretendRunning', 'vrmonitor,ovrmc-panel'))
	Check 'install refuses while SteamVR / our apps run (non-zero exit)' ($r.code -ne 0 -and $r.output -match 'vrmonitor\.exe' -and $r.output -match 'ovrmc-panel\.exe') $r.output
	Check 'refused install changed nothing' ((Same-Hashes $before (Get-Hashes $w.base)) -and -not (Test-Path -LiteralPath $w.install))

	$emptySteam = Join-Path $w.base 'No Steam (here)'
	[void][System.IO.Directory]::CreateDirectory($emptySteam)
	$before = Get-Hashes $w.base
	$r = Run-Script $install @('-ConfigDir', $w.config, '-InstallDir', $w.install, '-LegacySettingsDir', $w.legacy, '-StartMenuDir', $w.startMenu, '-DesktopDir', $w.desktop, '-SourceDir', $script:Dist, '-OpenVRPathsFile', (Join-Path $w.base 'missing.vrpath'), '-SteamDir', $emptySteam, '-SkipRunningCheck', '-NoElevate', '-Yes', '-Shortcuts', 'yes')
	Check 'SteamVR not found under -Yes: non-zero exit with a clear message' ($r.code -ne 0 -and $r.output -match 'SteamVR was not found') $r.output
	Check 'SteamVR not found: nothing changed, nothing created' ((Same-Hashes $before (Get-Hashes $w.base)) -and -not (Test-Path -LiteralPath $w.install) -and -not (Test-Path -LiteralPath (Join-Path $w.config 'backup')) -and @([System.IO.Directory]::GetFileSystemEntries($w.desktop)).Count -eq 0)

	$r = Run-Script $install ((World-Args $w) + @('-Yes', '-SteamVRPath', $emptySteam))
	Check 'bad -SteamVRPath: non-zero exit, nothing changed' ($r.code -ne 0 -and (Same-Hashes $before (Get-Hashes $w.base)) -and -not (Test-Path -LiteralPath $w.install)) $r.output

	if (-not $DistDir) {
		$broken = Join-Path $root 'broken dist'
		New-FakeDist $broken
		[System.IO.File]::Delete((Join-Path $broken 'app\ovrmc-panel.exe'))
		$r = Run-Script (Join-Path $broken 'scripts\install.ps1') (@(World-Args $w | Where-Object { $_ -ne $script:Dist -and $_ -ne '-SourceDir' }) + @('-Yes'))
		Check 'incomplete download: non-zero exit, nothing changed' ($r.code -ne 0 -and $r.output -match 'incomplete' -and (Same-Hashes $before (Get-Hashes $w.base)) -and -not (Test-Path -LiteralPath $w.install)) $r.output
	}

	$deniedDir = $w.drivers
	$account = [System.Security.Principal.WindowsIdentity]::GetCurrent().Name
	$null = & icacls.exe $deniedDir /deny ($account + ':(WD,AD)') 2>&1
	$r = Run-Script $install ((World-Args $w) + @('-Yes', '-Shortcuts', 'yes'))
	$null = & icacls.exe $deniedDir /remove:d $account 2>&1
	$deniedDir = ''
	Check 'no write permission in drivers: non-zero exit, explains administrator rights' ($r.code -ne 0 -and $r.output -match 'administrator') $r.output
	Check 'no write permission: nothing changed' ((Same-Hashes $before (Get-Hashes $w.base)) -and -not (Test-Path -LiteralPath $w.install))

	# ------------------------------------------------------------ 10
	Section '10. SteamVR in a second Steam library (libraryfolders.vdf), no openvrpaths.vrpath'
	$w = New-World 'w7' $true $true
	Use-World $w
	[System.IO.File]::Delete($w.vrpath)
	$origDriver = Get-Hashes $w.driver
	$r = Run-Script $install ((World-Args $w) + @('-Yes', '-Shortcuts', 'yes'))
	Check 'install exits 0' ($r.code -eq 0) $r.output
	Check 'driver installed in the library found through libraryfolders.vdf' ((Same-Hashes $distDriver (Get-Hashes $w.driver) @('ovrmc-autocal.json')) -and $w.driver -like '*Games (D)*')

	Section '11. the installed uninstall.bat, started from inside the programs folder'
	$bat = Join-Path $w.install 'uninstall.bat'
	$batArgs = '-ConfigDir "{0}" -Yes -SkipRunningCheck' -f $w.config
	$previous = $ErrorActionPreference
	$ErrorActionPreference = 'Continue'
	$process = Start-Process -FilePath $env:ComSpec -ArgumentList ('/d /c ""' + $bat + '" ' + $batArgs + '"') -WorkingDirectory $w.install -WindowStyle Hidden -PassThru -Wait -RedirectStandardOutput (Join-Path $root 'bat-out.txt') -RedirectStandardError (Join-Path $root 'bat-err.txt')
	$ErrorActionPreference = $previous
	$batOut = [System.IO.File]::ReadAllText((Join-Path $root 'bat-out.txt')) + [System.IO.File]::ReadAllText((Join-Path $root 'bat-err.txt'))
	Check 'uninstall.bat exits with code 0' ($process.ExitCode -eq 0) $batOut
	for ($i = 0; $i -lt 60 -and (Test-Path -LiteralPath $w.install); $i++) { Start-Sleep -Milliseconds 500 }   # removed by a helper after the batch file ended
	Check 'uninstall.bat removed its own programs folder' (-not (Test-Path -LiteralPath $w.install)) $batOut
	Check 'uninstall.bat restored the original driver byte-identical' (Same-Hashes $origDriver (Get-Hashes $w.driver))
	Check 'uninstall.bat removed the shortcuts' (-not (Test-Path -LiteralPath (Join-Path $w.desktop 'OVRMC Desktop App.lnk')) -and -not (Test-Path -LiteralPath (Join-Path $w.startMenu 'OVRMC AutoCal')))
	Check 'no error noise from cmd.exe' (-not ($batOut -match 'cannot be found|cannot find'))

	Section '12. install.bat passes its options on and returns the exit code'
	$bat = Join-Path $script:Dist 'install.bat'
	$batArgs = '-ConfigDir "{0}" -InstallDir "{1}" -LegacySettingsDir "{2}" -StartMenuDir "{3}" -DesktopDir "{4}" -SteamDir "{5}" -OpenVRPathsFile "{6}" -SkipRunningCheck -NoElevate -Yes -Shortcuts no' -f $w.config, $w.install, $w.legacy, $w.startMenu, $w.desktop, $w.steam, $w.vrpath
	$ErrorActionPreference = 'Continue'
	$process = Start-Process -FilePath $env:ComSpec -ArgumentList ('/d /c ""' + $bat + '" ' + $batArgs + '"') -WorkingDirectory $root -WindowStyle Hidden -PassThru -Wait -RedirectStandardOutput (Join-Path $root 'bat-out.txt') -RedirectStandardError (Join-Path $root 'bat-err.txt')
	$ErrorActionPreference = $previous
	$batOut = [System.IO.File]::ReadAllText((Join-Path $root 'bat-out.txt')) + [System.IO.File]::ReadAllText((Join-Path $root 'bat-err.txt'))
	Check 'install.bat exits 0 and installs' ($process.ExitCode -eq 0 -and (Test-Path -LiteralPath (Join-Path $w.driver 'ovrmc-autocal.json')) -and (Test-Path -LiteralPath (Join-Path $w.install 'ovrmc-panel.exe'))) $batOut
	$ErrorActionPreference = 'Continue'
	$process = Start-Process -FilePath $env:ComSpec -ArgumentList ('/d /c ""' + $bat + '" ' + $batArgs + ' -PretendRunning vrserver"').Replace('-SkipRunningCheck ', '') -WorkingDirectory $root -WindowStyle Hidden -PassThru -Wait -RedirectStandardOutput (Join-Path $root 'bat-out.txt') -RedirectStandardError (Join-Path $root 'bat-err.txt')
	$ErrorActionPreference = $previous
	Check 'install.bat returns a non-zero exit code on failure' ($process.ExitCode -ne 0)
}
catch {
	$script:Fail++
	Write-Host ('FAIL  test script error: ' + $_.Exception.Message) -ForegroundColor Red
	Write-Host $_.ScriptStackTrace
}
finally {
	if ($deniedDir) { try { $null = & icacls.exe $deniedDir /remove:d ([System.Security.Principal.WindowsIdentity]::GetCurrent().Name) 2>&1 } catch { } }
	$env:LOCALAPPDATA = $savedLocal
	$env:APPDATA = $savedRoaming
	if (-not $Keep) {
		try { if ([System.IO.Directory]::Exists($root)) { [System.IO.Directory]::Delete($root, $true) } }
		catch { Write-Host ("could not remove $root : " + $_.Exception.Message) }
	} else { Write-Host ("kept: $root") }
}

Write-Host ''
Write-Host ("{0} passed, {1} failed" -f $script:Pass, $script:Fail)
if ($script:Fail -gt 0) {
	foreach ($name in $script:Failed) { Write-Host ('  failed: ' + $name) }
	exit 1
}
exit 0
