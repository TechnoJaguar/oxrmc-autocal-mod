<#
OXRMC AutoCal installer (the OpenXR layer). Normally started through install.bat (double-click).

Copies the layer, the setup wizard and the desktop programs into %ProgramFiles%\OXRMC-AutoCal and registers the
layer with OpenXR (HKLM\SOFTWARE\Khronos\OpenXR\1\ApiLayers\Implicit), which needs administrator rights: Windows
asks once. If another motion-compensation layer (OpenXR-MotionCompensation) is registered and switched on, the
installer offers to switch it off - two of them would compensate twice. uninstall.bat switches it on again.
Your settings (%LOCALAPPDATA%\OXRMC-AutoCal) are never touched by the installer.

Options (all optional):
  -InstallDir <dir>         where everything goes; default %ProgramFiles%\OXRMC-AutoCal
  -StartMenuDir <dir>       Start Menu "Programs" folder; default: the current user's
  -Shortcuts ask|yes|no     create Start Menu shortcuts (default ask)
  -OtherLayers ask|disable|keep   what to do with another motion-compensation layer (default ask)
  -Yes                      no questions: assume yes
For tests and unusual setups:
  -SourceDir <dir>          the unpacked distribution (default: the folder above this script)
  -RegistryRoot <key>       registry key to register in instead of the OpenXR one (PowerShell path)
  -NoElevate                never restart as administrator
