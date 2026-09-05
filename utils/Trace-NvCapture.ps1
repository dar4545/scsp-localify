#requires -Version 5.1

<#
.SYNOPSIS
Snapshots capture evidence and optionally traces the first NvFBC invalidation.
.DESCRIPTION
Without -Attach, only writes an evidence bundle under the ignored build directory.
The optional CDB session uses one hardware execution breakpoint, then detaches.
No game/NVIDIA DLLs, settings, or return values are patched.
ExperimentalAllocation4K explicitly opts into a one-shot session-memory change.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$GameDirectory,
    [Parameter(Mandatory = $true)]
    [ValidateRange(1, 2147483647)]
    [int]$CaptureProcessId,
    [switch]$Attach,
    [switch]$FirstGrab,
    [switch]$DriverCapacity,
    [switch]$ExperimentalAllocation4K,
    [string]$CdbPath
)

$ErrorActionPreference = 'Stop'
if (([int]$FirstGrab.IsPresent + [int]$DriverCapacity.IsPresent + [int]$ExperimentalAllocation4K.IsPresent) -gt 1) {
    throw 'Select only one probe: FirstGrab, DriverCapacity, or ExperimentalAllocation4K.'
}
if (-not [Environment]::Is64BitProcess) { throw 'Run this script in 64-bit PowerShell.' }
$gamePath = (Resolve-Path -LiteralPath $GameDirectory).Path
if (-not (Test-Path -LiteralPath (Join-Path $gamePath 'imasscprism.exe') -PathType Leaf)) {
    throw 'GameDirectory must be the SONGforPRISM directory containing imasscprism.exe.'
}

# These private offsets were inspected in precisely these binaries. Fail closed after updates.
$nvfbcPath = Join-Path $env:WINDIR 'System32\NvFBC64.dll'
$nvfbcHash = 'A702F57279CC0A916D2FE1FBE6833FB5821C8FEDE22C6CBA6CDA4CE5978AD56F'
$capcoreHash = '1A23213C32E9E4514D4DAC6A34A6AFC47633990C0DF6DB544FB910B906787234'
if ((Get-FileHash -LiteralPath $nvfbcPath -Algorithm SHA256).Hash -ne $nvfbcHash) {
    throw 'Unsupported NvFBC64.dll. Re-inspect its assembly; do not reuse the old RVA.'
}
$captureProcess = Get-Process -Id $CaptureProcessId
if ($captureProcess.ProcessName -ne 'nvcontainer') { throw 'Target must be NVIDIA nvcontainer.exe, not the game.' }
$captureStart = $captureProcess.StartTime.ToUniversalTime()
$captureModules = @($captureProcess.Modules)
$capcore = @($captureModules | Where-Object { $_.ModuleName -ieq 'capcore64.dll' })
if ($capcore.Count -ne 1) { throw 'Selected process does not have capcore64.dll loaded. Check the CNTNR PID in CaptureCore.log.' }
if ((Get-FileHash -LiteralPath $capcore[0].FileName -Algorithm SHA256).Hash -ne $capcoreHash) {
    throw 'Unsupported capcore64.dll. Review the capture backend before tracing.'
}
foreach ($module in $captureModules | Where-Object { $_.ModuleName -ieq 'NvFBC64.dll' }) {
    if ($module.FileName -ine $nvfbcPath) { throw 'Unexpected loaded NvFBC64.dll path.' }
}
$driverPath = Join-Path $env:WINDIR 'System32\DriverStore\FileRepository\nvmdi.inf_amd64_97fbf7e42e9512b0\nvd3dumx.dll'
$driverHash = 'A33433386F7FA6A9450E494B70BA7359F53803DB48A2440AF58C524BF87D640A'
if ($DriverCapacity) {
    if ((Get-FileHash -LiteralPath $driverPath -Algorithm SHA256).Hash -ne $driverHash) {
        throw 'Unsupported nvd3dumx.dll. Re-inspect its capacity predicate before tracing.'
    }
    foreach ($module in $captureModules | Where-Object { $_.ModuleName -ieq 'nvd3dumx.dll' }) {
        if ($module.FileName -ine $driverPath) { throw 'Unexpected loaded nvd3dumx.dll path.' }
    }
}
if ($Attach) {
    if (-not $CdbPath -or -not (Test-Path -LiteralPath $CdbPath -PathType Leaf)) {
        throw 'Pass -CdbPath with the Microsoft x64 cdb.exe (or cdbX64.exe). Nothing was attached.'
    }
    $CdbPath = (Resolve-Path -LiteralPath $CdbPath).Path
    if ([IO.Path]::GetFileName($CdbPath) -notin @('cdb.exe', 'cdbX64.exe')) { throw 'Expected an x64 Microsoft CDB executable.' }
}

