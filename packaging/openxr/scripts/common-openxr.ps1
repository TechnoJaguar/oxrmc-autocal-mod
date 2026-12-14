# Helpers of the OXRMC AutoCal (OpenXR layer) installer and uninstaller. Dot-sourced after common.ps1.
# Windows PowerShell 5.1, no modules, ASCII output.

$script:XrProductName     = 'OXRMC AutoCal'
$script:XrLayerName       = 'XR_APILAYER_NOVENDOR_oxrmc_autocal'
$script:XrMarkerFileName  = 'oxrmc-autocal.json'
$script:XrStartMenuFolder = 'OXRMC AutoCal'
$script:XrImplicitKey     = 'HKLM:\SOFTWARE\Khronos\OpenXR\1\ApiLayers\Implicit'
# Other layers that do the same job (file name of their manifest). Two at once compensate twice.
$script:XrOtherLayerPattern = '(?i)XR_APILAYER_NOVENDOR_motion_compensation[^\\]*\.json$'

# One entry per value of the key: Name = path of a layer manifest, Enabled = (data is 0).
function Get-XrLayerValues([string]$registry) {
	$result = @()
	if (-not (Test-Path -LiteralPath $registry)) { return $result }
	$key = Get-Item -LiteralPath $registry
	foreach ($name in $key.GetValueNames()) {
		if (-not $name) { continue }
		$data = $key.GetValue($name)
		$result += New-Object PSObject -Property @{ Name = $name; Enabled = ([string]$data -eq '0') }
	}
	return $result
}

function Get-XrOtherLayers([string]$registry) {
	return @(Get-XrLayerValues $registry | Where-Object { $_.Name -match $script:XrOtherLayerPattern })
}

function Get-XrOwnLayers([string]$registry) {
	$own = '(?i)' + [regex]::Escape($script:XrLayerName) + '\.json$'
	return @(Get-XrLayerValues $registry | Where-Object { $_.Name -match $own })
}

function Test-XrNeedsElevation([string]$registry, [string]$installDir) {
	if ($registry -match '^(?i)(HKLM:|HKEY_LOCAL_MACHINE|Registry::HKEY_LOCAL_MACHINE)') { return $true }
	return -not (Test-XrDirWritable $installDir)
}

# True if files can be created in $dir, or in the nearest existing folder above it.
function Test-XrDirWritable([string]$dir) {
	$probe = $dir
	while ($probe -and -not (Test-Dir $probe)) { $probe = Split-Path -Parent $probe }
	if (-not $probe) { return $false }
	$file = Join-Path $probe ('.oxrmc-write-test-' + [Guid]::NewGuid().ToString('N'))
	try {
		[System.IO.File]::WriteAllText($file, 'x')
		[System.IO.File]::Delete($file)
		return $true
	} catch {
		return $false
	}
}

# A program that is running (or a DLL loaded into a game) cannot be opened for writing.
function Test-XrFileInUse([string]$path) {
	if (-not (Test-File $path)) { return $false }
	try {
		$stream = [System.IO.File]::Open($path, [System.IO.FileMode]::Open, [System.IO.FileAccess]::ReadWrite, [System.IO.FileShare]::None)
		$stream.Close()
		return $false
	} catch [System.UnauthorizedAccessException] {
		return $false # no rights is not "in use"; copying reports that
	} catch {
		return $true
	}
}

# Starts the same script again as administrator (Windows asks) and returns its exit code.
function Restart-XrElevated([string]$scriptPath, $boundParameters) {
	$arguments = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ('"' + $scriptPath + '"'))
	# The elevated copy runs in a window of its own: keep it open until the user has read the result.
	$boundParameters = @{} + $boundParameters
	$boundParameters.Remove('FromBatch')
	$boundParameters['Pause'] = [System.Management.Automation.SwitchParameter]$true
	foreach ($key in $boundParameters.Keys) {
		$value = $boundParameters[$key]
		if ($value -is [System.Management.Automation.SwitchParameter]) {
			if ($value.IsPresent) { $arguments += ('-' + $key) }
		} else {
			$arguments += ('-' + $key)
			$arguments += ('"' + ([string]$value).TrimEnd('\') + '"')
		}
	}
	try {
		$process = Start-Process -FilePath 'powershell.exe' -ArgumentList $arguments -Verb RunAs -Wait -PassThru
	} catch {
		Fail 'Administrator rights were not given, so nothing was changed.'
	}
	return $process.ExitCode
}

# Returns the link path (for the install record).
function New-XrShortcut([string]$linkPath, [string]$target, [string]$arguments, [string]$workingDir, [string]$icon, [string]$description) {
	New-Dir (Split-Path -Parent $linkPath)
	$shell = New-Object -ComObject WScript.Shell
	$link = $shell.CreateShortcut($linkPath)
	$link.TargetPath = $target
	if ($arguments) { $link.Arguments = $arguments }
	$link.WorkingDirectory = $workingDir
	if ($icon) { $link.IconLocation = $icon }
	if ($description) { $link.Description = $description }
	$link.Save()
	[void][System.Runtime.InteropServices.Marshal]::ReleaseComObject($shell)
	return $linkPath
}
