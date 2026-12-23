# Per-user installer. Can also run in a clean PowerShell process to stage an update.
& {
    param([string]$StageVersion)
    $ErrorActionPreference = 'Stop'
    function Download([string]$To, [string]$From) {
        curl.exe -q --proto '=https' --proto-redir '=https' -fsSL --retry 2 --connect-timeout 15 --max-time 600 -o $To $From
        if ($LASTEXITCODE) { throw "Download failed for $From" }
    }
    function Set-Pointer([string]$Name, [string]$Value) {
        $path = Join-Path $dir $Name
        $new = Join-Path $tmp $Name
        [IO.File]::WriteAllText($new, $Value, [Text.Encoding]::ASCII)
        if ([IO.File]::Exists($path)) { [IO.File]::Replace($new, $path, "$tmp\$Name.bak") }
        else { [IO.File]::Move($new, $path) }
    }
    $dir = Join-Path $env:LOCALAPPDATA 'Asterism'
    if ($env:ASTERISM_DIR) { $dir = $env:ASTERISM_DIR }
    elseif ((Test-Path "$HOME\asterism\asterism.exe") -and (Test-Path "$HOME\asterism\models")) { $dir = "$HOME\asterism" }
    if ($StageVersion) {
        if (!$env:ASTERISM_INSTALL_ROOT) { throw 'Missing installation root' }
        $dir = $env:ASTERISM_INSTALL_ROOT
    }
    $dir = [IO.Path]::GetFullPath($dir)
    $arch = if ($env:PROCESSOR_ARCHITEW6432) { $env:PROCESSOR_ARCHITEW6432 } else { $env:PROCESSOR_ARCHITECTURE }
    $file = switch ($arch) {
        'AMD64' { 'asterism-windows-x64.zip' }
        'ARM64' { 'asterism-windows-arm64.zip' }
        default { throw "Unsupported Windows architecture $arch" }
    }
    $base = 'https://github.com/gslf/asterism/releases'
    $tmp = Join-Path "$dir\releases" ([IO.Path]::GetRandomFileName())
    [IO.Directory]::CreateDirectory($tmp) | Out-Null
    try {
        $version = $StageVersion
        if (!$version) {
            Download "$tmp\VERSION" "$base/latest/download/VERSION"
            $version = [IO.File]::ReadAllText("$tmp\VERSION").Trim()
        }
        if ($version -notmatch '\A(0|[1-9][0-9]{0,5})(\.(0|[1-9][0-9]{0,5})){2}\z') { throw 'Invalid version' }
        $dest = "$dir\releases\$version"
        $url = "$base/download/v$version"
        Write-Host "Installing Asterism $version"
        Download "$tmp\SHA256SUMS" "$url/SHA256SUMS"
        $lines = @(Select-String -LiteralPath "$tmp\SHA256SUMS" -Pattern "^([a-fA-F0-9]{64}) +$([regex]::Escape($file))$")
        if ($lines.Count -ne 1) { throw 'Invalid release checksum' }
        $want = $lines[0].Matches[0].Groups[1].Value
        if (![IO.Directory]::Exists($dest)) {
            Download "$tmp\$file" "$url/$file"
            if ((Get-FileHash -LiteralPath "$tmp\$file" -Algorithm SHA256).Hash -ne $want) { throw 'Checksum mismatch' }
            Expand-Archive -LiteralPath "$tmp\$file" -DestinationPath $tmp -Force
            $pkg = "$tmp\asterism"
            if (!(Test-Path -LiteralPath "$pkg\asterism-launch.exe") -or !(Test-Path -LiteralPath "$pkg\install.ps1")) { throw 'Incomplete package' }
            if ((& "$pkg\asterism.exe" --version) -ne $version -or $LASTEXITCODE) { throw 'Incompatible program' }
            [IO.File]::WriteAllText("$pkg\.sha256", $want)
            [IO.Directory]::Move($pkg, $dest)
        }
        if ([IO.File]::ReadAllText("$dest\.sha256") -ne $want -or (& "$dest\asterism.exe" --version) -ne $version -or $LASTEXITCODE) { throw "Invalid installation in $dest" }
        if ($StageVersion) { return }
        $launcher = "$dir\asterism-launch.exe"
        Copy-Item -LiteralPath "$dest\asterism-launch.exe" -Destination $launcher -Force
        if (Test-Path -LiteralPath "$dir\current") {
            $old = [IO.File]::ReadAllText("$dir\current").Trim()
            if ($old -ne $version) { Set-Pointer previous $old }
        }
        Set-Pointer current $version
        $programs = [Environment]::GetFolderPath('Programs')
        $shortcut = (New-Object -ComObject WScript.Shell).CreateShortcut("$programs\Asterism.lnk")
        $shortcut.TargetPath = $launcher
        $shortcut.WorkingDirectory = $dir
        $shortcut.Save()
        Write-Host "Open Asterism from Start or run $launcher."
    } finally {
        Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue
    }
} @args