$repository = Split-Path -Parent $PSScriptRoot
$bundleName = (Get-Date).ToUniversalTime().ToString('yyyyMMddTHHmmssfffZ') + '-' + [Guid]::NewGuid().ToString('N').Substring(0, 8)
$bundle = Join-Path $repository ('build\nvidia-capture\' + $bundleName)
[void](New-Item -ItemType Directory -Path $bundle)
$captureLogDirectory = Join-Path $env:ProgramData 'NVIDIA Corporation\ShadowPlay'

function Save-LogSnapshot([string]$Phase) {
    $snapshot = Join-Path $bundle $Phase
    [void](New-Item -ItemType Directory -Path $snapshot)
    $sources = @(
        (Join-Path $captureLogDirectory 'CaptureCore.log'),
        (Join-Path $captureLogDirectory 'CaptureCore.old'),
        (Join-Path $gamePath 'ReShade.log'),
        (Join-Path $gamePath 'ReShade.log1'),
        (Join-Path $gamePath 'DisplayCommander.log'),
        (Join-Path $gamePath 'DisplayCommander.log.old'),
        (Join-Path $gamePath 'dlss5-feed.log')
    )
    $records = foreach ($source in $sources) {
        try {
            $item = Get-Item -LiteralPath $source
            $destination = Join-Path $snapshot $item.Name
            Copy-Item -LiteralPath $source -Destination $destination
            [pscustomobject]@{
                Source = $source
                SourceLastWriteUtc = $item.LastWriteTimeUtc.ToString('o')
                SnapshotUtc = [DateTime]::UtcNow.ToString('o')
                SHA256 = (Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash
                Error = $null
            }
        }
        catch { [pscustomobject]@{ Source = $source; Error = $_.Exception.Message } }
    }
    $records | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $snapshot 'manifest.json') -Encoding UTF8
}

$binaryPaths = @($nvfbcPath, $capcore[0].FileName, (Join-Path $gamePath 'dxgi.dll'), (Join-Path $gamePath 'version.dll'))
if ($DriverCapacity) { $binaryPaths += $driverPath }
$binaries = foreach ($path in $binaryPaths) {
    if (Test-Path -LiteralPath $path -PathType Leaf) {
        $item = Get-Item -LiteralPath $path
        [pscustomobject]@{ Path = $path; Version = $item.VersionInfo.FileVersion; SHA256 = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash }
    }
}
[ordered]@{
    CollectedUtc = [DateTime]::UtcNow.ToString('o')
    CaptureProcessId = $CaptureProcessId
    CaptureProcessStartUtc = $captureStart.ToString('o')
    Probe = $(if ($ExperimentalAllocation4K) { 'ExperimentalAllocation4K' } elseif ($DriverCapacity) { 'DriverCapacity' } elseif ($FirstGrab) { 'FirstGrab' } else { 'Invalidation' })
    GameDirectory = $gamePath
    Binaries = @($binaries)
    Modules = @($captureModules | Where-Object { $_.ModuleName -match '^(NvFBC64|capcore64|nvfp64)\.dll$' } | ForEach-Object {
        [pscustomobject]@{ Name = $_.ModuleName; Path = $_.FileName; Base = ('0x{0:X}' -f $_.BaseAddress.ToInt64()); Size = $_.ModuleMemorySize }
    })
} | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $bundle 'metadata.json') -Encoding UTF8
Save-LogSnapshot 'before'

# A module-load event arms the hardware breakpoint if NvFBC is currently unloaded.
# Relative script names avoid embedding user paths in debugger command strings.
$startScript = @'
.expr /s masm
sxe -c "$$><arm.txt;g" ld:%%MODULE%%.dll
.foreach (captureModule {lm 1mo m %%MODULE%%}) { $$><arm.txt }
.echo NVFBC_TRACE_WAITING: start one recording (cancel with Ctrl+C then .detach /h and q).
g
'@

