# SPDX-License-Identifier: GPL-3.0-or-later
# Puts dearxan's static library (tremwil/dearxan, MIT OR Apache-2.0; see third_party\dearxan) in
# build\third_party\dearxan-<version>\dearxan.lib for build_dsr.bat: Prepare to Co-op for Remastered neuters Arxan with
# it (src\dsr\coop\arxan.cpp). Downloads the pinned release once and checks both the archive and the library against
# their SHA-256, so every build links the same file. Its header is third_party\dearxan\include\dearxan.h (the release's,
# the same as the tag's).
#
# The release library is built by the project's own workflow (cargo build --release -F ffi, x86_64-pc-windows-msvc) with
# Rust's default dynamic C runtime setting, but it carries no /DEFAULTLIB directives: the C runtime routines it needs
# (memcpy and the like) are resolved from ours, the static one (/MT), and its Rust standard library allocates with
# HeapAlloc. Checked 2026-12-01: dumpbin /directives shows none, a /MT link gives no LNK4098 and the DLL depends on no
# vcruntime140.dll or msvcrt.dll. Its other needs are Windows import libraries (kernel32, ntdll, dbghelp, userenv,
# ws2_32), taken from the Windows SDK.
param([string]$OutDir = "build\third_party")
$ErrorActionPreference = 'Stop'

$Version = '0.5.8'
$ArchiveSha256 = 'd2967aeca05c6162344e85af29045d03dabf421cb74bfc3d21c7b3b5d15f2a17'
$LibSha256 = '651dff7bb8e36a8b41e956d4b547d94aeeb67ca11f3564abf615a0ba451d4b7c'
$Url = "https://github.com/tremwil/dearxan/releases/download/v$Version/dearxan-$Version.zip"

# Not Get-FileHash: it can fail to load when Windows PowerShell is started from PowerShell 7.
function Sha256([string]$Path) {
    $stream = [IO.File]::OpenRead((Resolve-Path $Path))
    try {
        $sha = [Security.Cryptography.SHA256]::Create()
        return ([BitConverter]::ToString($sha.ComputeHash($stream)) -replace '-', '').ToLowerInvariant()
    } finally {
        $stream.Dispose()
    }
}

$Dir = Join-Path $OutDir "dearxan-$Version"
$Out = Join-Path $Dir 'dearxan.lib'
if ((Test-Path $Out) -and (Sha256 $Out) -eq $LibSha256) {
    exit 0
}

New-Item -ItemType Directory -Force $Dir | Out-Null
$Archive = Join-Path $Dir "dearxan-$Version.zip"
if (-not (Test-Path $Archive) -or (Sha256 $Archive) -ne $ArchiveSha256) {
    Write-Host "Downloading dearxan $Version"
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    Invoke-WebRequest -Uri $Url -OutFile $Archive -UseBasicParsing
    if ((Sha256 $Archive) -ne $ArchiveSha256) {
        throw "dearxan-$Version.zip does not have the expected SHA-256"
    }
}

$Unpack = Join-Path $Dir 'unpack'
if (Test-Path $Unpack) { Remove-Item -Recurse -Force $Unpack }
Add-Type -AssemblyName System.IO.Compression.FileSystem
[IO.Compression.ZipFile]::ExtractToDirectory((Resolve-Path $Archive).Path, (Join-Path (Resolve-Path $Dir).Path 'unpack'))
$Lib = Join-Path $Unpack 'lib\dearxan.lib'
if ((Sha256 $Lib) -ne $LibSha256) {
    throw "dearxan's lib/dearxan.lib does not have the expected SHA-256"
}
Copy-Item $Lib $Out -Force
Remove-Item -Recurse -Force $Unpack
Write-Host "dearxan $Version lib/dearxan.lib -> $Out"
