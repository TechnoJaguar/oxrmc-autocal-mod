<#
OXRMC AutoCal uninstaller (the OpenXR layer). Normally started through uninstall.bat (double-click).

Removes the layer's registration, the installed files and the shortcuts, and switches a motion-compensation layer
back on that the installer had switched off. Your settings (%LOCALAPPDATA%\OXRMC-AutoCal) stay unless you ask for
their removal.

Options (all optional):
  -InstallDir <dir>     the installation to remove; default: the folder above this script, else %ProgramFiles%\OXRMC-AutoCal
  -RemoveSettings       also delete the settings folder
  -ConfigDir <dir>      settings folder; default %LOCALAPPDATA%\OXRMC-AutoCal
  -Yes                  no questions: assume yes
For tests and unusual setups:
  -RegistryRoot <key>   registry key the layer was registered in (default: recorded by the installer)
  -NoElevate            never restart as administrator
#>
[CmdletBinding()]
param(
	[string]$InstallDir = '',
	[switch]$RemoveSettings,
	[string]$ConfigDir = '',
	[switch]$Yes,
	[string]$RegistryRoot = '',
	[switch]$NoElevate,
	[switch]$FromBatch,
	[switch]$Pause
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')
. (Join-Path $PSScriptRoot 'common-openxr.ps1')

function Invoke-Uninstall {
	Say ''
	Say '  OXRMC AutoCal - uninstaller' 'Cyan'

	# (PowerShell names are case-insensitive: $installDir IS the parameter -InstallDir.)
	if ($InstallDir) { $installDir = Get-FullPath $InstallDir }
	else {
		$above = Get-FullPath (Join-Path $PSScriptRoot '..')
		if (Test-File (Join-Path $above $script:XrMarkerFileName)) { $installDir = $above }
		else { $installDir = Get-FullPath (Join-Path $env:ProgramFiles 'OXRMC-AutoCal') }
	}
	$marker = Read-JsonFile (Join-Path $installDir $script:XrMarkerFileName)
	if ($null -eq $marker) { Fail ("No OXRMC AutoCal installation found in $installDir.") }
	$registry = $(if ($RegistryRoot) { $RegistryRoot } else { [string](Get-Prop $marker 'registryRoot' $script:XrImplicitKey) })
	$configDir = Get-FullPath $(if ($ConfigDir) { $ConfigDir } else { Join-Path $env:LOCALAPPDATA 'OXRMC-AutoCal' })
	$assumeYes = [bool]$Yes

	if ((Test-XrNeedsElevation $registry $installDir) -and -not (Test-IsAdministrator)) {
		if ($NoElevate) { Fail 'Administrator rights are needed to remove an OpenXR layer. Run uninstall.bat again and answer the Windows prompt with Yes.' }
		Say ''
		Say 'Removing an OpenXR layer needs administrator rights: Windows asks for them now.'
		$parameters = @{}; foreach ($key in $PSBoundParameters.Keys) { $parameters[$key] = $PSBoundParameters[$key] }
		$parameters['InstallDir'] = $installDir
		return (Restart-XrElevated $PSCommandPath $parameters)
	}

	Say ("  installation: $installDir")
	if (-not (Ask-YesNo 'Remove OXRMC AutoCal?' $true $assumeYes)) {
		Say 'Nothing was changed.'
		return 0
	}
	if (Test-XrFileInUse (Join-Path $installDir ('layer\' + $script:XrLayerName + '.dll'))) {
		Fail 'The layer is in use: close every VR game, the setup wizard and the desktop app, then run uninstall.bat again.'
	}

	Say-Step 'Removing the registration'
	foreach ($own in @(Get-XrOwnLayers $registry)) {
		Remove-ItemProperty -Path $registry -Name $own.Name -ErrorAction SilentlyContinue
		Say ('  ' + $own.Name) 'Green'
	}
	$restore = @(Get-Prop $marker 'disabledLayers' @())
	if ($restore.Count -gt 0) {
		$present = @{}
		foreach ($value in @(Get-XrLayerValues $registry)) { $present[$value.Name] = $value }
		foreach ($name in $restore) {
			if ($name -and $present.ContainsKey([string]$name) -and -not $present[[string]$name].Enabled) {
				Set-ItemProperty -Path $registry -Name ([string]$name) -Value 0 -Type DWord
				Say ('  switched on again: ' + $name) 'Green'
			}
		}
	}

	Say-Step 'Removing files'
	foreach ($link in @(Get-Prop $marker 'shortcuts' @())) {
		if ($link -and (Test-File ([string]$link))) {
			[System.IO.File]::Delete([string]$link)
			$folder = Split-Path -Parent ([string]$link)
			if ((Test-Dir $folder) -and @([System.IO.Directory]::GetFileSystemEntries($folder)).Count -eq 0) { [System.IO.Directory]::Delete($folder) }
		}
	}
	foreach ($part in 'layer', 'app', 'docs', 'scripts') {
		$dir = Join-Path $installDir $part
		if (Test-Dir $dir) { Remove-Tree $dir }
	}
	foreach ($file in 'uninstall.bat', 'README.txt', 'LICENSE', 'THIRD-PARTY.md', 'THIRD-PARTY-NOTICES.md', 'VERSION.txt', $script:XrMarkerFileName) {
		$path = Join-Path $installDir $file
		if (Test-File $path) { [System.IO.File]::Delete($path) }
	}
	if ((Test-Dir $installDir) -and @([System.IO.Directory]::GetFileSystemEntries($installDir)).Count -eq 0) {
		try { [System.IO.Directory]::Delete($installDir) } catch { }
	}
	Say '  done' 'Green'

	if ($RemoveSettings -and (Test-Dir $configDir)) {
		Remove-Tree $configDir
		Say ("  settings removed: $configDir") 'Green'
	} elseif (Test-Dir $configDir) {
		Say ("  your settings were kept: $configDir")
	}
	Say ''
	Say 'OXRMC AutoCal was removed.' 'Green'
	return 0
}

$exitCode = 1
try {
	$exitCode = Invoke-Uninstall
} catch {
	Write-Host ''
	Say ('UNINSTALL FAILED: ' + (Get-FailText $_)) 'Red'
	Write-Log ($_.ScriptStackTrace)
	$exitCode = 1
}
if ($Pause -and -not $Yes) { try { [void](Read-Host 'Press Enter to close this window') } catch { } }
else { Wait-IfDoubleClicked ([bool]$FromBatch) ([bool]$Yes) }
exit $exitCode
