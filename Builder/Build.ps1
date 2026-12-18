[CmdletBinding()]
param(
    [string]$StandardZip,
    [Parameter(Mandatory=$true)][string]$OutputDirectory
)
$ErrorActionPreference = 'Stop'
$src = $PSScriptRoot
$out = [IO.Path]::GetFullPath($OutputDirectory)
$portable = Join-Path $src 'portable'
if (-not (Test-Path -LiteralPath $portable)) { $portable = Join-Path (Split-Path -Parent $src) 'portable' }
if ($StandardZip) {
    $standard = (Get-Item -LiteralPath $StandardZip).FullName
    $packSha = 'd97bf0d3c2ddebe3a695f8d3a868d16b03c8c5c0b6295a8cd4d1517ec9797eb6'
    if ((Get-FileHash -LiteralPath $standard -Algorithm SHA256).Hash.ToLowerInvariant() -cne $packSha) {
        throw 'The supplied HD Standard 2.0 ZIP does not match the published SHA-256.'
    }
}
if (Test-Path -LiteralPath $out) { throw 'Choose a new output directory.' }
$compiler = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
if (-not (Test-Path -LiteralPath $compiler)) { throw 'The .NET Framework x64 compiler is required.' }

$parent = Split-Path -Parent $out
$stage = Join-Path $parent ('builder-' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $stage | Out-Null
$target = Join-Path $stage 'NitroKart3D-Recomp-Builder.exe'
$priorTemp, $priorTmp = $env:TEMP, $env:TMP
try {
    $env:TEMP = $stage
    $env:TMP = $stage
    $references = @('System','System.Core','System.Drawing','System.Windows.Forms','System.Xml','System.Net.Http','System.Web.Extensions',
        'System.IO.Compression','System.IO.Compression.FileSystem') | ForEach-Object { "/reference:$_.dll" }
    $sources = @('AndroidJava','AndroidPlan','Apk','BinaryRanges','Core','Game','LauncherLogo','MainForm','NativeHost',
        'PipelineTools','Program','Standard','ZipDirectory','PortablePipelines','DependencyProfiles') | ForEach-Object { Join-Path $src "$_.cs" }
    $sources += @('AndroidBuild','ToolCache','ToolSession') | ForEach-Object { Join-Path $portable "$_.cs" }
    $options = @('/nologo','/target:winexe','/platform:x64','/optimize+','/codepage:65001',
        "/out:$target", "/win32manifest:$src\Builder.manifest",
        "/resource:$src\aot\ExportObjectPcode.java,ExportObjectPcode.java",
        "/resource:$src\native\world_catalog.py,world_catalog.py")
    & $compiler @options @references @sources
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $target)) { throw 'Builder compilation failed.' }
    foreach ($name in @('README.md','README.fr.md','THIRD-PARTY.md','LICENSE','GameBuild.py','NativeTools.py',
        'AndroidProject.py','restore_ipa_icon.py','aot/lower.py','native/historical-lower.py','native/check_release_aot.py',
        'native/index_rom_pages.py','native/relax_aarch64_branches.py','licenses/static-armv6-recompiler-MIT.txt',
        'licenses/HD-Standard-CREDITS.md')) {
        $path = Join-Path $stage $name
        [IO.Directory]::CreateDirectory((Split-Path -Parent $path)) | Out-Null
        [IO.File]::Copy((Join-Path $src $name), $path)
    }
    [IO.Directory]::CreateDirectory((Join-Path $stage 'native-kit')) | Out-Null
    Copy-Item -LiteralPath (Join-Path $src 'native-kit/recipe.json'),(Join-Path $src 'native-kit/inputs'),(Join-Path $src 'native-kit/launcher') -Destination (Join-Path $stage 'native-kit') -Recurse
    Copy-Item -LiteralPath (Join-Path $portable 'fixture') -Destination $stage -Recurse
    if ($StandardZip) { [IO.File]::Copy($standard, (Join-Path $stage 'NitroKart3D-HD-Standard-2.0.zip')) }
    [IO.Directory]::Move($stage, $out)
    Get-FileHash -LiteralPath (Join-Path $out 'NitroKart3D-Recomp-Builder.exe') -Algorithm SHA256
} finally {
    $env:TEMP = $priorTemp
    $env:TMP = $priorTmp
    if ([IO.Directory]::Exists($stage)) { [IO.Directory]::Delete($stage, $true) }
}
