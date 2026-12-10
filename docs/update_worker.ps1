param(
  [Parameter(Mandatory=$true)][string]$Root,
  [Parameter(Mandatory=$true)][string]$Scratch,
  [int]$OwnerPid,
  [string]$LocalRelease,
  [string]$TestBase,
  [ValidateRange(5,120)][int]$HealthTimeout = 30
)
$ErrorActionPreference = 'Stop'
$progressLog = Join-Path $env:LOCALAPPDATA 'FvmTrack\updates.log'
$actuator = '轨道执行器.exe'

function Log([string]$Message) {
  [IO.Directory]::CreateDirectory((Split-Path -Parent $progressLog)) | Out-Null
  Add-Content -LiteralPath $progressLog -Encoding UTF8 -Value ('{0:o} {1}' -f [DateTimeOffset]::Now, $Message)
}
function Read-Version([string]$Text) {
  if ($Text -notmatch '^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$') { throw 'Invalid release version.' }
  return [Version]$Text
}
function Fetch([string]$Url,[string]$Output) {
  [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
  $ProgressPreference = 'SilentlyContinue'
  Invoke-WebRequest -UseBasicParsing -Uri $Url -OutFile $Output -TimeoutSec 120
}
function Confirm-Release($Manifest) {
  Add-Type -AssemblyName System.Windows.Forms
  $newline = [Environment]::NewLine
  $message = "发现新版本 v$($Manifest.version)（{0:N1} MB）。是否现在下载？$newline${newline}下载完成后，程序会等任务和启动队列空闲再安装。" -f ($Manifest.size / 1MB)
  return [Windows.Forms.MessageBox]::Show($message, '发现新版本', 'YesNo', 'Information', 'Button2') -eq 'Yes'
}
function Download-Release([string]$Url,[string]$Output,$Manifest,$Owner) {
  $form = [Windows.Forms.Form]::new()
  $form.Text = "正在下载 v$($Manifest.version)"
  $form.StartPosition = 'CenterScreen'
  $form.FormBorderStyle = 'FixedDialog'
  $form.ControlBox = $false
  $form.ClientSize = [Drawing.Size]::new(400, 85)
  $label = [Windows.Forms.Label]::new()
  $label.SetBounds(16, 12, 368, 24)
  $label.Text = '正在连接下载服务器…'
  $bar = [Windows.Forms.ProgressBar]::new()
  $bar.SetBounds(16, 43, 368, 22)
  $bar.Maximum = [int]$Manifest.size
  $form.Controls.Add($label)
  $form.Controls.Add($bar)
  $response = $null
  $inputStream = $null
  $outputStream = $null
  try {
    $form.Show()
    [Windows.Forms.Application]::DoEvents()
    $request = [Net.HttpWebRequest]::Create($Url)
    $request.Timeout = 120000
    $request.ReadWriteTimeout = 120000
    $response = $request.GetResponse()
    $inputStream = $response.GetResponseStream()
    $outputStream = [IO.File]::Open($Output, 'CreateNew', 'Write', 'None')
    $buffer = [byte[]]::new(65536)
    $downloaded = 0L
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while (($count = $inputStream.Read($buffer, 0, $buffer.Length)) -gt 0) {
      if ($Owner -and $Owner.HasExited) { throw 'The actuator exited during download.' }
      $downloaded += $count
      if ($downloaded -gt $Manifest.size) { throw 'Package exceeds the signed size.' }
      $outputStream.Write($buffer, 0, $count)
      if ($timer.ElapsedMilliseconds -ge 100 -or $downloaded -eq $Manifest.size) {
        $bar.Value = [int]$downloaded
        $label.Text = '{0:N2} / {1:N2} MB 已下载' -f ($downloaded / 1MB), ($Manifest.size / 1MB)
        [Windows.Forms.Application]::DoEvents()
        $timer.Restart()
      }
    }
  } finally {
    if ($outputStream) { $outputStream.Dispose() }
    if ($inputStream) { $inputStream.Dispose() }
    if ($response) { $response.Dispose() }
    $form.Dispose()
  }
}
function Verify-Manifest([string]$JsonPath,[string]$SignaturePath) {
  $raw = [IO.File]::ReadAllBytes($JsonPath)
  $sig = [IO.File]::ReadAllBytes($SignaturePath)
  if ($raw.Length -gt 16384 -or $sig.Length -ne 384) { throw 'Invalid manifest length.' }
  $rsa = [Security.Cryptography.RSACryptoServiceProvider]::new(3072,[Security.Cryptography.CspParameters]::new(24))
  try {
    $rsa.PersistKeyInCsp = $false
    $rsa.FromXmlString([IO.File]::ReadAllText((Join-Path $PSScriptRoot 'update-public-key.xml')))
    if (!$rsa.VerifyData($raw, [Security.Cryptography.CryptoConfig]::MapNameToOID('SHA256'), $sig)) { throw 'Invalid release signature.' }
  } finally { $rsa.Dispose() }
  $m = [Text.Encoding]::UTF8.GetString($raw) | ConvertFrom-Json
  $null = Read-Version $m.version
  if ($m.asset -cne "FvmTrack-v$($m.version)-update.exe" -or $m.sha256 -notmatch '^[a-fA-F0-9]{64}$' -or $m.size -lt 1 -or $m.size -gt 268435456) {
    throw 'Invalid release manifest.'
  }
  return $m
}
function File-Sha256([string]$File) {
  $sha = [Security.Cryptography.SHA256]::Create()
  $inputFile = [IO.File]::OpenRead($File)
  try { return [BitConverter]::ToString($sha.ComputeHash($inputFile)).Replace('-','') }
  finally { $inputFile.Dispose(); $sha.Dispose() }
}
function Verify-Package([string]$File,$Manifest) {
  if ((Get-Item -LiteralPath $File).Length -ne $Manifest.size -or
      (File-Sha256 $File) -ne $Manifest.sha256) {
    throw 'Downloaded package does not match the signed manifest.'
  }
}
function Assert-NoProgram([int]$ExceptPid = 0) {
  $programs = @('轨道执行器.exe','轨道编辑器.exe','轨道模拟器.exe','综合截图工具.exe','骏卡充值.exe','junka_pay.exe')
  foreach ($p in (Get-Process | Where-Object { $_.Id -ne $ExceptPid -and ($_.ProcessName + '.exe') -in $programs })) {
    if ($p.Path -and $p.Path.StartsWith($Root+'\',[StringComparison]::OrdinalIgnoreCase)) {
      throw ('Program still running in the installation: ' + $p.ProcessName)
    }
  }
}
function Update-Target([string]$Version) {
  $parent = Split-Path -LiteralPath $Root
  if ((Split-Path -Leaf $parent) -ieq 'dist' -and (Split-Path -Leaf $Root) -match '^轨道修改版-v[0-9]+(?:\.[0-9]+){1,2}$') {
    return Join-Path $parent "轨道修改版-v$Version"
  }
  return $Root
}
function Assert-OrdinaryTree([string]$Path) {
  $attrs = [IO.File]::GetAttributes($Path)
  if (($attrs -band [IO.FileAttributes]::ReparsePoint) -ne 0) { throw 'Installation contains a reparse point.' }
  $dirs = [Collections.Generic.Stack[string]]::new()
  $dirs.Push($Path)
  while ($dirs.Count) {
    foreach ($entry in [IO.Directory]::EnumerateFileSystemEntries($dirs.Pop())) {
      $attrs = [IO.File]::GetAttributes($entry)
      if (($attrs -band [IO.FileAttributes]::ReparsePoint) -ne 0) { throw 'Installation contains a reparse point.' }
      if (($attrs -band [IO.FileAttributes]::Directory) -ne 0) { $dirs.Push($entry) }
    }
  }
}
function Remove-Sibling([string]$Path) {
  if (!(Test-Path -LiteralPath $Path -PathType Container)) { return }
  $actual = (Resolve-Path -LiteralPath $Path).Path
  if ($actual -ne $Path -or (Split-Path -LiteralPath $actual) -ne (Split-Path -LiteralPath $Root) -or
      (Split-Path -Leaf $actual) -notmatch '^\.fvm-(stage|backup|failed)-[0-9a-f]{32}$') { throw 'Refused to remove an unexpected directory.' }
  Assert-OrdinaryTree $actual
  Remove-Item -LiteralPath $actual -Recurse -Force
}
function Restore-EditedPresets([string]$Stage) {
  $baselinePath = Join-Path $Root 'track-defaults.json'
  $baseline = @{}
  if (Test-Path -LiteralPath $baselinePath -PathType Leaf) {
    $parsed = Get-Content -LiteralPath $baselinePath -Encoding UTF8 -Raw | ConvertFrom-Json
    foreach ($property in $parsed.PSObject.Properties) { $baseline[$property.Name] = [string]$property.Value }
  }
  $forcedPath = Join-Path $Stage 'updater\guild-overwrite.txt'
  $forced = if (Test-Path -LiteralPath $forcedPath -PathType Leaf) {
    Get-Content -LiteralPath $forcedPath -Encoding UTF8
  }
  $presets = @('预制轨道','预制列表') | ForEach-Object { Join-Path $Root $_ } |
    Where-Object { Test-Path -LiteralPath $_ -PathType Container }
  foreach ($f in Get-ChildItem -LiteralPath $presets -Recurse -File) {
    $relative = $f.FullName.Substring($Root.Length + 1).Replace('\','/')
    if ($relative -in $forced) { continue }
    if ($baseline.ContainsKey($relative) -and $baseline[$relative] -eq (File-Sha256 $f.FullName)) { continue }
    $destination = Join-Path $Stage $relative
    if ((Test-Path -LiteralPath $destination -PathType Leaf) -and
        (File-Sha256 $destination) -ne (File-Sha256 $f.FullName)) {
      Copy-Item -LiteralPath $f.FullName -Destination $destination -Force
    }
  }
}
function Launch-Actuator([string]$Folder,[string]$HealthFile) {
  $old = $env:FVM_UPDATE_HEALTH
  try {
    $env:FVM_UPDATE_HEALTH = $HealthFile
    $args = @{ FilePath = (Join-Path $Folder $actuator); WorkingDirectory = $Folder; PassThru = $true }
    if (!$HealthFile) { $args.ArgumentList = '--no-update' }
    return Start-Process @args
  } finally { $env:FVM_UPDATE_HEALTH = $old }
}
function Apply-Release($Manifest,[string]$Package) {
  Assert-NoProgram
  Assert-OrdinaryTree $Root
  $target = Update-Target $Manifest.version
  if ($target -ne $Root -and (Test-Path -LiteralPath $target)) { throw 'The target version directory already exists.' }
  $parent = Split-Path -LiteralPath $Root
  $id = [Guid]::NewGuid().ToString('N')
  $stage = Join-Path $parent ".fvm-stage-$id"
  $backup = Join-Path $parent ".fvm-backup-$id"
  $failed = Join-Path $parent ".fvm-failed-$id"
  $installed = $false
  $next = $null
  try {
    # Do not let the updater's own working directory prevent either rename.
    [IO.Directory]::CreateDirectory($stage) | Out-Null
    & robocopy.exe $Root $stage /E /XJ /COPY:DAT /R:1 /W:1 /NFL /NDL /NJH /NJS /NP | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "Cannot stage existing installation: robocopy $LASTEXITCODE." }
    $stagePackage = Join-Path $stage ".fvm-package-$id.exe"
    Copy-Item -LiteralPath $Package -Destination $stagePackage
    Verify-Package $stagePackage $Manifest
    $setup = Start-Process -FilePath $stagePackage -ArgumentList '/quiet' -WorkingDirectory $stage -PassThru -WindowStyle Hidden
    if (!$setup.WaitForExit(120000)) {
      $setup.Kill()
      $setup.WaitForExit()
      throw 'Installer timed out.'
    }
    if ($setup.ExitCode -ne 0) { throw "Installer returned $($setup.ExitCode)." }
    Remove-Item -LiteralPath $stagePackage -Force
    $stagedVersion = (Get-Content -LiteralPath (Join-Path $stage 'release-version.txt') -Raw).Trim()
    if ($stagedVersion -ne $Manifest.version) { throw 'Staged release version mismatch.' }
    Restore-EditedPresets $stage
    Assert-NoProgram
    [IO.Directory]::Move($Root,$backup)
    [IO.Directory]::Move($stage,$target)
    $installed = $true

    $health = Join-Path $Scratch "health-$id"
    $next = Launch-Actuator $target $health
    $deadline = [DateTime]::UtcNow.AddSeconds($HealthTimeout)
    while (!$next.HasExited -and [DateTime]::UtcNow -lt $deadline) {
      if ((Test-Path -LiteralPath $health -PathType Leaf) -and (Get-Content -LiteralPath $health -Raw) -ceq $Manifest.version) {
        Log "Installed v$($Manifest.version) at $target"
        try { Remove-Sibling $backup } catch { Log "Old files kept at $backup : $_" }
        return
      }
      Start-Sleep -Milliseconds 250
      $next.Refresh()
    }
    throw 'The new actuator did not report a successful startup.'
  } catch {
    if ($next -and !$next.HasExited) {
      $next.Kill()
      $next.WaitForExit()
    }
    if ($installed -and (Test-Path -LiteralPath $target -PathType Container)) { [IO.Directory]::Move($target,$failed) }
    if ((Test-Path -LiteralPath $backup -PathType Container) -and !(Test-Path -LiteralPath $Root)) {
      [IO.Directory]::Move($backup,$Root)
      Log "Restored previous installation at $Root"
    }
    throw
  } finally {
    foreach ($folder in @($stage,$failed)) {
      try { Remove-Sibling $folder } catch { Log "Temporary files kept at $folder : $_" }
    }
  }
}
$lock = $null
$launchOld = $false
$exitCode = 0
try {
  $Root = (Resolve-Path -LiteralPath $Root).Path
  $Scratch = (Resolve-Path -LiteralPath $Scratch).Path
  [IO.Directory]::SetCurrentDirectory($Scratch)
  Set-Location -LiteralPath $Scratch
  if (!(Test-Path -LiteralPath (Join-Path $Root $actuator) -PathType Leaf)) { throw 'No installed actuator.' }
  $lockHash = [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash([Text.Encoding]::UTF8.GetBytes($Root.ToUpperInvariant()))).Replace('-','')
  $lock = [Threading.Mutex]::new($false,"Local\FvmTrackUpdate-$lockHash")
  try { $acquired = $lock.WaitOne(0) } catch [Threading.AbandonedMutexException] { $acquired = $true }
  if (!$acquired) { exit 0 }

  $owner = $null
  if ($OwnerPid) {
    $owner = Get-Process -Id $OwnerPid
    if ($owner.Path -ne (Join-Path $Root $actuator)) { throw 'Updater owner is not the installed actuator.' }
    $null = $owner.Handle
  }
  $versionFile = Join-Path $Root 'release-version.txt'
  $current = if (Test-Path -LiteralPath $versionFile -PathType Leaf) {
    Read-Version ((Get-Content -LiteralPath $versionFile -Raw).Trim())
  } else { [Version]'0.11.0' }

  if ($LocalRelease) {
    $base = (Resolve-Path -LiteralPath $LocalRelease).Path
    $manifest = Verify-Manifest (Join-Path $base 'update.json') (Join-Path $base 'update.sig')
    $package = Join-Path $base $manifest.asset
  } else {
    $base = 'https://github.com/yahxg/FvmTrack-dev/releases'
    if ($TestBase) {
      $uri = [Uri]$TestBase
      if (!$uri.IsAbsoluteUri -or !$uri.IsLoopback -or $uri.Scheme -notin @('http','https')) { throw 'Test source must use a loopback address.' }
      $base = $TestBase.TrimEnd('/')
    }
    $json = Join-Path $Scratch 'update.json'
    $sig = Join-Path $Scratch 'update.sig'
    Fetch "$base/latest/download/update.json" $json
    Fetch "$base/latest/download/update.sig" $sig
    $manifest = Verify-Manifest $json $sig
    if ((Read-Version $manifest.version) -le $current) { exit 0 }
    $package = Join-Path $Scratch $manifest.asset
    if (!$owner -or $owner.HasExited -or !(Confirm-Release $manifest) -or $owner.HasExited) { exit 0 }
    Download-Release "$base/download/v$($manifest.version)/$($manifest.asset)" $package $manifest $owner
  }
  if ((Read-Version $manifest.version) -le $current) { exit 0 }
  Verify-Package $package $manifest
  $target = Update-Target $manifest.version
  if ($target -ne $Root -and (Test-Path -LiteralPath $target)) { throw 'The target version directory already exists.' }
  Assert-NoProgram $OwnerPid

  if ($owner) {
    [IO.File]::WriteAllText((Join-Path $Scratch 'ready'), $manifest.version)
    $until = [DateTime]::UtcNow.AddHours(2)
    while (!(Test-Path -LiteralPath (Join-Path $Scratch 'apply') -PathType Leaf)) {
      if ($owner.HasExited -or [DateTime]::UtcNow -ge $until) { exit 0 }
      Start-Sleep -Milliseconds 250
    }
    if (!$owner.WaitForExit(30000)) { throw 'The actuator did not exit for the update.' }
  } elseif (!$LocalRelease) {
    throw 'Automatic updates require an actuator process.'
  }
  $launchOld = $true
  Apply-Release $manifest $package
  $launchOld = $false
} catch {
  $exitCode = 1
  Log "Update failed for $Root : $_"
  if ($launchOld -and (Test-Path -LiteralPath (Join-Path $Root $actuator))) {
    try { Launch-Actuator $Root '' | Out-Null } catch { Log "Could not restart previous actuator: $_" }
  }
} finally {
  if ($lock) {
    if ($acquired) { $lock.ReleaseMutex() }
    $lock.Dispose()
  }
  if ($Scratch -eq $PSScriptRoot -and (Split-Path -Leaf $Scratch) -match '^fvm-release-update-\{[0-9a-f-]{36}\}$') {
    $tempRoot = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\')
    if ((Split-Path -LiteralPath $Scratch) -ieq $tempRoot) {
      try {
        [IO.Directory]::SetCurrentDirectory($tempRoot)
        Set-Location -LiteralPath $tempRoot
        foreach ($file in [IO.Directory]::EnumerateFiles($Scratch)) { [IO.File]::Delete($file) }
        [IO.Directory]::Delete($Scratch)
      } catch { Log "Temporary download cleanup failed: $_" }
    }
  }
}
exit $exitCode