#>
[CmdletBinding()]
param(
	[string]$InstallDir = '',
	[string]$StartMenuDir = '',
	[ValidateSet('ask', 'yes', 'no')][string]$Shortcuts = 'ask',
	[ValidateSet('ask', 'disable', 'keep')][string]$OtherLayers = 'ask',
	[switch]$Yes,
	[string]$SourceDir = '',
	[string]$RegistryRoot = '',
	[switch]$NoElevate,
	[switch]$FromBatch,
	[switch]$Pause
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')
. (Join-Path $PSScriptRoot 'common-openxr.ps1')

function Invoke-Install {
	Say ''
	Say '  OXRMC AutoCal - installer' 'Cyan'
	Say '  (motion compensation for OpenXR headsets on motion rigs)'

	$source = Get-FullPath $(if ($SourceDir) { $SourceDir } else { Join-Path $PSScriptRoot '..' })
	$installDir = Get-FullPath $(if ($InstallDir) { $InstallDir } else { Join-Path $env:ProgramFiles 'OXRMC-AutoCal' })
	$startMenu = Get-FullPath $(if ($StartMenuDir) { $StartMenuDir } else { [Environment]::GetFolderPath('Programs') })
	$registry = $(if ($RegistryRoot) { $RegistryRoot } else { $script:XrImplicitKey })
	$assumeYes = [bool]$Yes

	$manifestName = $script:XrLayerName + '.json'
	foreach ($needed in (Join-Path $source ('layer\' + $manifestName)),
	                    (Join-Path $source ('layer\' + $script:XrLayerName + '.dll')),
	                    (Join-Path $source 'app\ovrmc-panel.exe'),
	                    (Join-Path $source 'app\wizard\ovrmc-wizard.exe'),
	                    (Join-Path $source 'uninstall.bat'),
	                    (Join-Path $source 'scripts\uninstall-openxr.ps1')) {
		if (-not (Test-File $needed)) {
			Fail ("This download is incomplete: $needed is missing. Unpack the whole zip file first, then run install.bat from the unpacked folder.")
		}
	}
	$version = ''
	$versionFile = Join-Path $source 'VERSION.txt'
	if (Test-File $versionFile) { $version = ([System.IO.File]::ReadAllLines($versionFile) | Select-Object -First 1) }

	# ---- administrator rights: the layer is registered for the whole computer and lives in Program Files
	if ((Test-XrNeedsElevation $registry $installDir) -and -not (Test-IsAdministrator)) {
		if ($NoElevate) { Fail 'Administrator rights are needed to register an OpenXR layer. Run install.bat again and answer the Windows prompt with Yes.' }
		Say ''
		Say 'Registering an OpenXR layer needs administrator rights: Windows asks for them now.'
		$parameters = @{}; foreach ($key in $PSBoundParameters.Keys) { $parameters[$key] = $PSBoundParameters[$key] }
		$parameters['SourceDir'] = $source
		$parameters['StartMenuDir'] = $startMenu
		return (Restart-XrElevated $PSCommandPath $parameters)
	}

	Say-Step 'Checking'
	Say ("  from: $source")
	Say ("  to:   $installDir")
	$installedDll = Join-Path $installDir ('layer\' + $script:XrLayerName + '.dll')
	if (Test-XrFileInUse $installedDll) {
		Fail 'The layer is in use: close every VR game, the setup wizard and the desktop app, then run install.bat again.'
	}
	foreach ($exe in 'app\ovrmc-panel.exe', 'app\wizard\ovrmc-wizard.exe', 'app\ovrmc-screen.exe') {
		if (Test-XrFileInUse (Join-Path $installDir $exe)) {
			Fail ((Split-Path -Leaf $exe) + ' is still running: close it, then run install.bat again.')
		}
	}

	# ---- another motion-compensation layer
	$others = @(Get-XrOtherLayers $registry | Where-Object { $_.Enabled })
	$disabled = @()
	$previous = Read-JsonFile (Join-Path $installDir $script:XrMarkerFileName)
	foreach ($name in @(Get-Prop $previous 'disabledLayers' @())) { if ($name) { $disabled += [string]$name } }
	if ($others.Count -gt 0) {
		Say-Step 'Another motion-compensation layer is installed'
		foreach ($o in $others) { Say ('  ' + $o.Name) }
		Say '  With both switched on, the headset would be compensated twice.'
		$switchOff = $false
		if ($OtherLayers -eq 'disable') { $switchOff = $true }
		elseif ($OtherLayers -eq 'ask') { $switchOff = Ask-YesNo 'Switch it off? (uninstall.bat switches it on again)' $true $assumeYes }
		if ($switchOff) {
			foreach ($o in $others) {
				Set-ItemProperty -Path $registry -Name $o.Name -Value 1 -Type DWord
				if ($disabled -notcontains $o.Name) { $disabled += $o.Name }
				Say ('  switched off: ' + $o.Name) 'Green'
			}
		} else {
			Say '  Left switched on. Use only one of the two at a time.' 'Yellow'
		}
	}

	# ---- files
	Say-Step 'Copying'
	foreach ($part in 'layer', 'app', 'scripts', 'docs') {
		$from = Join-Path $source $part
		$to = Join-Path $installDir $part
		if (Test-Dir $to) { Remove-Tree $to }
		if (Test-Dir $from) { Copy-Tree $from $to }
	}
	foreach ($file in 'uninstall.bat', 'README.txt', 'LICENSE', 'THIRD-PARTY.md', 'THIRD-PARTY-NOTICES.md', 'VERSION.txt') {
		$from = Join-Path $source $file
		if (Test-File $from) { [System.IO.File]::Copy($from, (Join-Path $installDir $file), $true) }
	}
	$problems = @()
	foreach ($part in 'layer', 'app') {
		foreach ($problem in (Compare-Tree (Join-Path $source $part) (Join-Path $installDir $part))) { $problems += [string]$problem }
	}
	if ($problems.Count -gt 0) { Fail ('Copying failed: ' + (($problems | Select-Object -First 3) -join '; ')) }
	Say '  done' 'Green'

	# ---- registration: one value per layer manifest, 0 = switched on
	Say-Step 'Registering the layer with OpenXR'
	$manifest = Join-Path $installDir ('layer\' + $manifestName)
	if (-not (Test-Path -LiteralPath $registry)) { [void](New-Item -Path $registry -Force) }
	foreach ($stale in @(Get-XrOwnLayers $registry)) {
		if ($stale.Name -ine $manifest) { Remove-ItemProperty -Path $registry -Name $stale.Name -ErrorAction SilentlyContinue }
	}
	Set-ItemProperty -Path $registry -Name $manifest -Value 0 -Type DWord
	Say ("  $manifest") 'Green'

	# ---- shortcuts
	$links = @()
	$wantShortcuts = $false
	if ($Shortcuts -eq 'yes') { $wantShortcuts = $true }
	elseif ($Shortcuts -eq 'ask') { $wantShortcuts = Ask-YesNo 'Create Start Menu shortcuts?' $true $assumeYes }
	if ($wantShortcuts) {
		$folder = Join-Path $startMenu $script:XrStartMenuFolder
		$app = Join-Path $installDir 'app'
		$panel = Join-Path $app 'ovrmc-panel.exe'
		$wizard = Join-Path $app 'wizard\ovrmc-wizard.exe'
		$links += New-XrShortcut (Join-Path $folder 'OXRMC AutoCal Setup.lnk') $wizard '--openxr --force' (Split-Path -Parent $wizard) $panel 'Setup wizard: finds your rig''s pivot (put the headset on)'
		$links += New-XrShortcut (Join-Path $folder 'OXRMC AutoCal Desktop App.lnk') $panel '--openxr' $app $panel 'Settings and live status'
		$screen = Join-Path $app 'ovrmc-screen.exe'
		# (called plain "Screen Correction" up to 1.1.2: an update must not leave that one behind)
		Remove-Item -LiteralPath (Join-Path $folder 'Screen Correction.lnk') -Force -ErrorAction SilentlyContinue
		if (Test-File $screen) { $links += New-XrShortcut (Join-Path $folder 'OVRMC Screen Correction.lnk') $screen '' $app $screen 'OVRMC Screen Correction - for motion rigs with static monitors' }
		$links += New-XrShortcut (Join-Path $folder 'Uninstall OXRMC AutoCal.lnk') (Join-Path $installDir 'uninstall.bat') '' $installDir '' 'Remove OXRMC AutoCal'
		Say ("  Start Menu: $folder") 'Green'
	}

	Write-JsonFile (Join-Path $installDir $script:XrMarkerFileName) ([ordered]@{
		product = $script:XrProductName
		version = $version
		installedAt = (Get-Date).ToString('s')
		installDir = $installDir
		registryRoot = $registry
		manifest = $manifest
		disabledLayers = @($disabled)
		shortcuts = @($links)
	})

	Say ''
	Say 'Installed.' 'Green'
	Say ''
	Say 'Next:'
	Say '  1. Start your motion software and switch on its motion-compensation output.'
	Say '  2. Switch the headset on and start its software (the OpenXR runtime).'
	Say '  3. Start "OXRMC AutoCal Setup" from the Start Menu and put the headset on.'
	Say '  Afterwards every OpenXR game is compensated. CTRL+INS switches it on and off, CTRL+DEL re-centres.'
	Say ''
	Say 'SAFETY: the setup wizard can move the rig by itself if you choose so. Keep people and objects clear,'
	Say 'keep the emergency stop within reach and start with small moves.' 'Yellow'
	return 0
}

$exitCode = 1
try {
	$exitCode = Invoke-Install
} catch {
	Write-Host ''
	Say ('INSTALLATION FAILED: ' + (Get-FailText $_)) 'Red'
	Write-Log ($_.ScriptStackTrace)
	$exitCode = 1
}
if ($Pause -and -not $Yes) { try { [void](Read-Host 'Press Enter to close this window') } catch { } }
else { Wait-IfDoubleClicked ([bool]$FromBatch) ([bool]$Yes) }
exit $exitCode
