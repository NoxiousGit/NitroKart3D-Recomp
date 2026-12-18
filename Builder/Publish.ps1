[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)][string]$StandardZip,
    [Parameter(Mandatory=$true)][string]$OutputDirectory
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$portable = Join-Path $root 'portable'
if (-not (Test-Path -LiteralPath $portable)) { $portable = Join-Path (Split-Path -Parent $root) 'portable' }
$output = [IO.Path]::GetFullPath($OutputDirectory)
$standard = (Get-Item -LiteralPath $StandardZip).FullName
$standardHash = 'd97bf0d3c2ddebe3a695f8d3a868d16b03c8c5c0b6295a8cd4d1517ec9797eb6'
if ((Get-FileHash -LiteralPath $standard -Algorithm SHA256).Hash -ne $standardHash) { throw 'Expected HD Standard 2.0.' }
if (Test-Path -LiteralPath $output) { throw 'Choose a new release directory.' }

Add-Type -AssemblyName System.IO.Compression.FileSystem
$parent = Split-Path -Parent $output
$stage = Join-Path $parent ('staging-builder311-' + [Guid]::NewGuid().ToString('N'))
$binary = Join-Path $stage 'binary'
$sources = Join-Path $stage 'sources'
$release = Join-Path $stage 'release'
$exe = 'NitroKart3D-Recomp-Builder.exe'

function New-Package([string]$InputDirectory, [string]$OutputZip, [bool]$IsBinary) {
    $sourceExtensions = @('.cs', '.ps1', '.py', '.java', '.manifest', '.xml', '.json', '.c', '.cpp', '.h', '.hpp',
        '.inc', '.tsv', '.txt', '.md')
    $archive = [IO.Compression.ZipFile]::Open($OutputZip, [IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($file in Get-ChildItem -LiteralPath $InputDirectory -Recurse -File | Sort-Object FullName) {
            $relative = $file.FullName.Substring($InputDirectory.Length + 1).Replace('\', '/')
            $allowed = $file.Extension -in $sourceExtensions -or $file.Name -ceq 'LICENSE' -or ($IsBinary -and $relative -ceq $exe)
            if (!$allowed -or ($file.Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw "Unexpected package member $relative" }
            $null = [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $file.FullName, $relative,
                [IO.Compression.CompressionLevel]::Optimal)
        }
    } finally { $archive.Dispose() }
}

$null = New-Item -ItemType Directory -Force -Path $sources,$release
try {
    & (Join-Path $root 'Build.ps1') -OutputDirectory $binary | Out-Null
    $files = @('AndroidJava.cs','AndroidPlan.cs','Apk.cs','BinaryRanges.cs','Core.cs','DependencyProfiles.cs',
        'Game.cs','LauncherLogo.cs','MainForm.cs','NativeHost.cs','PipelineTools.cs','PortablePipelines.cs','Program.cs',
        'Standard.cs','ZipDirectory.cs','AndroidProject.py','GameBuild.py','NativeTools.py','restore_ipa_icon.py',
        'Build.ps1','Publish.ps1','Builder.manifest','LICENSE','THIRD-PARTY.md','README.md','README.fr.md',
        'licenses','aot','native','native-kit')
    foreach ($name in $files) { Copy-Item -LiteralPath (Join-Path $root $name) -Destination $sources -Recurse }
    $portableTarget = Join-Path $sources 'portable'
    $null = New-Item -ItemType Directory -Path $portableTarget
    foreach ($name in @('AndroidBuild.cs','ToolCache.cs','ToolSession.cs','LICENSE','fixture')) {
        Copy-Item -LiteralPath (Join-Path $portable $name) -Destination $portableTarget -Recurse
    }
    New-Package $binary (Join-Path $release 'NitroKart3D-Recomp-Builder-1.1-Windows-x64.zip') $true
    New-Package $sources (Join-Path $release 'NitroKart3D-Recomp-Builder-1.1-Sources.zip') $false
    [IO.File]::Copy($standard, (Join-Path $release 'NitroKart3D-HD-Standard-2.0.zip'))
    $sums = Get-ChildItem -LiteralPath $release -File | Sort-Object Name | ForEach-Object {
        (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant() + '  ' + $_.Name
    }
    [IO.File]::WriteAllLines((Join-Path $release 'SHA256SUMS.txt'), [string[]]$sums, [Text.Encoding]::ASCII)
    [IO.Directory]::Move($release, $output)
} catch {
    Write-Warning "Staging files retained at $stage"
    throw
}