$probeOffset = '0x2b010'
$probeModule = 'NvFBC64'
$instructionCheck = '(by(NvFBC64+0x2b010) != 0xc7) | (by(NvFBC64+0x2b011) != 5) | (dwo(NvFBC64+0x2b016) != 0xfffffffd)'
$incomingStatus = '@r14d'
$probeLabel = 'NVFBC_INVALIDATE'
$probeDetails = '.printf \"core=%p info=%p frame=%ux%u max=%ux%u flag14=%x internal24_before=%08x internal24_now=%08x plugin=%p\\n\", @rsi, @r12, dwo(@r12), dwo(@r12+4), dwo(@rsi+0x1c), dwo(@rsi+0x20), dwo(@r12+0x14), %%STATUS%%, dwo(@r12+0x24), poi(@rsi+0x648); dd @r12 L10'
if ($FirstGrab) {
    # Before CheckGrabInfo logs/clears status; RSI/R12 already hold core/info.
    $probeOffset = '0x2af6f'
    $instructionCheck = '(dwo(NvFBC64+0x2af6f) != 0x24748b45) | (by(NvFBC64+0x2af73) != 0x24)'
    $incomingStatus = 'dwo(@r12+0x24)'
    $probeLabel = 'NVFBC_FIRST_GRAB'
}
if ($DriverCapacity) {
    $probeModule = 'nvd3dumx'
    $probeOffset = '0x2ed5ad'
    $instructionCheck = '(wo(nvd3dumx+0x2ed5ad) != 0x3b44) | (by(nvd3dumx+0x2ed5af) != 0xc0)'
    $probeLabel = 'NVFBC_DRIVER_CAPACITY'
    $probeDetails = '.printf \"object=%p surface=%p packed=%08x capacity_bytes=%u required_bytes=%u insufficient=%u\\n\", @r9, poi(@r9+0x2a90), dwo(poi(@r9+0x2a90)+0x30), @r8d, @eax, (@r8d < @eax)'
}
if ($ExperimentalAllocation4K) {
    # Before either maximum is read for allocation. Never change reported capacity
    # on an existing allocation, skip a check, or modify another source state.
    $probeOffset = '0x29ae7'
    $instructionCheck = '(dwo(NvFBC64+0x29ae7) != 0x8b1c4b8b) | (wo(NvFBC64+0x29aeb) != 0x2043)'
    $probeLabel = 'NVFBC_EXPERIMENTAL_ALLOCATION_4K'
    $probeDetails = '.printf \"core=%p allocation_max_before=%ux%u\\n\", @rbx, dwo(@rbx+0x1c), dwo(@rbx+0x20); .if ((dwo(@rbx+0x1c) != 0n2560) | (dwo(@rbx+0x20) != 0n1440)) { .echo NVFBC_OVERRIDE_REFUSED: unexpected original dimensions; .detach /h; q }; ed @rbx+0x1c 0n3840 0n2160; .if ((dwo(@rbx+0x1c) != 0n3840) | (dwo(@rbx+0x20) != 0n2160)) { ed @rbx+0x1c 0n2560 0n1440; .echo NVFBC_OVERRIDE_FAILED: restoration attempted; .detach /h; q }; .printf \"allocation_max_after=%ux%u expected_allocation_bytes=33423360\\n\", dwo(@rbx+0x1c), dwo(@rbx+0x20)'
}
$armScript = @'
.if (%%CHECK%%) { .echo NVFBC_TRACE_ABORT: instruction fingerprint mismatch; .detach /h; q }
sxe -c "bc 0;g" ud:%%MODULE%%
ba0 e 1 /1 %%MODULE%%+%%OFFSET%% ".echo %%LABEL%%; .time; %%DETAILS%%; kb 6; lmv m %%MODULE%%; .echo NVFBC_TRACE_COMPLETE; .detach /h; q"
.echo NVFBC_TRACE_ARMED
bl
'@
$startScript.Replace('%%MODULE%%', $probeModule) | Set-Content -LiteralPath (Join-Path $bundle 'start.txt') -Encoding ASCII
$armScript.Replace('%%CHECK%%', $instructionCheck).Replace('%%OFFSET%%', $probeOffset).Replace('%%LABEL%%', $probeLabel).Replace('%%DETAILS%%', $probeDetails).Replace('%%STATUS%%', $incomingStatus).Replace('%%MODULE%%', $probeModule) |
    Set-Content -LiteralPath (Join-Path $bundle 'arm.txt') -Encoding ASCII

Write-Host "Evidence bundle: $bundle"
if (-not $Attach) {
    Write-Host 'Prepared only. No debugger was attached and no application was changed.'
    return
}
# Revalidate immediately before attach; never resolve a new PID automatically.
$currentProcess = Get-Process -Id $CaptureProcessId
if ($currentProcess.StartTime.ToUniversalTime() -ne $captureStart) { throw 'Capture process restarted; rerun with its current PID.' }
if ((Get-FileHash -LiteralPath $nvfbcPath -Algorithm SHA256).Hash -ne $nvfbcHash) { throw 'NvFBC changed during preparation.' }
if ($DriverCapacity -and (Get-FileHash -LiteralPath $driverPath -Algorithm SHA256).Hash -ne $driverHash) { throw 'NVIDIA driver changed during preparation.' }
Write-Warning "Debugger attach briefly pauses NVIDIA capture. Probe $probeLabel logs once and detaches. To cancel: Ctrl+C, then .detach /h followed by q at the CDB prompt. Do not force-kill CDB."
if ($ExperimentalAllocation4K) {
    Write-Warning 'EXPERIMENT: changes two session-memory DWORDs from 2560x1440 to 3840x2160 before allocation. Not a permanent fix; recording may still fail. Use only with explicit approval and recording stopped.'
}
Push-Location -LiteralPath $bundle
try {
    # Explicit handled detach consumes our hardware exception; no return-value patch.
    & $CdbPath -p $CaptureProcessId -pd -G -sins -y . -noshell -nosqm -logo trace.log -cf start.txt
    $debuggerExit = $LASTEXITCODE
}
finally {
    Pop-Location
    Save-LogSnapshot 'after'
}
if ($debuggerExit -ne 0) { throw "CDB exited with code $debuggerExit. Inspect $bundle\trace.log." }
$tracePath = Join-Path $bundle 'trace.log'
if (-not (Test-Path -LiteralPath $tracePath) -or -not (Select-String -LiteralPath $tracePath -Pattern '^NVFBC_TRACE_COMPLETE\s*$' -Quiet)) {
    Write-Warning 'No completed trace. This is not evidence of a successful capture.'
}
Write-Host "Evidence bundle: $bundle"
