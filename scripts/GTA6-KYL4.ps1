param(
    [string]$SourceDirectory = 'D:\GTA VI',
    [string]$OutputFile,
    [string]$PackerPath = (Join-Path $PSScriptRoot '..\build\Release\KYL4-Packer.exe'),
    [ValidateRange(3, 12)]
    [int]$Level = 12,
    [ValidateRange(1, 16)]
    [int]$Threads = 16,
    [ValidateRange(1, 280)]
    [int]$MaxSizeGb = 280,
    [bool]$Verify = $true,
    [switch]$Full,
    [ValidateRange(1, 500)]
    [int]$SampleFileCount = 100,
    [ValidateRange(1, 20)]
    [int]$SampleMaxGb = 2
)

$ErrorActionPreference = 'Stop'

if (-not (Test-Path -LiteralPath $SourceDirectory -PathType Container)) {
    throw "Source directory not found: $SourceDirectory"
}
if (-not (Test-Path -LiteralPath $PackerPath -PathType Leaf)) {
    throw "KYL4-Packer.exe not found. Build the Release configuration first: $PackerPath"
}
$packSourceDirectory = $SourceDirectory
$temporarySampleDirectory = $null
if (-not $OutputFile) {
    if ($Full) {
        $OutputFile = 'G:\GTA VI.zar'
    }
    else {
        $OutputFile = 'G:\GTA VI.sample.zar'
    }
}
if (Test-Path -LiteralPath $OutputFile) {
    throw "Output already exists; choose another path so it is not overwritten: $OutputFile"
}

$outputParent = Split-Path -Parent $OutputFile
if ([string]::IsNullOrWhiteSpace($outputParent)) {
    $outputParent = (Get-Location).Path
}
if (-not (Test-Path -LiteralPath $outputParent -PathType Container)) {
    throw "Output directory does not exist: $outputParent"
}

$driveName = ([System.IO.Path]::GetPathRoot((Resolve-Path -LiteralPath $outputParent).Path)).TrimEnd('\').TrimEnd(':')
$drive = Get-PSDrive -Name $driveName -ErrorAction Stop
$requiredGiB = if ($Full) { $MaxSizeGb } else { $SampleMaxGb }
$requiredBytes = [uint64]$requiredGiB * 1000000000
if ([uint64]$drive.Free -lt $requiredBytes) {
	throw "Insufficient free space on $driveName`: requires at least $requiredGiB GB for this run."
}

$timestamp = Get-Date -Format 'yyyyMMdd-HHmmss-fff'
$logFile = "$OutputFile.$timestamp.log"
$arguments = @()
try {
    if (-not $Full) {
        $temporarySampleDirectory = Join-Path ([System.IO.Path]::GetTempPath()) ('KYL4-Sample-' + [guid]::NewGuid().ToString('N'))
        $sampleLimitBytes = [uint64]$SampleMaxGb * 1000000000
        $tempDriveName = ([System.IO.Path]::GetPathRoot([System.IO.Path]::GetTempPath())).TrimEnd('\').TrimEnd(':')
        $tempDrive = Get-PSDrive -Name $tempDriveName -ErrorAction Stop
        if ([uint64]$tempDrive.Free -lt $sampleLimitBytes) {
            throw "Insufficient free space on the temporary drive for the $SampleMaxGb GB sample staging area."
        }
        New-Item -ItemType Directory -Path $temporarySampleDirectory | Out-Null
        $allFiles = @(Get-ChildItem -LiteralPath $SourceDirectory -File -Recurse -Force | Sort-Object FullName)
        if ($allFiles.Count -eq 0) {
            throw "No files found under $SourceDirectory"
        }
        $selectedFiles = [System.Collections.Generic.List[System.IO.FileInfo]]::new()
        $selectedBytes = [uint64]0
        $sampleCount = [Math]::Min($SampleFileCount, $allFiles.Count)
        for ($index = 0; $index -lt $sampleCount; $index++) {
            $sourceIndex = [int][Math]::Floor((($index + 0.5) * $allFiles.Count) / $sampleCount)
            $candidate = $allFiles[$sourceIndex]
            if ([uint64]$candidate.Length -gt ($sampleLimitBytes - $selectedBytes)) {
                continue
            }
            $selectedFiles.Add($candidate)
            $selectedBytes += [uint64]$candidate.Length
        }
        if ($selectedFiles.Count -eq 0) {
            throw 'The sample size limit excluded every selected file.'
        }
        $sourceRoot = (Resolve-Path -LiteralPath $SourceDirectory).Path.TrimEnd('\') + '\'
        foreach ($sourceFile in $selectedFiles) {
            $relativePath = $sourceFile.FullName.Substring($sourceRoot.Length)
            $samplePath = Join-Path $temporarySampleDirectory $relativePath
            $sampleParent = Split-Path -Parent $samplePath
            New-Item -ItemType Directory -Path $sampleParent -Force | Out-Null
            [System.IO.File]::Copy($sourceFile.FullName, $samplePath)
        }
        $packSourceDirectory = $temporarySampleDirectory
		"Sample contains $($selectedFiles.Count) files, $([math]::Round($selectedBytes / 1e9, 2)) GB." | Tee-Object -FilePath $logFile -Append
    }

    $arguments = @(
    $packSourceDirectory,
    $OutputFile,
    '--level', $Level,
    '--threads', $Threads,
    '--max-size-gb', $(if ($Full) { $MaxSizeGb } else { $SampleMaxGb })
)
if ($Verify) { $arguments += '--verify' } else { $arguments += '--no-verify' }

"Started: $(Get-Date -Format o)" | Tee-Object -FilePath $logFile -Append
"Source: $SourceDirectory" | Tee-Object -FilePath $logFile -Append
"Output: $OutputFile" | Tee-Object -FilePath $logFile -Append
"Level: $Level; workers: $Threads; output ceiling: $(if ($Full) { $MaxSizeGb } else { $SampleMaxGb }) GB; verify: $Verify" | Tee-Object -FilePath $logFile -Append

    & $PackerPath @arguments 2>&1 | Tee-Object -FilePath $logFile -Append
    $packerExitCode = $LASTEXITCODE
    if ($packerExitCode -ne 0) {
        throw "KYL4-Packer failed with exit code $packerExitCode. Log: $logFile"
    }

    $archiveInfo = Get-Item -LiteralPath $OutputFile
    "Completed: $(Get-Date -Format o)" | Tee-Object -FilePath $logFile -Append
    "Archive size: $([math]::Round($archiveInfo.Length / 1e9, 2)) GB" | Tee-Object -FilePath $logFile -Append
    if (-not $Full -and $selectedBytes -gt 0) {
        $totalSourceBytes = [double](($allFiles | Measure-Object -Property Length -Sum).Sum)
        $projectedBytes = [double]$archiveInfo.Length * ($totalSourceBytes / [double]$selectedBytes)
        "Rough full-size projection: $([math]::Round($projectedBytes / 1e9, 2)) GB (sample-based estimate only)." | Tee-Object -FilePath $logFile -Append
        if ($projectedBytes -gt ([double]$MaxSizeGb * 1000000000)) {
            "Projection exceeds the configured full-run ceiling of $MaxSizeGb GB." | Tee-Object -FilePath $logFile -Append
        }
    }
    "Log: $logFile"
}
finally {
    if ($temporarySampleDirectory -and (Test-Path -LiteralPath $temporarySampleDirectory)) {
        Remove-Item -LiteralPath $temporarySampleDirectory -Recurse -Force
    }
}
