[CmdletBinding()]
param(
    [ValidateSet('Plan', 'Install', 'Update', 'Configure', 'Status', 'Recover', 'Rollback', 'Uninstall', 'Confirm')]
    [string]$Action = 'Plan',
    [string]$UserLibraryPath,
    [string]$ReleaseDirectory,
    [string]$ExpectedManifestSHA256,
    [string]$DoctorReport,
    [switch]$Native,
    [string]$Package,
    [string]$ExpectedPackageSHA256,
    [string]$InstallRoot,
    [string]$WorkspaceDirectory,
    [string]$ClientConfigPath,
    [string]$LiveHost,
    [ValidateRange(0, 65535)][int]$LivePort = 0,
    [switch]$RemoveWorkspace
)

# Release mode (Windows PowerShell 5.1) installs the Remote Script of a Docker
# release into Live's User Library. -Native (PowerShell 7) installs the native
# server package per user, optionally with its paired Remote Script.
# No process is stopped and no access setting is changed.
# Dot sourcing exposes the same filesystem operations to isolated Windows tests.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

function Get-SunnyOwner {
    return [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
}

# Windows can keep listing a terminated process until its teardown completes:
# under CPU stress Get-Process returned the exact exited process, start time
# included. Only the recorded PID with the recorded start time that has not
# exited is running. An unreadable identity or exit state throws (fails closed).
function Test-SunnyProcessRunning([int]$Id, [string]$Started) {
    if ($Id -le 0 -or $Started -cnotmatch '^[0-9]{1,19}$') { throw 'The recorded process identity is unproved.' }
    $process = Get-Process -Id $Id -ErrorAction SilentlyContinue
    if ($null -eq $process) { return $false }
    try {
        if ($process.HasExited) { return $false }
        return $process.StartTime.ToUniversalTime().Ticks.ToString() -ceq $Started
    } finally { $process.Dispose() }
}

function Assert-SunnyLiveClosed {
    if (@(Get-Process | Where-Object { $_.ProcessName -like 'Ableton Live*' }).Count) {
        throw 'Save your Sets and quit Live before changing Sunny. Live will not be stopped automatically.'
    }
}

function ConvertTo-SunnyMap($Value) {
    if ($null -eq $Value) { return $null }
    if ($Value -is [System.Management.Automation.PSCustomObject]) {
        $result = [ordered]@{}
        foreach ($property in $Value.PSObject.Properties) {
            $result[$property.Name] = ConvertTo-SunnyMap $property.Value
        }
        return $result
    }
    if ($Value -is [System.Collections.IDictionary]) { return $Value }
    if ($Value -is [Array]) {
        $result = @($Value | ForEach-Object { ConvertTo-SunnyMap $_ })
        return ,$result
    }
    return $Value
}

function Read-SunnyJson([string]$Path) {
    return ConvertTo-SunnyMap (Get-Content -LiteralPath $Path -Raw | ConvertFrom-Json)
}

function Write-SunnyState([string]$Path, $State) {
    $temporary = $Path + '.writing'
    if (Test-Path -LiteralPath $temporary) {
        Assert-SunnyPhysicalPath $temporary
        Remove-Item -LiteralPath $temporary
    }
    $bytes = [Text.UTF8Encoding]::new($false).GetBytes(($State | ConvertTo-Json -Depth 30))
    $stream = [IO.File]::Open($temporary, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
    try { $stream.Write($bytes, 0, $bytes.Length); $stream.Flush($true) }
    finally { $stream.Dispose() }
    if (Test-Path -LiteralPath $Path) { [IO.File]::Replace($temporary, $Path, [NullString]::Value) }
    else { [IO.File]::Move($temporary, $Path) }
}

function Test-SunnyCloudPath([string]$Path) {
    if (-not ('SunnyReparseInfo' -as [type])) {
        Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
public static class SunnyReparseInfo {
    [StructLayout(LayoutKind.Sequential)] struct TagInfo { public uint attributes, tag; }
    [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
    static extern SafeFileHandle CreateFile(string path, uint access, uint share, IntPtr security, uint creation, uint flags, IntPtr template);
    [DllImport("kernel32.dll", SetLastError=true)]
    static extern bool GetFileInformationByHandleEx(SafeFileHandle handle, int kind, out TagInfo info, uint size);
    public static bool IsCloudTag(uint tag) {
        // Only Microsoft's CLOUD through CLOUD_F family; no name-surrogate tags.
        return (tag & ~0x0000F000u) == 0x9000001Au;
    }
    public static bool IsCloudPath(string path) {
        // OPEN_REPARSE_POINT | BACKUP_SEMANTICS: inspect the entry itself, including directories.
        using (var handle = CreateFile(path, 0, 7, IntPtr.Zero, 3, 0x02200000, IntPtr.Zero)) {
            if (handle.IsInvalid) throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
            TagInfo info;
            if (!GetFileInformationByHandleEx(handle, 9, out info, 8))
                throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
            return (info.attributes & 0x400) != 0 && IsCloudTag(info.tag);
        }
    }
}
'@
    }
    return [SunnyReparseInfo]::IsCloudPath($Path)
}

function Assert-SunnyPhysicalPath([string]$Path) {
    $full = [IO.Path]::GetFullPath($Path)
    if ($full.StartsWith('\\')) { throw 'The managed installer supports a local Windows volume, not a network share.' }
    $cursor = $full
    while ($cursor) {
        if (Test-Path -LiteralPath $cursor) {
            $item = Get-Item -LiteralPath $cursor -Force
            if (($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -and
                -not (Test-SunnyCloudPath $cursor)) {
                throw ('Use a physical path; linked files or directories are unsupported: ' + $cursor)
            }
        }
        $parent = [IO.Path]::GetDirectoryName($cursor.TrimEnd('\'))
        if ($parent -eq $cursor) { break }
        $cursor = $parent
    }
    return $full.TrimEnd('\')
}

function Get-SunnyPaths([string]$Library) {
    if (-not $Library -or -not (Test-Path -LiteralPath $Library -PathType Container)) {
        throw 'Supply the existing User Library folder shown in Live Settings > Library.'
    }
    $libraryPath = Assert-SunnyPhysicalPath $Library
    if ([IO.DriveInfo]::new([IO.Path]::GetPathRoot($libraryPath)).DriveFormat -cne 'NTFS') {
        throw 'The managed installer currently supports a local NTFS User Library.'
    }
    $scripts = Join-Path $libraryPath 'Remote Scripts'
    $managed = Join-Path $scripts '.sunny-managed'
    $null = Assert-SunnyPhysicalPath $scripts
    $null = Assert-SunnyPhysicalPath $managed
    return [ordered]@{
        library = $libraryPath; scripts = $scripts; managed = $managed
        active = (Join-Path $scripts 'Sunny'); state = (Join-Path $managed 'state.json')
        stage = (Join-Path $managed 'stage'); previous = (Join-Path $managed 'previous')
        before_active = (Join-Path $managed 'before-active')
        before_previous = (Join-Path $managed 'before-previous')
        cleanup_old = (Join-Path $managed 'cleanup-old')
        lock = (Join-Path $managed 'operation.lock')
    }
}

function Assert-SunnyFileMap($Files) {
    if ($Files -isnot [System.Collections.IDictionary] -or $Files.Count -lt 3) {
        throw 'Missing bridge file checksums.'
    }
    $seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($name in $Files.Keys) {
        $entry = $Files[$name]
        if ($name -cnotmatch '^[A-Za-z0-9_]+\.(py|json|sha256)$' -or -not $seen.Add($name) -or
            $entry.sha256 -cnotmatch '^[0-9a-f]{64}$' -or
            $entry.bytes -isnot [ValueType] -or $entry.bytes -lt 0 -or $entry.bytes -gt 16777216) {
            throw 'Invalid or colliding native bridge file entry.'
        }
    }
    foreach ($required in @('__init__.py', 'bridge_contract.json', 'source.sha256')) {
        if (-not $Files.Contains($required)) { throw ('Missing bridge file: ' + $required) }
    }
}

function Assert-SunnyTree([string]$Root, $Files, [switch]$Partial) {
    $null = Assert-SunnyPhysicalPath $Root
    if (-not (Test-Path -LiteralPath $Root -PathType Container)) { throw ('Missing managed bridge folder: ' + $Root) }
    Assert-SunnyFileMap $Files
    $observed = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    foreach ($item in Get-ChildItem -LiteralPath $Root -Recurse -Force) {
        if (($item.Attributes -band [IO.FileAttributes]::ReparsePoint) -and
            -not (Test-SunnyCloudPath $item.FullName)) { throw 'A managed tree contains a linked entry.' }
        $relative = $item.FullName.Substring($Root.Length + 1).Replace('\', '/')
        if ($item.PSIsContainer) {
            if ($relative -cne '__pycache__') { throw ('Unmanaged directory in Sunny: ' + $relative) }
            continue
        }
        # Only native Python's generated cache is outside the immutable map.
        if ($relative -cmatch '^__pycache__/[A-Za-z0-9_.-]+\.pyc$') { continue }
        if (-not $Files.Contains($relative)) { throw ('Unmanaged file in Sunny; preserve it before proceeding: ' + $relative) }
        $entry = $Files[$relative]
        # A journal-owned staging file may be incomplete after a failed copy.
        # Recovery may remove its recorded name; activation always requires the
        # complete checksum. Unknown names and links are refused in both cases.
        if (-not $Partial -and ($item.Length -ne $entry.bytes -or
            (Get-FileHash -LiteralPath $item.FullName -Algorithm SHA256).Hash.ToLowerInvariant() -cne $entry.sha256)) {
            throw ('Managed file changed; preserve your edits before proceeding: ' + $relative)
        }
        $null = $observed.Add($relative)
    }
    if (-not $Partial -and $observed.Count -ne $Files.Count) { throw 'The managed bridge is incomplete.' }
}

function Read-SunnyRelease([string]$Root, [string]$ExpectedHash) {
    if ($ExpectedHash -cnotmatch '^[0-9a-f]{64}$') { throw 'Supply the trusted release.json SHA256 from release verification.' }
    $rootPath = Assert-SunnyPhysicalPath $Root
    $manifestPath = Join-Path $rootPath 'release.json'
    if ((Get-FileHash -LiteralPath $manifestPath -Algorithm SHA256).Hash.ToLowerInvariant() -cne $ExpectedHash) {
        throw 'Release manifest checksum mismatch. No installation change was made.'
    }
    $manifest = Read-SunnyJson $manifestPath
    if ($manifest.release_manifest_schema_version -ne 1 -or $manifest.product.name -cne 'Sunny' -or
        $manifest.source.revision -cnotmatch '^[0-9a-f]{40}$' -or
        $manifest.image.platform -cne 'linux/amd64' -or
        $manifest.image.local_immutable_id -cnotmatch '^sha256:[0-9a-f]{64}$' -or
        $manifest.bridge.source_sha256 -cnotmatch '^[0-9a-f]{64}$') { throw 'Unsupported or incomplete Sunny release manifest.' }
    Assert-SunnyFileMap $manifest.bridge.files
    $topFiles = @{}
    foreach ($entry in $manifest.files) {
        if ($entry.path -cnotmatch '^[A-Za-z0-9_.-]+(/[A-Za-z0-9_.-]+)*$' -or
            @($entry.path.Split('/') | Where-Object { $_ -in @('.', '..') }).Count -or
            $topFiles.ContainsKey($entry.path) -or $entry.sha256 -cnotmatch '^[0-9a-f]{64}$') {
            throw 'Unsafe or colliding release payload entry.'
        }
        $topFiles[$entry.path] = $entry
        $path = Join-Path $rootPath $entry.path.Replace('/', '\')
        $null = Assert-SunnyPhysicalPath $path
        $item = Get-Item -LiteralPath $path
        if ($item.PSIsContainer -or $item.Length -ne $entry.bytes -or
            (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant() -cne $entry.sha256) {
            throw ('Release payload checksum mismatch: ' + $entry.path)
        }
    }
    foreach ($name in $manifest.bridge.files.Keys) {
        $key = 'native/Sunny/' + $name
        if (-not $topFiles.ContainsKey($key) -or
            $topFiles[$key].sha256 -cne $manifest.bridge.files[$name].sha256 -or
            $topFiles[$key].bytes -ne $manifest.bridge.files[$name].bytes) { throw 'Bridge and release checksums disagree.' }
    }
    $bridgeRoot = Join-Path $rootPath 'native\Sunny'
    Assert-SunnyTree $bridgeRoot $manifest.bridge.files
    $contract = Read-SunnyJson (Join-Path $bridgeRoot 'bridge_contract.json')
    if ($contract.bridge_protocol_version -ne $manifest.bridge.contract.bridge_protocol_version -or
        $contract.target_snapshot_schema_version -ne $manifest.bridge.contract.target_snapshot_schema_version -or
        (Get-Content -LiteralPath (Join-Path $bridgeRoot 'source.sha256') -Raw).Trim() -cne $manifest.bridge.source_sha256) {
        throw 'Native bridge identity disagrees with the release manifest.'
    }
    return [ordered]@{
        source = $bridgeRoot
        metadata = [ordered]@{
            manifest_sha256 = $ExpectedHash; source_revision = $manifest.source.revision
            image_id = $manifest.image.local_immutable_id; bridge_source_sha256 = $manifest.bridge.source_sha256
            contract = $manifest.bridge.contract; files = $manifest.bridge.files
        }
    }
}

function New-SunnyState($Paths) {
    return [ordered]@{
        state_schema_version = 1; owner_sid = (Get-SunnyOwner); user_library = $Paths.library
        active = $null; previous = $null; pending = $null; native_health = 'unobserved'
        active_since = 0; health_evidence = $null
    }
}

function Read-SunnyState($Paths, [switch]$AllowInitialize) {
    if (-not (Test-Path -LiteralPath $Paths.state)) {
        if (Test-Path -LiteralPath $Paths.managed) {
            $unknown = @(Get-ChildItem -LiteralPath $Paths.managed -Force | Where-Object { $_.Name -notin @('operation.lock', 'state.json.writing') })
            if (-not $AllowInitialize -or $unknown.Count) { throw 'The management folder exists without an ownership record; preserve it before proceeding.' }
            $writing = $Paths.state + '.writing'
            if (Test-Path -LiteralPath $writing) {
                $null = Assert-SunnyPhysicalPath $writing
                try { $initial = Read-SunnyJson $writing } catch { throw 'Incomplete initial ownership record was preserved; move the management folder aside before a fresh installation.' }
                if ($initial.state_schema_version -ne 1 -or $initial.owner_sid -cne (Get-SunnyOwner) -or
                    $initial.user_library -ine $Paths.library -or $null -ne $initial.active -or
                    $null -ne $initial.previous -or $null -ne $initial.pending) {
                    throw 'Unregistered initial management content was preserved.'
                }
            }
        }
        return New-SunnyState $Paths
    }
    $null = Assert-SunnyPhysicalPath $Paths.state
    $state = Read-SunnyJson $Paths.state
    if ($state.state_schema_version -ne 1 -or $state.owner_sid -cne (Get-SunnyOwner) -or
        $state.user_library -ine $Paths.library) { throw 'Managed state belongs to another user, library, or unsupported schema.' }
    foreach ($metadata in @($state.active, $state.previous)) {
        if ($null -ne $metadata) { Assert-SunnyFileMap $metadata.files }
    }
    if ($null -ne $state.pending) {
        if ($state.pending.phase -cnotin @('prepared', 'committed')) { throw 'Unsupported pending transaction phase.' }
        foreach ($metadata in @($state.pending.before_active, $state.pending.before_previous, $state.pending.after_active)) {
            if ($null -ne $metadata) { Assert-SunnyFileMap $metadata.files }
        }
    }
    return $state
}

function Assert-SunnyOwnedLocation([string]$Path, $Metadata) {
    if ($null -eq $Metadata) {
        if (Test-Path -LiteralPath $Path) { throw ('Unregistered Sunny content will be preserved; move it aside manually: ' + $Path) }
    } else { Assert-SunnyTree $Path $Metadata.files }
}

function Move-SunnyDirectory([string]$From, [string]$To) {
    if (Test-Path -LiteralPath $To) { throw ('Transaction destination already exists: ' + $To) }
    [IO.Directory]::Move($From, $To)
}

function Remove-SunnyEmptyFolder([string]$Path) {
    # OneDrive marks the folders that it syncs read-only, and Windows then refuses to remove them.
    [IO.File]::SetAttributes($Path, ([IO.File]::GetAttributes($Path) -band -bnot [IO.FileAttributes]::ReadOnly))
    [IO.Directory]::Delete($Path)
}

function Remove-SunnyTree([string]$Path, $Metadata, [switch]$Partial) {
    if (Test-Path -LiteralPath $Path) {
        Assert-SunnyTree $Path $Metadata.files -Partial:$Partial
        Remove-Item -LiteralPath $Path -Recurse -Force
    }
}

function Recover-SunnyTransaction($Paths, $State) {
    $pending = $State.pending
    if ($null -eq $pending) { return $State }
    Assert-SunnyLiveClosed
    if ($pending.phase -ceq 'prepared') {
        # Before the atomic state commit, recovery always restores the prior release.
        if ($null -ne $pending.after_active -and (Test-Path -LiteralPath $Paths.active) -and
            ($null -eq $pending.before_active -or (Test-Path -LiteralPath $Paths.before_active))) {
            $isNew = $false
            try { Assert-SunnyTree $Paths.active $pending.after_active.files; $isNew = $true } catch { }
            # Retire the fully validated incoming tree atomically. Its existing
            # journal then permits resumable partial cleanup in the private stage.
            if ($isNew) { Move-SunnyDirectory $Paths.active $Paths.stage }
        }
        foreach ($pair in @(
            @($Paths.before_active, $Paths.active, $pending.before_active),
            @($Paths.before_previous, $Paths.previous, $pending.before_previous)
        )) {
            if (Test-Path -LiteralPath $pair[0]) {
                Assert-SunnyOwnedLocation $pair[0] $pair[2]
                if (Test-Path -LiteralPath $pair[1]) { throw 'Recovery found conflicting content; both copies were retained.' }
                Move-SunnyDirectory $pair[0] $pair[1]
            }
            Assert-SunnyOwnedLocation $pair[1] $pair[2]
        }
        if ($null -ne $pending.after_active) { Remove-SunnyTree $Paths.stage $pending.after_active -Partial }
        $State.active = $pending.before_active
        $State.previous = $pending.before_previous
        $State.native_health = $pending.before_health
        $State.active_since = $pending.before_active_since
        $State.health_evidence = $pending.before_health_evidence
    } else {
        # After commit, finish the reversible promotion and retire only the recorded older backup.
        Assert-SunnyOwnedLocation $Paths.active $State.active
        if (Test-Path -LiteralPath $Paths.before_active) {
            Assert-SunnyOwnedLocation $Paths.before_active $pending.before_active
            Move-SunnyDirectory $Paths.before_active $Paths.previous
        }
        if ($null -eq $pending.before_active -and $null -ne $pending.before_previous -and
            (Test-Path -LiteralPath $Paths.before_previous)) {
            Assert-SunnyOwnedLocation $Paths.before_previous $pending.before_previous
            Move-SunnyDirectory $Paths.before_previous $Paths.previous
        }
        Assert-SunnyOwnedLocation $Paths.previous $State.previous
        if ($null -ne $pending.before_previous) {
            if (Test-Path -LiteralPath $Paths.before_previous) {
                Assert-SunnyTree $Paths.before_previous $pending.before_previous.files
                Move-SunnyDirectory $Paths.before_previous $Paths.cleanup_old
            }
            Remove-SunnyTree $Paths.cleanup_old $pending.before_previous -Partial
        }
    }
    $State.pending = $null
    Write-SunnyState $Paths.state $State
    return $State
}

function Set-SunnyRelease($Paths, $State, $Release, [switch]$AllowUnconfirmed) {
    Assert-SunnyLiveClosed
    Assert-SunnyOwnedLocation $Paths.active $State.active
    Assert-SunnyOwnedLocation $Paths.previous $State.previous
    foreach ($path in @($Paths.before_active, $Paths.before_previous, $Paths.cleanup_old)) {
        if (Test-Path -LiteralPath $path) { throw 'An unrecorded transaction backup exists; preserve it before proceeding.' }
    }
    $incoming = if ($null -eq $Release) { $null } else { $Release.metadata }
    if (Test-Path -LiteralPath $Paths.stage) {
        throw 'An unrecorded staging folder exists; preserve it before proceeding.'
    }
    if ($null -ne $incoming -and $null -ne $State.active -and $null -ne $State.previous -and
        $State.native_health -cne 'paired_read_only_ready' -and -not $AllowUnconfirmed) {
        throw 'Confirm the active release with a fresh matching doctor report before retiring its earlier backup. Rollback and uninstall remain available.'
    }
    # Record the transfer before creating its first file. Disk-full and interrupted
    # copies therefore have the same recoverable ownership as activation failures.
    $State.pending = [ordered]@{
        phase = 'prepared'; before_active = $State.active; before_previous = $State.previous
        before_health = $State.native_health; after_active = $incoming
        before_active_since = $State.active_since; before_health_evidence = $State.health_evidence
        started_at = [DateTime]::UtcNow.ToString('o')
    }
    Write-SunnyState $Paths.state $State
    if ($null -ne $incoming) {
        [IO.Directory]::CreateDirectory($Paths.stage) | Out-Null
        foreach ($name in $incoming.files.Keys) {
            Copy-Item -LiteralPath (Join-Path $Release.source $name) -Destination (Join-Path $Paths.stage $name)
        }
        Assert-SunnyTree $Paths.stage $incoming.files
    }
    Assert-SunnyLiveClosed
    if ($null -ne $State.active) { Move-SunnyDirectory $Paths.active $Paths.before_active }
    if ($null -ne $State.previous) { Move-SunnyDirectory $Paths.previous $Paths.before_previous }
    if ($null -ne $incoming) { Move-SunnyDirectory $Paths.stage $Paths.active }
    Assert-SunnyOwnedLocation $Paths.active $incoming
    $State.previous = if ($null -ne $State.active) { $State.active } else { $State.previous }
    $State.active = $incoming
    $State.native_health = if ($null -eq $incoming) { 'uninstalled' } else { 'pending' }
    $State.active_since = [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds() / 1000.0
    $State.health_evidence = $null
    $State.pending.phase = 'committed'
    Write-SunnyState $Paths.state $State
    return Recover-SunnyTransaction $Paths $State
}

function Confirm-SunnyHealth($Paths, $State, [string]$ReportPath) {
    if ($null -eq $State.active) { throw 'There is no active release to confirm.' }
    Assert-SunnyOwnedLocation $Paths.active $State.active
    if (-not $ReportPath -or (Get-Item -LiteralPath $ReportPath).Length -gt 1048576) {
        throw 'Supply a bounded explicit doctor export for the configured Live host.'
    }
    $report = Read-SunnyJson $ReportPath
    if (-not $report.Contains('cleanup') -or
        $report.cleanup -isnot [Collections.IDictionary] -or
        -not $report.cleanup.Contains('success')) {
        throw 'Doctor report has no complete cleanup evidence.'
    }
    $doctor = $report.doctor
    if ($report.schema_version -ne 1 -or $doctor.schema_version -ne 1 -or
        $report.success -isnot [bool] -or -not $report.success -or
        $report.read_only_ready -isnot [bool] -or -not $report.read_only_ready -or
        $report.cleanup.success -isnot [bool] -or -not $report.cleanup.success -or
        $doctor.success -isnot [bool] -or -not $doctor.success -or
        $doctor.read_only_ready -isnot [bool] -or -not $doctor.read_only_ready -or
        $report.request_id -cnotmatch '^[0-9a-f]{32}$' -or $doctor.request_id -cne $report.request_id) {
        throw 'Doctor report is unsuccessful, malformed, or not correlated.'
    }
    $now = [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds() / 1000.0
    foreach ($timestamp in @($report.observed_at, $doctor.observed_at)) {
        if ($timestamp -isnot [ValueType] -or [double]::IsNaN($timestamp) -or [double]::IsInfinity($timestamp) -or
            $timestamp -gt ($now + 5) -or $timestamp -lt ($now - 300) -or $timestamp -lt $State.active_since) {
            throw 'Doctor evidence is stale, predates activation, or has an invalid clock.'
        }
    }
    foreach ($identity in @($doctor.expected_bridge, $doctor.observed_bridge)) {
        if ($identity.Count -ne 2 -or $identity.source_sha256 -cne $State.active.bridge_source_sha256 -or
            $identity.protocol_version -ne $State.active.contract.bridge_protocol_version) {
            throw 'Doctor bridge identity does not match the active release.'
        }
    }
    foreach ($pair in @(
        @($report.checks, @('client_launch', 'stdio', 'mcp_tools')),
        @($doctor.checks, @('bridge_connection', 'release_pairing', 'native_session', 'native_readiness'))
    )) {
        $layers = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
        foreach ($check in $pair[0]) {
            if ($check.status -cne 'pass' -or -not $layers.Add($check.layer)) { throw 'Doctor checks are incomplete or contradictory.' }
        }
        if (-not $layers.SetEquals([string[]]$pair[1])) { throw 'Doctor checks are incomplete or contradictory.' }
    }
    if ($doctor.session.schema_version -ne 1 -or
        $doctor.session.bridge_instance -cnotmatch '^[0-9a-f]{32}$' -or
        $doctor.session.document_token -cnotmatch '^[0-9a-f]{32}$') { throw 'Doctor native session is malformed.' }
    foreach ($name in @('is_playing', 'session_record', 'record_mode')) {
        if ($doctor.native_state[$name] -isnot [bool]) { throw 'Doctor native readiness is incomplete.' }
    }
    # This confirms the operator-selected route's paired read-only readiness.
    # It does not qualify the installed host/library, licences, sound, or mutations.
    $State.native_health = 'paired_read_only_ready'
    $State.health_evidence = [ordered]@{
        request_id = $report.request_id; observed_at = $doctor.observed_at
        bridge_instance = $doctor.session.bridge_instance; document_token = $doctor.session.document_token
        host_and_library_qualification = 'manual_pending'; audio_qualification = 'pending'
    }
    Write-SunnyState $Paths.state $State
    return $State
}

function Invoke-SunnyLifecycle([string]$Operation, [string]$Library, [string]$ReleaseRoot, [string]$ManifestHash, [string]$ReportPath) {
    if ($PSVersionTable.PSVersion -lt [Version]'5.1') { throw 'Windows PowerShell 5.1 or newer is required.' }
    $paths = Get-SunnyPaths $Library
    $state = Read-SunnyState $paths -AllowInitialize:($Operation -notin @('Plan', 'Status'))
    $release = if ($Operation -in @('Plan', 'Install')) { Read-SunnyRelease $ReleaseRoot $ManifestHash } else { $null }
    if ($Operation -in @('Plan', 'Status')) {
        $currentValid = $false
        $diagnostic = $null
        try { Assert-SunnyOwnedLocation $paths.active $state.active; $currentValid = $true } catch { $diagnostic = $_.Exception.Message }
        return [ordered]@{
            operation = $Operation.ToLowerInvariant(); user_library = $paths.library; owner_sid = (Get-SunnyOwner)
            active = $state.active; previous = $state.previous; pending = $state.pending
            active_files_valid = $currentValid; diagnostic = $diagnostic; native_health = $state.native_health
            release = if ($release) { $release.metadata } else { $null }
            managed_directory = $paths.managed; control_surface_selection = 'manual_in_live'
            security_settings_changed = $false; live_readiness = 'not_observed'
            observed_at = [DateTime]::UtcNow.ToString('o')
        }
    }
    if ($Operation -ne 'Confirm') { Assert-SunnyLiveClosed }
    if (-not (Test-Path -LiteralPath $paths.managed)) {
        if (Test-Path -LiteralPath $paths.active) { throw 'An unregistered Sunny folder exists; it will not be overwritten.' }
        [IO.Directory]::CreateDirectory($paths.managed) | Out-Null
    }
    $null = Assert-SunnyPhysicalPath $paths.lock
    $lock = [IO.File]::Open($paths.lock, [IO.FileMode]::OpenOrCreate, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
    try {
        # Re-read after admission: another invocation may have completed while we inspected the release.
        $state = Read-SunnyState $paths -AllowInitialize
        if (-not (Test-Path -LiteralPath $paths.state)) { Write-SunnyState $paths.state $state }
        $state = Recover-SunnyTransaction $paths $state
        $changed = $false
        if ($Operation -eq 'Install') {
            if ($null -eq $state.active -or $state.active.manifest_sha256 -cne $release.metadata.manifest_sha256) {
                $state = Set-SunnyRelease $paths $state $release; $changed = $true
            } else { Assert-SunnyOwnedLocation $paths.active $state.active }
        } elseif ($Operation -eq 'Rollback') {
            if ($null -eq $state.previous) { throw 'No recorded previous release is available for rollback.' }
            Assert-SunnyOwnedLocation $paths.previous $state.previous
            $state = Set-SunnyRelease $paths $state ([ordered]@{ source = $paths.previous; metadata = $state.previous }) -AllowUnconfirmed
            $changed = $true
        } elseif ($Operation -eq 'Uninstall' -and $null -ne $state.active) {
            $state = Set-SunnyRelease $paths $state $null; $changed = $true
        } elseif ($Operation -eq 'Confirm') {
            $state = Confirm-SunnyHealth $paths $state $ReportPath; $changed = $true
        }
        return [ordered]@{
            operation = $Operation.ToLowerInvariant(); changed = $changed; active = $state.active
            native_health = $state.native_health; pending = $state.pending
            retained_backup = if ($null -ne $state.previous) { $paths.previous } else { $null }
            managed_state = $paths.state; security_settings_changed = $false
            next_step = if ($state.active) { 'Start Live, select Sunny with Input/Output None, then run the matching release doctor. Native and audio qualification remain required.' } else { 'Remove Sunny from its Control Surface slot in Live. Recorded backup and management state are retained.' }
        }
    } finally { $lock.Dispose() }
}

# --- Native Windows server package (PowerShell 7) -------------------------
# <root>\versions\<id>\ holds each verified package; state.json names the
# current and previous versions and is the only activation pointer. It is
# replaced atomically, so an interrupted change leaves the earlier version in
# service. A paired User Library receives each version's own Remote Script in
# the same transaction, so server and bridge are activated together.

$script:SunnyPackageId = '^sunny-[0-9]+\.[0-9]+\.[0-9]+-[0-9a-f]{12}(-modified)?(-[a-z0-9]{1,16})?-windows-x64$'
$script:SunnyPackagePath = '^[A-Za-z0-9_.-]+(/[A-Za-z0-9_.-]+)*$'
$script:SunnyNativeEnvironment = @('SUNNY_CONFIG_PATH', 'SUNNY_ABLETON_HOST', 'SUNNY_TCP_PORT',
    'SUNNY_WORKSPACE_PATH', 'SUNNY_WORKSPACE_RECOVERY', 'SUNNY_BIND_HOST')

function Get-SunnyFileHash([string]$Path) {
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Assert-SunnyLocalDataPath([string]$Path, [string]$Purpose) {
    # Native history and the installed program need a fixed local NTFS folder
    # that no synchronization client rewrites underneath the server.
    $full = Assert-SunnyPhysicalPath $Path
    if ([IO.Path]::GetPathRoot($full).TrimEnd('\') -ieq $full) { throw ($Purpose + ' cannot be a drive root.') }
    $drive = [IO.DriveInfo]::new([IO.Path]::GetPathRoot($full))
    if ($drive.DriveType -ne [IO.DriveType]::Fixed -or $drive.DriveFormat -cne 'NTFS') {
        throw ($Purpose + ' must be on a fixed local NTFS drive.')
    }
    foreach ($name in @('OneDrive', 'OneDriveConsumer', 'OneDriveCommercial')) {
        $value = [Environment]::GetEnvironmentVariable($name)
        if ($value -and ($full + '\').StartsWith($value.TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase)) {
            throw ($Purpose + ' cannot be inside OneDrive; Sunny refuses native history in synchronized folders.')
        }
    }
    $cursor = $full
    while ($cursor) {
        if ((Test-Path -LiteralPath $cursor) -and (Test-SunnyCloudPath $cursor)) {
            throw ($Purpose + ' cannot be inside a cloud-synchronized folder.')
        }
        $parent = [IO.Path]::GetDirectoryName($cursor)
        if (-not $parent -or $parent -eq $cursor) { break }
        $cursor = $parent
    }
    return $full
}

function Get-SunnyNativePaths([string]$Root) {
    if (-not $Root) {
        if (-not $env:LOCALAPPDATA) { throw 'LOCALAPPDATA is not set; supply -InstallRoot.' }
        $Root = Join-Path $env:LOCALAPPDATA 'Programs\Sunny'
    }
    $full = Assert-SunnyLocalDataPath $Root 'The install root'
    return [ordered]@{
        root = $full; state = (Join-Path $full 'state.json'); lock = (Join-Path $full 'operation.lock')
        versions = (Join-Path $full 'versions'); staging = (Join-Path $full 'staging')
        launcher = (Join-Path $full 'SunnyClient.ps1'); configuration = (Join-Path $full 'configuration.json')
    }
}

function Read-SunnyPackageJson([byte[]]$Bytes) {
    if ($Bytes.Length -gt 1048576) { throw 'The package manifest exceeds 1 MiB.' }
    $text = [Text.UTF8Encoding]::new($false, $true).GetString($Bytes)
    return ConvertTo-SunnyMap ($text | ConvertFrom-Json)
}

function Assert-SunnyPackageManifest($Manifest, [string]$Id) {
    if ($Manifest.package_schema_version -ne 1 -or $Manifest.product.name -cne 'Sunny' -or
        $Manifest.product.version -cnotmatch '^[0-9]+\.[0-9]+\.[0-9]+$' -or
        $Manifest.package.id -cne $Id -or $Manifest.package.platform -cne 'windows-x64' -or
        $Manifest.source.revision -cnotmatch '^[0-9a-f]{40}$' -or $Manifest.source.modified -isnot [bool] -or
        $Manifest.bridge.source_sha256 -cnotmatch '^[0-9a-f]{64}$' -or
        $Manifest.server.path -cne 'bin/sunny-mcp.exe' -or $Manifest.server.sha256 -cnotmatch '^[0-9a-f]{64}$' -or
        $Manifest.files -isnot [array] -or $Manifest.files.Count -gt 1024) {
        throw 'Unsupported or incomplete Sunny Windows package manifest.'
    }
    Assert-SunnyFileMap $Manifest.bridge.files
    $rows = [Collections.Generic.Dictionary[string, object]]::new([StringComparer]::OrdinalIgnoreCase)
    [long]$total = 0
    foreach ($row in $Manifest.files) {
        if ($row.path -isnot [string] -or $row.path -cnotmatch $script:SunnyPackagePath -or $row.path -ieq 'package.json' -or
            @($row.path.Split('/') | Where-Object { $_ -in @('.', '..') }).Count -or $rows.ContainsKey($row.path) -or
            $row.sha256 -cnotmatch '^[0-9a-f]{64}$' -or $row.bytes -isnot [ValueType] -or $row.bytes -lt 0) {
            throw 'Unsafe or colliding package entry.'
        }
        $rows[$row.path] = $row
        $total += $row.bytes
    }
    if ($total -gt 1073741824) { throw 'The package exceeds 1 GiB.' }
    $bridgeRows = @($rows.Keys | Where-Object { $_.StartsWith('remote_script/Sunny/', [StringComparison]::OrdinalIgnoreCase) })
    if ($bridgeRows.Count -ne $Manifest.bridge.files.Count) { throw 'Package and bridge inventories disagree.' }
    foreach ($name in $Manifest.bridge.files.Keys) {
        $row = $rows['remote_script/Sunny/' + $name]
        if ($null -eq $row -or $row.sha256 -cne $Manifest.bridge.files[$name].sha256 -or
            $row.bytes -ne $Manifest.bridge.files[$name].bytes) { throw 'Package and bridge checksums disagree.' }
    }
    if ($rows['bin/sunny-mcp.exe'].sha256 -cne $Manifest.server.sha256) { throw 'Package and server checksums disagree.' }
    foreach ($required in @('Sunny.ps1', 'SunnyClient.ps1', 'SunnyDoctor.ps1', 'SunnyRemote.ps1')) {
        if (-not $rows.ContainsKey('installer/windows/' + $required)) { throw ('The package has no ' + $required + '.') }
    }
    return $rows
}

function New-SunnyVersionMetadata($Manifest, [string]$PackageHash, [string]$ManifestHash) {
    return [ordered]@{
        id = $Manifest.package.id; version = $Manifest.product.version; package_sha256 = $PackageHash
        manifest_sha256 = $ManifestHash; source_revision = $Manifest.source.revision
        source_modified = $Manifest.source.modified; bridge_source_sha256 = $Manifest.bridge.source_sha256
        contract = $Manifest.bridge.contract; server_sha256 = $Manifest.server.sha256
    }
}

function Read-SunnyPackage([string]$Path, [string]$ExpectedHash) {
    if ($ExpectedHash -cnotmatch '^[0-9a-f]{64}$') { throw 'Supply the separately retained lowercase SHA256 of the package archive.' }
    if (-not $Path) { throw 'Supply -Package with the path of a Sunny Windows package archive.' }
    $full = Assert-SunnyPhysicalPath $Path
    if (-not (Test-Path -LiteralPath $full -PathType Leaf)) { throw 'The package archive does not exist.' }
    if ((Get-SunnyFileHash $full) -cne $ExpectedHash) { throw 'Package checksum mismatch. No installation change was made.' }
    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    $zip = [IO.Compression.ZipFile]::OpenRead($full)
    try {
        $top = $null
        $entries = [Collections.Generic.Dictionary[string, object]]::new([StringComparer]::OrdinalIgnoreCase)
        if ($zip.Entries.Count -gt 2048) { throw 'The package has too many entries.' }
        foreach ($entry in $zip.Entries) {
            if ($entry.FullName -cnotmatch '^([A-Za-z0-9_.-]+)/(.*)$') { throw 'The package must hold one top folder.' }
            if ($null -eq $top) { $top = $Matches[1] } elseif ($top -cne $Matches[1]) { throw 'The package must hold one top folder.' }
            $relative = $Matches[2]
            if ($relative -eq '' -or $relative.EndsWith('/')) {
                if ($entry.Length -ne 0 -or ($relative -ne '' -and $relative.TrimEnd('/') -cnotmatch $script:SunnyPackagePath)) { throw 'Unsafe package folder entry.' }
                continue
            }
            if ($relative -cnotmatch $script:SunnyPackagePath -or $entries.ContainsKey($relative)) { throw 'Unsafe or colliding package entry.' }
            $entries[$relative] = $entry
        }
        if ($top -cnotmatch $script:SunnyPackageId) { throw 'This is not a Sunny Windows package.' }
        if (-not $entries.ContainsKey('package.json') -or $entries['package.json'].Length -gt 1048576) { throw 'The package has no bounded manifest.' }
        $stream = $entries['package.json'].Open()
        $buffer = [IO.MemoryStream]::new()
        try { $stream.CopyTo($buffer) } finally { $stream.Dispose() }
        $bytes = $buffer.ToArray()
        $manifest = Read-SunnyPackageJson $bytes
        $rows = Assert-SunnyPackageManifest $manifest $top
        if ($entries.Count -ne $rows.Count + 1) { throw 'The package contains unlisted files.' }
        foreach ($name in $rows.Keys) {
            if (-not $entries.ContainsKey($name) -or $entries[$name].Length -ne $rows[$name].bytes) { throw ('Package entry differs from its manifest: ' + $name) }
        }
    } finally { $zip.Dispose() }
    return [ordered]@{ path = $full; id = $top; manifest = $manifest; manifest_bytes = $bytes; rows = $rows
        metadata = (New-SunnyVersionMetadata $manifest $ExpectedHash (Get-SunnyBytesSha256 $bytes)) }
}

function Get-SunnyBytesSha256([byte[]]$Bytes) {
    $digest = [Security.Cryptography.SHA256]::Create()
    try { return [BitConverter]::ToString($digest.ComputeHash($Bytes)).Replace('-', '').ToLowerInvariant() }
    finally { $digest.Dispose() }
}

function Expand-SunnyPackage($Package, [string]$Destination) {
    # Verify each file while writing it; nothing outside $Destination is touched.
    $null = [IO.Directory]::CreateDirectory($Destination)
    $zip = [IO.Compression.ZipFile]::OpenRead($Package.path)
    try {
        foreach ($entry in $zip.Entries) {
            $relative = $entry.FullName.Substring($Package.id.Length + 1)
            if ($relative -eq '' -or $relative.EndsWith('/')) { continue }
            $target = Join-Path $Destination $relative.Replace('/', '\')
            $null = [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($target))
            $expected = if ($relative -ieq 'package.json') { @{ bytes = $Package.manifest_bytes.Length; sha256 = $Package.metadata.manifest_sha256 } } else { $Package.rows[$relative] }
            $source = $entry.Open()
            $output = [IO.File]::Open($target, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
            $hash = [Security.Cryptography.IncrementalHash]::CreateHash([Security.Cryptography.HashAlgorithmName]::SHA256)
            try {
                $buffer = [byte[]]::new(1048576); [long]$written = 0
                while (($count = $source.Read($buffer, 0, $buffer.Length)) -gt 0) {
                    $written += $count
                    if ($written -gt $expected.bytes) { throw ('Package entry is longer than its manifest: ' + $relative) }
                    $hash.AppendData($buffer, 0, $count); $output.Write($buffer, 0, $count)
                }
                $output.Flush($true)
                $digest = [BitConverter]::ToString($hash.GetHashAndReset()).Replace('-', '').ToLowerInvariant()
                if ($written -ne $expected.bytes -or $digest -cne $expected.sha256) { throw ('Package entry checksum mismatch: ' + $relative) }
            } finally { $hash.Dispose(); $output.Dispose(); $source.Dispose() }
        }
    } finally { $zip.Dispose() }
}

function Get-SunnyVersionDirectory($Paths, $Metadata) {
    if ($Metadata.id -cnotmatch $script:SunnyPackageId) { throw 'Invalid recorded package identity.' }
    return Join-Path $Paths.versions $Metadata.id
}

function Read-SunnyVersionManifest($Paths, $Metadata) {
    $path = Join-Path (Get-SunnyVersionDirectory $Paths $Metadata) 'package.json'
    $null = Assert-SunnyPhysicalPath $path
    $bytes = [IO.File]::ReadAllBytes($path)
    if ((Get-SunnyBytesSha256 $bytes) -cne $Metadata.manifest_sha256) { throw ('Installed package manifest changed: ' + $Metadata.id) }
    $manifest = Read-SunnyPackageJson $bytes
    return [ordered]@{ manifest = $manifest; rows = (Assert-SunnyPackageManifest $manifest $Metadata.id) }
}

function Assert-SunnyVersionTree($Paths, $Metadata) {
    $directory = Get-SunnyVersionDirectory $Paths $Metadata
    $installed = Read-SunnyVersionManifest $Paths $Metadata
    $seen = 0
    foreach ($item in Get-ChildItem -LiteralPath $directory -Recurse -Force) {
        if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'An installed version contains a linked entry.' }
        if ($item.PSIsContainer) { continue }
        $relative = $item.FullName.Substring($directory.Length + 1).Replace('\', '/')
        if ($relative -ieq 'package.json') { continue }
        $row = $installed.rows[$relative]
        if ($null -eq $row) { throw ('Unmanaged file in an installed version: ' + $relative) }
        if ($item.Length -ne $row.bytes -or (Get-SunnyFileHash $item.FullName) -cne $row.sha256) {
            throw ('Installed file changed: ' + $Metadata.id + '/' + $relative)
        }
        $seen++
    }
    if ($seen -ne $installed.rows.Count) { throw ('An installed version is incomplete: ' + $Metadata.id) }
    return $installed
}

function Remove-SunnyVersionTree($Paths, [string]$Id, [switch]$Unverified) {
    # Remove only files the package listed, then folders left empty. Anything
    # else stays where it is and is reported.
    $directory = Join-Path $Paths.versions $Id
    if (-not (Test-Path -LiteralPath $directory)) { return $null }
    $null = Assert-SunnyPhysicalPath $directory
    $manifestPath = Join-Path $directory 'package.json'
    $names = @()
    if (Test-Path -LiteralPath $manifestPath) {
        try { $names = @((Read-SunnyPackageJson ([IO.File]::ReadAllBytes($manifestPath))).files | ForEach-Object { $_.path }) }
        catch { if (-not $Unverified) { throw } }
    }
    foreach ($name in $names) {
        if ($name -cnotmatch $script:SunnyPackagePath) { continue }
        $file = Join-Path $directory $name.Replace('/', '\')
        if (Test-Path -LiteralPath $file -PathType Leaf) { [IO.File]::Delete($file) }
    }
    if (Test-Path -LiteralPath $manifestPath) { [IO.File]::Delete($manifestPath) }
    foreach ($folder in @(Get-ChildItem -LiteralPath $directory -Recurse -Directory -Force | Sort-Object { $_.FullName.Length } -Descending) + @(Get-Item -LiteralPath $directory)) {
        if (-not @(Get-ChildItem -LiteralPath $folder.FullName -Force).Count) { Remove-SunnyEmptyFolder $folder.FullName }
    }
    if (Test-Path -LiteralPath $directory) { return $directory }
    return $null
}

function Remove-SunnyStaging($Paths, [string]$Name) {
    # The journal names the staging folder before its first file exists.
    if (-not $Name -or $Name -cnotmatch '^[0-9a-f]{32}$') { return }
    $directory = Join-Path $Paths.staging $Name
    if (Test-Path -LiteralPath $directory) {
        foreach ($item in Get-ChildItem -LiteralPath $directory -Recurse -Force) {
            if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Staging contains a linked entry; it was preserved.' }
        }
        Remove-Item -LiteralPath $directory -Recurse -Force
    }
    if ((Test-Path -LiteralPath $Paths.staging) -and -not @(Get-ChildItem -LiteralPath $Paths.staging -Force).Count) {
        Remove-SunnyEmptyFolder $Paths.staging
    }
}

function New-SunnyNativeState($Paths) {
    return [ordered]@{
        native_state_schema_version = 1; owner_sid = (Get-SunnyOwner); root = $Paths.root
        current = $null; previous = $null; pending = $null; user_library = $null
        library_management_created = $false; launcher_sha256 = $null; configured = $null
    }
}

function Read-SunnyNativeState($Paths, [switch]$AllowMissing) {
    if (-not (Test-Path -LiteralPath $Paths.state)) {
        if ($AllowMissing) { return New-SunnyNativeState $Paths }
        throw ('Sunny is not installed in ' + $Paths.root + '.')
    }
    $null = Assert-SunnyPhysicalPath $Paths.state
    if ((Get-Item -LiteralPath $Paths.state).Length -gt 1048576) { throw 'The native install state exceeds 1 MiB.' }
    $state = Read-SunnyJson $Paths.state
    if ($state.native_state_schema_version -ne 1 -or $state.owner_sid -cne (Get-SunnyOwner) -or $state.root -ine $Paths.root) {
        throw 'The native install state belongs to another user, folder, or unsupported schema.'
    }
    foreach ($metadata in @($state.current, $state.previous)) {
        if ($null -ne $metadata -and ($metadata.id -cnotmatch $script:SunnyPackageId -or
            $metadata.manifest_sha256 -cnotmatch '^[0-9a-f]{64}$' -or $metadata.server_sha256 -cnotmatch '^[0-9a-f]{64}$')) {
            throw 'The native install state records an invalid version.'
        }
    }
    return $state
}

function Get-SunnyLibraryRelease($Paths, $Metadata) {
    $installed = Read-SunnyVersionManifest $Paths $Metadata
    return [ordered]@{
        source = Join-Path (Get-SunnyVersionDirectory $Paths $Metadata) 'remote_script\Sunny'
        metadata = [ordered]@{
            manifest_sha256 = $Metadata.package_sha256; source_revision = $Metadata.source_revision; image_id = $null
            bridge_source_sha256 = $installed.manifest.bridge.source_sha256; contract = $installed.manifest.bridge.contract
            files = $installed.manifest.bridge.files
        }
    }
}

function Get-SunnyLibraryPackages([string]$Library) {
    # The package checksums of the library's active and previous bridges.
    $paths = Get-SunnyPaths $Library
    $state = Read-SunnyState $paths
    $active = if ($null -ne $state.active) { $state.active.manifest_sha256 } else { $null }
    $previous = if ($null -ne $state.previous) { $state.previous.manifest_sha256 } else { $null }
    return [ordered]@{ active = $active; previous = $previous; pending = ($null -ne $state.pending) }
}

function Invoke-SunnyLibraryChange([string]$Library, [string]$Kind, $Release) {
    $paths = Get-SunnyPaths $Library
    Assert-SunnyLiveClosed
    if (-not (Test-Path -LiteralPath $paths.managed)) {
        if (Test-Path -LiteralPath $paths.active) { throw 'An unregistered Sunny folder exists in the User Library; it will not be overwritten.' }
        [IO.Directory]::CreateDirectory($paths.managed) | Out-Null
    }
    $lock = [IO.File]::Open($paths.lock, [IO.FileMode]::OpenOrCreate, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
    try {
        $state = Read-SunnyState $paths -AllowInitialize
        if (-not (Test-Path -LiteralPath $paths.state)) { Write-SunnyState $paths.state $state }
        $state = Recover-SunnyTransaction $paths $state
        if ($Kind -ceq 'install') {
            if ($null -eq $state.active -or $state.active.manifest_sha256 -cne $Release.metadata.manifest_sha256) {
                $state = Set-SunnyRelease $paths $state $Release
            }
        } elseif ($Kind -ceq 'rollback') {
            if ($null -eq $state.previous) { throw 'The User Library has no previous Sunny bridge.' }
            $state = Set-SunnyRelease $paths $state ([ordered]@{ source = $paths.previous; metadata = $state.previous }) -AllowUnconfirmed
        } elseif ($Kind -ceq 'uninstall' -and $null -ne $state.active) {
            $state = Set-SunnyRelease $paths $state $null
        }
        return $state
    } finally { $lock.Dispose() }
}

function Remove-SunnyLibraryManagement([string]$Library) {
    # After uninstall, remove the retained bridge backup and management state
    # that this installer created. Unknown content is preserved.
    $paths = Get-SunnyPaths $Library
    $state = Read-SunnyState $paths
    if ($null -ne $state.active -or $null -ne $state.pending) { return $paths.managed }
    if ($null -ne $state.previous) { Remove-SunnyTree $paths.previous $state.previous }
    foreach ($name in @('state.json', 'operation.lock')) {
        $file = Join-Path $paths.managed $name
        if (Test-Path -LiteralPath $file) { [IO.File]::Delete($file) }
    }
    if (-not @(Get-ChildItem -LiteralPath $paths.managed -Force).Count) { Remove-SunnyEmptyFolder $paths.managed; return $null }
    return $paths.managed
}

function Update-SunnyLauncher($Paths, $State) {
    # The MCP client entry runs this stable copy of the current SunnyClient.ps1.
    $row = (Read-SunnyVersionManifest $Paths $State.current).rows['installer/windows/SunnyClient.ps1']
    $source = Join-Path (Get-SunnyVersionDirectory $Paths $State.current) 'installer\windows\SunnyClient.ps1'
    if ((Get-SunnyFileHash $source) -cne $row.sha256) { throw 'The installed launcher changed after installation.' }
    $temporary = $Paths.launcher + '.writing'
    if (Test-Path -LiteralPath $temporary) { [IO.File]::Delete($temporary) }
    [IO.File]::Copy($source, $temporary)
    if (Test-Path -LiteralPath $Paths.launcher) { [IO.File]::Replace($temporary, $Paths.launcher, [NullString]::Value) }
    else { [IO.File]::Move($temporary, $Paths.launcher) }
    $State.launcher_sha256 = $row.sha256
}

function Complete-SunnyNative($Paths, $State) {
    # After the pointer commit: refresh the launcher and retire the version
    # displaced from the two retained slots.
    $pending = $State.pending
    if ($null -ne $State.current) { Update-SunnyLauncher $Paths $State }
    $retire = $pending.retire
    if ($null -ne $retire -and $retire.id -cne $State.current.id -and
        ($null -eq $State.previous -or $retire.id -cne $State.previous.id)) {
        $left = Remove-SunnyVersionTree $Paths $retire.id
        if ($left) { [Console]::Error.WriteLine('Sunny kept unlisted files in ' + $left) }
    }
    Remove-SunnyStaging $Paths $pending.staging
    $State.pending = $null
    Write-SunnyState $Paths.state $State
    return $State
}

function Recover-SunnyNative($Paths, $State) {
    $pending = $State.pending
    if ($null -eq $pending) { return $State }
    if ($pending.phase -ceq 'committed') { return Complete-SunnyNative $Paths $State }
    if ($pending.phase -cne 'prepared') { throw 'Finish the interrupted uninstall with -Action Uninstall.' }
    # Before the commit, the recorded current version is still in service:
    # return the paired library to its bridge and discard the incoming files.
    if ($pending.library) {
        $library = Get-SunnyLibraryPackages $pending.library
        if ($library.pending) {
            # The library's own record names the earlier bridge until its commit,
            # although its folders may already have moved.
            $null = Invoke-SunnyLibraryChange $pending.library 'recover' $null
            $library = Get-SunnyLibraryPackages $pending.library
        }
        if ($library.active -cne $pending.library_before) {
            $kind = if ($null -eq $pending.library_before) { 'uninstall' } else { 'rollback' }
            $null = Invoke-SunnyLibraryChange $pending.library $kind $null
        }
    }
    if ($pending.operation -ceq 'install') {
        Remove-SunnyStaging $Paths $pending.staging
        $id = $pending.target.id
        if (($null -eq $State.current -or $State.current.id -cne $id) -and ($null -eq $State.previous -or $State.previous.id -cne $id)) {
            $null = Remove-SunnyVersionTree $Paths $id -Unverified
        }
    }
    $State.pending = $null
    Write-SunnyState $Paths.state $State
    return $State
}

function Install-SunnyNative($Paths, $State, $Package, [string]$Library) {
    $target = $Package.metadata
    if ($null -ne $State.current -and $State.current.id -ceq $target.id) {
        if ($State.current.package_sha256 -cne $target.package_sha256) {
            throw 'A different package with the same identity is installed; uninstall it before installing this one.'
        }
        $null = Assert-SunnyVersionTree $Paths $State.current
        if ($Library -and -not $State.user_library) { return Join-SunnyLibrary $Paths $State $Library }
        return $State
    }
    if ($null -ne $State.previous -and $State.previous.id -ceq $target.id) { throw 'This package is the recorded previous version; use -Action Rollback.' }
    $directory = Get-SunnyVersionDirectory $Paths $target
    if (Test-Path -LiteralPath $directory) { throw ('An unregistered version folder exists; move it aside before installing: ' + $directory) }
    if ($Library -and $null -ne $State.current -and -not $State.user_library) {
        throw 'Pair the User Library with the current version first (-Action Install with its own package), then update.'
    }
    $libraryBefore = if ($Library) { (Get-SunnyLibraryPackages $Library).active } else { $null }
    if ($Library -and $null -ne $State.current -and $libraryBefore -cne $State.current.package_sha256) {
        throw 'The User Library bridge does not belong to the current server version; resolve it before updating.'
    }
    $created = $Library -and -not $State.user_library -and -not (Test-Path -LiteralPath (Get-SunnyPaths $Library).managed)
    $staging = [Guid]::NewGuid().ToString('N')
    $State.pending = [ordered]@{
        phase = 'prepared'; operation = 'install'; target = $target; staging = $staging; retire = $State.previous
        library = if ($Library) { $Library } else { $null }; library_before = $libraryBefore
        started_at = [DateTime]::UtcNow.ToString('o')
    }
    Write-SunnyState $Paths.state $State
    $stage = Join-Path $Paths.staging $staging
    Expand-SunnyPackage $Package $stage
    $null = [IO.Directory]::CreateDirectory($Paths.versions)
    Move-SunnyDirectory $stage $directory
    $null = Assert-SunnyVersionTree $Paths $target
    if ($Library) { $null = Invoke-SunnyLibraryChange $Library 'install' (Get-SunnyLibraryRelease $Paths $target) }
    # The single atomic state replacement switches server and bridge together.
    $State.previous = $State.current
    $State.current = $target
    if ($Library -and -not $State.user_library) { $State.user_library = $Library; $State.library_management_created = [bool]$created }
    $State.pending.phase = 'committed'
    Write-SunnyState $Paths.state $State
    return Complete-SunnyNative $Paths $State
}

function Join-SunnyLibrary($Paths, $State, [string]$Library) {
    # Pair a User Library with an already current version.
    $before = Get-SunnyLibraryPackages $Library
    $created = -not (Test-Path -LiteralPath (Get-SunnyPaths $Library).managed)
    $State.pending = [ordered]@{ phase = 'prepared'; operation = 'pair'; target = $State.current; staging = $null; retire = $null
        library = $Library; library_before = $before.active; started_at = [DateTime]::UtcNow.ToString('o') }
    Write-SunnyState $Paths.state $State
    $null = Invoke-SunnyLibraryChange $Library 'install' (Get-SunnyLibraryRelease $Paths $State.current)
    $State.user_library = $Library
    $State.library_management_created = $created
    $State.pending.phase = 'committed'
    Write-SunnyState $Paths.state $State
    return Complete-SunnyNative $Paths $State
}

function Undo-SunnyNative($Paths, $State) {
    if ($null -eq $State.previous) { throw 'No recorded previous version is available for rollback.' }
    $null = Assert-SunnyVersionTree $Paths $State.previous
    $library = $State.user_library
    if ($library) {
        $observed = Get-SunnyLibraryPackages $library
        if ($observed.active -cne $State.current.package_sha256 -or $observed.previous -cne $State.previous.package_sha256) {
            throw 'The User Library bridges do not match the current and previous server versions; no change was made.'
        }
    }
    $State.pending = [ordered]@{ phase = 'prepared'; operation = 'rollback'; target = $State.previous; staging = $null; retire = $null
        library = $library; library_before = if ($library) { $State.current.package_sha256 } else { $null }
        started_at = [DateTime]::UtcNow.ToString('o') }
    Write-SunnyState $Paths.state $State
    if ($library) { $null = Invoke-SunnyLibraryChange $library 'rollback' $null }
    $current = $State.current
    $State.current = $State.previous
    $State.previous = $current
    $State.pending.phase = 'committed'
    Write-SunnyState $Paths.state $State
    return Complete-SunnyNative $Paths $State
}

function Get-SunnyClientDocument([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path)) { return $null }
    $null = Assert-SunnyPhysicalPath $Path
    if ((Get-Item -LiteralPath $Path).Length -gt 1048576) { throw 'The MCP client configuration exceeds 1 MiB.' }
    $text = [IO.File]::ReadAllText($Path, [Text.UTF8Encoding]::new($false, $true))
    if (-not $text.Trim()) { return [ordered]@{} }
    $document = $text | ConvertFrom-Json -AsHashtable -Depth 100
    if ($document -isnot [Collections.IDictionary]) { throw 'The MCP client configuration is not a JSON object.' }
    return $document
}

function Write-SunnyTextFile([string]$Path, [string]$Text) {
    $temporary = $Path + '.writing'
    if (Test-Path -LiteralPath $temporary) { [IO.File]::Delete($temporary) }
    $bytes = [Text.UTF8Encoding]::new($false).GetBytes($Text)
    $stream = [IO.File]::Open($temporary, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
    try { $stream.Write($bytes, 0, $bytes.Length); $stream.Flush($true) } finally { $stream.Dispose() }
    if (Test-Path -LiteralPath $Path) { [IO.File]::Replace($temporary, $Path, [NullString]::Value) } else { [IO.File]::Move($temporary, $Path) }
}

function Test-SunnySameJson($Left, $Right) {
    return ($Left | ConvertTo-Json -Depth 20 -Compress) -ceq ($Right | ConvertTo-Json -Depth 20 -Compress)
}

function Remove-SunnyClientEntry($Configured) {
    # Remove only the entry this installer wrote, unchanged. Returns a retained path or $null.
    $document = Get-SunnyClientDocument $Configured.client_config_path
    if ($null -eq $document) { return $null }
    $servers = $document['mcpServers']
    if ($servers -isnot [Collections.IDictionary] -or -not $servers.Contains($Configured.server_name)) { return $null }
    if (-not (Test-SunnySameJson $servers[$Configured.server_name] $Configured.entry)) { return $Configured.client_config_path }
    $servers.Remove($Configured.server_name)
    if ($Configured.client_config_created -and $servers.Count -eq 0 -and $document.Count -eq 1) {
        [IO.File]::Delete($Configured.client_config_path)
    } else {
        Write-SunnyTextFile $Configured.client_config_path (($document | ConvertTo-Json -Depth 100) + "`n")
    }
    return $null
}

function Test-SunnyServerConfiguration([string]$Executable, [string]$Path) {
    $start = [Diagnostics.ProcessStartInfo]::new($Executable)
    $start.ArgumentList.Add('--validate-config'); $start.ArgumentList.Add($Path)
    $start.UseShellExecute = $false; $start.RedirectStandardOutput = $true; $start.RedirectStandardError = $true
    foreach ($key in $script:SunnyNativeEnvironment) { $null = $start.Environment.Remove($key) }
    $process = [Diagnostics.Process]::Start($start)
    try {
        $output = $process.StandardOutput.ReadToEndAsync(); $errors = $process.StandardError.ReadToEndAsync()
        if (-not $process.WaitForExit(20000)) { $process.Kill(); throw 'Configuration validation did not finish.' }
        $process.WaitForExit()
        if ($process.ExitCode -ne 0) { throw ('The server refused the configuration: ' + $errors.Result.Trim()) }
        return $output.Result
    } finally { $process.Dispose() }
}

function Set-SunnyNativeConfiguration($Paths, $State, [string]$Workspace, [string]$ClientConfig, [string]$LiveHost, [int]$LivePort) {
    if ($null -eq $State.current) { throw 'Install Sunny before configuring it.' }
    if (-not $Workspace) {
        if (-not $env:LOCALAPPDATA) { throw 'LOCALAPPDATA is not set; supply -WorkspaceDirectory.' }
        $Workspace = Join-Path $env:LOCALAPPDATA 'Sunny\Workspaces\Default'
    }
    $Workspace = Assert-SunnyLocalDataPath $Workspace 'The workspace folder'
    if (-not $ClientConfig) {
        if (-not $env:APPDATA) { throw 'APPDATA is not set; supply -ClientConfigPath.' }
        $ClientConfig = Join-Path $env:APPDATA 'Claude\claude_desktop_config.json'
    }
    $ClientConfig = Assert-SunnyPhysicalPath $ClientConfig
    if (($LiveHost -and -not $LivePort) -or ($LivePort -and -not $LiveHost)) { throw 'Supply both -LiveHost and -LivePort, or neither for offline authoring.' }
    $transport = if ($LiveHost) { [ordered]@{ mode = 'tcp'; host = $LiveHost; port = $LivePort } } else { [ordered]@{ mode = 'offline' } }
    $previous = $State.configured
    $workspaceCreated = -not (Test-Path -LiteralPath $Workspace)
    if ($null -ne $previous -and $previous.workspace_directory -ieq $Workspace) { $workspaceCreated = $previous.workspace_created }
    $null = [IO.Directory]::CreateDirectory($Workspace)
    $configuration = [ordered]@{
        configuration_schema_version = 1
        client = [ordered]@{ transport = $transport; workspace = [ordered]@{ path = (Join-Path $Workspace 'workspace.sunny.json'); recovery = 'none' } }
    }
    $text = ($configuration | ConvertTo-Json -Depth 8) + "`n"
    $candidate = $Paths.configuration + '.candidate'
    if (Test-Path -LiteralPath $candidate) { [IO.File]::Delete($candidate) }
    [IO.File]::WriteAllText($candidate, $text, [Text.UTF8Encoding]::new($false))
    try {
        $executable = Join-Path (Get-SunnyVersionDirectory $Paths $State.current) 'bin\sunny-mcp.exe'
        $null = Test-SunnyServerConfiguration $executable $candidate
    } finally { [IO.File]::Delete($candidate) }
    Write-SunnyTextFile $Paths.configuration $text
    $shell = [Environment]::ProcessPath
    if (-not $shell -or [IO.Path]::GetFileName($shell) -ine 'pwsh.exe') { throw 'Run Configure from PowerShell 7 (pwsh.exe).' }
    $entry = [ordered]@{ command = $shell; args = @('-NoLogo', '-NoProfile', '-NonInteractive', '-File', $Paths.launcher,
        '-Action', 'Run', '-Native', '-InstallRoot', $Paths.root) }
    if ($null -ne $previous -and $previous.client_config_path -ine $ClientConfig) {
        $retained = Remove-SunnyClientEntry $previous
        if ($retained) { [Console]::Error.WriteLine('Sunny kept a changed MCP entry in ' + $retained) }
    }
    $document = Get-SunnyClientDocument $ClientConfig
    $created = $null -eq $document
    if ($null -ne $previous -and $previous.client_config_path -ieq $ClientConfig) { $created = $previous.client_config_created }
    if ($null -eq $document) { $document = [ordered]@{}; $null = [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($ClientConfig)) }
    if (-not $document.Contains('mcpServers')) { $document['mcpServers'] = [ordered]@{} }
    $servers = $document['mcpServers']
    if ($servers -isnot [Collections.IDictionary]) { throw 'mcpServers in the MCP client configuration is not an object.' }
    if ($servers.Contains('sunny') -and -not ($null -ne $previous -and $previous.client_config_path -ieq $ClientConfig -and
        (Test-SunnySameJson $servers['sunny'] $previous.entry))) {
        throw 'The MCP client configuration already has a "sunny" entry that this installer did not write; remove or rename it first.'
    }
    $servers['sunny'] = $entry
    Write-SunnyTextFile $ClientConfig (($document | ConvertTo-Json -Depth 100) + "`n")
    $State.configured = [ordered]@{
        configuration_sha256 = (Get-SunnyFileHash $Paths.configuration); transport = $transport
        workspace_directory = $Workspace; workspace_created = $workspaceCreated
        client_config_path = $ClientConfig; client_config_created = $created; server_name = 'sunny'; entry = $entry
    }
    Write-SunnyState $Paths.state $State
    return $State
}

function Get-SunnyWorkspaceNamespaces([string]$Path) {
    # The native history folder of a workspace is named by its namespace.
    $found = [Collections.Generic.HashSet[string]]::new()
    $pattern = [Regex]::new('"workspace_namespace"\s*:\s*"([0-9a-f]{32})"')
    $reader = [IO.StreamReader]::new($Path)
    try {
        $buffer = [char[]]::new(4194304)
        $tail = ''
        while (($count = $reader.ReadBlock($buffer, 0, $buffer.Length)) -gt 0) {
            $text = $tail + [string]::new($buffer, 0, $count)
            foreach ($match in $pattern.Matches($text)) { $null = $found.Add($match.Groups[1].Value) }
            $tail = $text.Substring([Math]::Max(0, $text.Length - 128))
        }
    } finally { $reader.Dispose() }
    return @($found)
}

function Remove-SunnyWorkspace([string]$Folder) {
    # Remove the configured workspace, its backup, locks and native history.
    # Anything else in the folder belongs to the user; return the folder if it stays.
    $null = Assert-SunnyPhysicalPath $Folder
    $names = @('workspace.sunny.json', 'workspace.sunny.json.bak')
    $files = [Collections.Generic.List[string]]::new()
    foreach ($name in $names) {
        $file = Join-Path $Folder $name
        if (Test-Path -LiteralPath $file -PathType Leaf) {
            foreach ($namespace in (Get-SunnyWorkspaceNamespaces $file)) {
                $history = Join-Path $Folder $namespace
                if (-not (Test-Path -LiteralPath $history -PathType Container)) { continue }
                $null = Assert-SunnyPhysicalPath $history
                foreach ($entry in @(Get-ChildItem -LiteralPath $history -Force -File)) {
                    if ($entry.Name -in @('ledger.json', '.lock') -or $entry.Name.StartsWith('.ledger-tmp-', [StringComparison]::Ordinal)) {
                        [IO.File]::Delete($entry.FullName)
                    }
                }
                if (-not @(Get-ChildItem -LiteralPath $history -Force).Count) { Remove-SunnyEmptyFolder $history }
            }
            $files.Add($file)
        }
        $files.Add((Join-Path $Folder ('.' + $name + '.sunny-writer.lock')))
        foreach ($entry in @(Get-ChildItem -LiteralPath $Folder -Force -File)) {
            if ($entry.Name.StartsWith('.' + $name + '.sunny-tmp-', [StringComparison]::Ordinal)) { $files.Add($entry.FullName) }
        }
    }
    foreach ($file in $files) { [IO.File]::Delete($file) }
    if (@(Get-ChildItem -LiteralPath $Folder -Force).Count) { return $Folder }
    Remove-SunnyEmptyFolder $Folder
    return $null
}

function Uninstall-SunnyNative($Paths, $State, [bool]$RemoveWorkspace) {
    $retained = [Collections.Generic.List[string]]::new()
    $State.pending = [ordered]@{ phase = 'uninstalling'; started_at = [DateTime]::UtcNow.ToString('o') }
    Write-SunnyState $Paths.state $State
    if ($State.user_library -and (Test-Path -LiteralPath (Get-SunnyPaths $State.user_library).managed)) {
        $null = Invoke-SunnyLibraryChange $State.user_library 'uninstall' $null
        if ($State.library_management_created) {
            $left = Remove-SunnyLibraryManagement $State.user_library
            if ($left) { $retained.Add($left) }
        }
    }
    $configured = $State.configured
    if ($null -ne $configured) {
        $left = Remove-SunnyClientEntry $configured
        if ($left) { $retained.Add($left) }
        if (Test-Path -LiteralPath $Paths.configuration) {
            if ((Get-SunnyFileHash $Paths.configuration) -ceq $configured.configuration_sha256) { [IO.File]::Delete($Paths.configuration) }
            else { $retained.Add($Paths.configuration) }
        }
        if ($RemoveWorkspace -and (Test-Path -LiteralPath $configured.workspace_directory)) {
            $left = Remove-SunnyWorkspace $configured.workspace_directory
            if ($left) { $retained.Add($left) }
        } elseif (Test-Path -LiteralPath $configured.workspace_directory) { $retained.Add($configured.workspace_directory) }
    }
    foreach ($metadata in @($State.current, $State.previous)) {
        if ($null -eq $metadata) { continue }
        $left = Remove-SunnyVersionTree $Paths $metadata.id -Unverified
        if ($left) { $retained.Add($left) }
    }
    if (Test-Path -LiteralPath $Paths.staging) { $retained.Add($Paths.staging) }
    if ((Test-Path -LiteralPath $Paths.versions) -and -not @(Get-ChildItem -LiteralPath $Paths.versions -Force).Count) { Remove-SunnyEmptyFolder $Paths.versions }
    if (Test-Path -LiteralPath $Paths.launcher) {
        if ($State.launcher_sha256 -and (Get-SunnyFileHash $Paths.launcher) -ceq $State.launcher_sha256) { [IO.File]::Delete($Paths.launcher) }
        else { $retained.Add($Paths.launcher) }
    }
    [IO.File]::Delete($Paths.state)
    return $retained
}

function Get-SunnyNativeStatus($Paths, $State) {
    $valid = $false; $diagnostic = $null
    if ($null -ne $State.current) {
        try { $null = Assert-SunnyVersionTree $Paths $State.current; $valid = $true } catch { $diagnostic = $_.Exception.Message }
    }
    $library = $null
    if ($State.user_library) { try { $library = Get-SunnyLibraryPackages $State.user_library } catch { $library = $_.Exception.Message } }
    return [ordered]@{
        operation = 'status'; install_root = $Paths.root; current = $State.current; previous = $State.previous
        pending = $State.pending; current_files_valid = $valid; diagnostic = $diagnostic
        launcher = if (Test-Path -LiteralPath $Paths.launcher) { $Paths.launcher } else { $null }
        configured = $State.configured; user_library = $State.user_library; user_library_bridges = $library
        observed_at = [DateTime]::UtcNow.ToString('o')
    }
}

function Invoke-SunnyNative([string]$Operation, [string]$Root, [string]$Package, [string]$Hash, [string]$Library,
    [string]$Workspace, [string]$ClientConfig, [string]$LiveHost, [int]$LivePort, [bool]$RemoveWorkspace,
    [string]$HealthReport) {
    if ($PSVersionTable.PSVersion.Major -lt 7) { throw 'The native Windows lifecycle requires PowerShell 7 (pwsh.exe).' }
    $paths = Get-SunnyNativePaths $Root
    if ($Library) { $Library = (Get-SunnyPaths $Library).library }
    $incoming = if ($Operation -in @('Plan', 'Install', 'Update')) { Read-SunnyPackage $Package $Hash } else { $null }
    if ($Operation -ceq 'Status' -or $Operation -ceq 'Plan') {
        $state = Read-SunnyNativeState $paths -AllowMissing
        $status = Get-SunnyNativeStatus $paths $state
        $status.operation = $Operation.ToLowerInvariant()
        if ($incoming) { $status.package = $incoming.metadata }
        return $status
    }
    if (-not (Test-Path -LiteralPath $paths.state) -and $Operation -cne 'Install') { throw ('Sunny is not installed in ' + $paths.root + '.') }
    $null = [IO.Directory]::CreateDirectory($paths.root)
    $lock = [IO.File]::Open($paths.lock, [IO.FileMode]::OpenOrCreate, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
    $removeRoot = $false
    try {
        $state = Read-SunnyNativeState $paths -AllowMissing
        if (-not (Test-Path -LiteralPath $paths.state)) { Write-SunnyState $paths.state $state }
        if ($Operation -ceq 'Uninstall') {
            if ($null -ne $state.pending -and $state.pending.phase -cne 'uninstalling') { $state = Recover-SunnyNative $paths $state }
            $retained = Uninstall-SunnyNative $paths $state $RemoveWorkspace
            $removeRoot = $true
            return [ordered]@{ operation = 'uninstall'; install_root = $paths.root; retained = @($retained)
                workspace_removed = $RemoveWorkspace; next_step = 'Remove Sunny from its Control Surface slot in Live if it was selected.' }
        }
        if ($Operation -ceq 'Confirm') {
            if ($null -ne $state.pending) { throw 'An interrupted change is recorded; run -Action Recover before Confirm.' }
            if (-not $state.user_library) { throw 'No User Library is paired with this installation, so there is no Remote Script to confirm.' }
            if ($Library -and $state.user_library -ine $Library) { throw 'This installation is paired with another User Library.' }
            return Invoke-SunnyLifecycle 'Confirm' $state.user_library '' '' $HealthReport
        }
        $state = Recover-SunnyNative $paths $state
        if ($Library -and $state.user_library -and $state.user_library -ine $Library) { throw 'This installation is paired with another User Library.' }
        $before = $state.current
        if ($Operation -in @('Install', 'Update', 'Rollback')) {
            if ($Operation -ceq 'Update' -and $null -eq $state.current) { throw 'Nothing is installed to update; use -Action Install.' }
            try {
                if ($Operation -ceq 'Rollback') { $state = Undo-SunnyNative $paths $state }
                else { $state = Install-SunnyNative $paths $state $incoming $(if ($Library) { $Library } else { $state.user_library }) }
            } catch {
                # A failed change before its commit returns to the recorded
                # version now; after the commit it completes. Either way the
                # journal is retained if this recovery cannot finish.
                $failure = $_
                try { $null = Recover-SunnyNative $paths (Read-SunnyNativeState $paths) }
                catch { [Console]::Error.WriteLine('Sunny kept the interrupted change for -Action Recover: ' + $_.Exception.Message) }
                throw $failure
            }
        } elseif ($Operation -ceq 'Recover') {
            # Recovery already ran above.
        } elseif ($Operation -ceq 'Configure') {
            $state = Set-SunnyNativeConfiguration $paths $state $Workspace $ClientConfig $LiveHost $LivePort
        }
        $result = Get-SunnyNativeStatus $paths $state
        $result.operation = $Operation.ToLowerInvariant()
        $result.changed = -not (Test-SunnySameJson $before $state.current) -or $Operation -ceq 'Configure'
        return $result
    } finally {
        $lock.Dispose()
        if ($removeRoot) {
            [IO.File]::Delete($paths.lock)
            if (-not @(Get-ChildItem -LiteralPath $paths.root -Force).Count) { Remove-SunnyEmptyFolder $paths.root }
        }
    }
}

if ($MyInvocation.InvocationName -ne '.') {
    try {
        if ($Native) {
            $nativeArguments = @{
                Operation = $Action; Root = $InstallRoot; Package = $Package; Hash = $ExpectedPackageSHA256
                Library = $UserLibraryPath; Workspace = $WorkspaceDirectory; ClientConfig = $ClientConfigPath
                LiveHost = $LiveHost; LivePort = $LivePort; RemoveWorkspace = [bool]$RemoveWorkspace; HealthReport = $DoctorReport
            }
            Invoke-SunnyNative @nativeArguments | ConvertTo-Json -Depth 30
            exit 0
        }
        Invoke-SunnyLifecycle $Action $UserLibraryPath $ReleaseDirectory $ExpectedManifestSHA256 $DoctorReport | ConvertTo-Json -Depth 30
        exit 0
    } catch {
        [Console]::Error.WriteLine('Sunny installer: ' + $_.Exception.Message)
        exit 1
    }
}
