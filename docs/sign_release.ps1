param(
  [switch]$InitializeKey,
  [string]$Version,
  [string]$Package,
  [string]$OutputDirectory
)
$ErrorActionPreference = 'Stop'
$privatePath = Join-Path $env:LOCALAPPDATA 'FvmTrack\release-signing-key.dpapi'
$publicPath = Join-Path $PSScriptRoot 'update-public-key.xml'
$provider = [Security.Cryptography.CspParameters]::new(24)
$rsa = [Security.Cryptography.RSACryptoServiceProvider]::new(3072, $provider)
$rsa.PersistKeyInCsp = $false
try {
  if ($InitializeKey) {
    if ((Test-Path -LiteralPath $privatePath) -or (Test-Path -LiteralPath $publicPath)) {
      throw 'A signing key already exists.'
    }
    [IO.Directory]::CreateDirectory((Split-Path -Parent $privatePath)) | Out-Null
    $encrypted = ConvertTo-SecureString -String $rsa.ToXmlString($true) -AsPlainText -Force | ConvertFrom-SecureString
    $keyFile = [IO.File]::Open($privatePath, [IO.FileMode]::CreateNew)
    try {
      $keyBytes = [Text.Encoding]::ASCII.GetBytes($encrypted)
      $keyFile.Write($keyBytes, 0, $keyBytes.Length)
    } finally { $keyFile.Dispose() }
    [IO.File]::WriteAllText($publicPath, $rsa.ToXmlString($false), [Text.Encoding]::ASCII)
    exit 0
  }

  if ($Version -notmatch '^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$') { throw 'Expected a three-part release version.' }
  $releaseHeader = Get-Content -LiteralPath (Join-Path $PSScriptRoot '..\release_version.h') -Raw
  if ($releaseHeader -notmatch '(?m)^#define FVM_RELEASE_VERSION "([^"]+)"' -or $Matches[1] -ne $Version) {
    throw 'Release version does not match the source tree.'
  }
  $file = Get-Item -LiteralPath $Package
  if ($file.Name -ne "FvmTrack-v$Version-update.exe") { throw 'Unexpected package filename.' }
  $secureXml = Get-Content -LiteralPath $privatePath -Raw | ConvertTo-SecureString
  $bstr = [Runtime.InteropServices.Marshal]::SecureStringToBSTR($secureXml)
  try { $rsa.FromXmlString([Runtime.InteropServices.Marshal]::PtrToStringBSTR($bstr)) }
  finally { [Runtime.InteropServices.Marshal]::ZeroFreeBSTR($bstr) }
  if ($rsa.ToXmlString($false) -ne [IO.File]::ReadAllText($publicPath)) { throw 'Signing key does not match the repository.' }

  $manifest = [ordered]@{
    version = $Version
    asset = $file.Name
    size = $file.Length
    sha256 = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
  }
  [IO.Directory]::CreateDirectory($OutputDirectory) | Out-Null
  $bytes = [Text.Encoding]::UTF8.GetBytes(($manifest | ConvertTo-Json -Compress) + [Environment]::NewLine)
  $signature = $rsa.SignData($bytes, [Security.Cryptography.CryptoConfig]::MapNameToOID('SHA256'))
  [IO.File]::WriteAllBytes((Join-Path $OutputDirectory 'update.json'), $bytes)
  [IO.File]::WriteAllBytes((Join-Path $OutputDirectory 'update.sig'), $signature)
} finally { $rsa.Dispose() }
