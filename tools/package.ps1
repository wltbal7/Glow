[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('client', 'server')][string]$Platform,
    [Parameter(Mandatory)][string]$BuildRoot,
    [Parameter(Mandatory)][string]$OutputPath
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

$mod = (Get-Item -LiteralPath (Join-Path $BuildRoot 'bin/Glow')).FullName
$manifestFile = Get-Item -LiteralPath (Join-Path $mod 'manifest.json')
$manifest = Get-Content -Raw -LiteralPath $manifestFile.FullName | ConvertFrom-Json
if ($manifest.name -cne 'Glow' -or $manifest.entry -cne 'Glow.dll' -or $manifest.type -cne 'native' -or
    $manifest.platform -cne $Platform -or [string]::IsNullOrWhiteSpace($manifest.version)) {
    throw "The built manifest does not match the requested $Platform module."
}

$files = @(Get-Item -LiteralPath (Join-Path $mod $manifest.entry)) + @($manifestFile)
if ($Platform -eq 'client') {
    $resourcesDir = Join-Path $mod 'resource_packs'
    if (Test-Path -LiteralPath $resourcesDir) {
        $files += @(Get-ChildItem -File -Recurse -LiteralPath $resourcesDir | Sort-Object FullName)
    }
}

$destination = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputPath)
$destDir = Split-Path -Parent $destination
if ($destDir -and -not (Test-Path -LiteralPath $destDir)) {
    New-Item -ItemType Directory -Path $destDir -Force | Out-Null
}
$tempPath = "$destination.tmp"
if (Test-Path -LiteralPath $tempPath) {
    [IO.File]::Delete($tempPath)
}

$stream = [System.IO.File]::Open($tempPath, [IO.FileMode]::Create, [IO.FileAccess]::Write)
try {
    $zip = [System.IO.Compression.ZipArchive]::new($stream, [IO.Compression.ZipArchiveMode]::Create, $true)
    try {
        foreach ($file in $files) {
            $name = 'Glow/' + $file.FullName.Substring($mod.Length + 1).Replace('\', '/')
            $entry = $zip.CreateEntry($name, [IO.Compression.CompressionLevel]::Optimal)
            $entry.LastWriteTime = [DateTimeOffset]::new(2000, 1, 1, 0, 0, 0, [TimeSpan]::Zero)
            $inputStream = $file.OpenRead()
            try {
                $outputStream = $entry.Open()
                try { $inputStream.CopyTo($outputStream) } finally { $outputStream.Dispose() }
            } finally { $inputStream.Dispose() }
        }
    } finally { $zip.Dispose() }
} catch {
    $stream.Dispose()
    if (Test-Path -LiteralPath $tempPath) { [IO.File]::Delete($tempPath) }
    throw
} finally { $stream.Dispose() }

if (Test-Path -LiteralPath $destination) {
    [IO.File]::Delete($destination)
}
[IO.File]::Move($tempPath, $destination)

Get-FileHash -LiteralPath $destination -Algorithm SHA256
