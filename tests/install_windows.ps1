# Runs on a clean Windows release runner with the real ZIP and no external downloads.
$ErrorActionPreference = 'Stop'
$env:ASTERISM_DIR = "$env:RUNNER_TEMP\Asterism desktop test"
$env:ASTERISM_NO_BROWSER = '1'
$env:AST_TEST_ZIP = (Get-Item .\asterism-windows-*.zip).FullName
$env:AST_TEST_VERSION = & .\asterism\asterism.exe --version
$env:AST_TEST_HASH = (Get-FileHash -LiteralPath $env:AST_TEST_ZIP -Algorithm SHA256).Hash
function curl.exe {
    $out = $args[$args.IndexOf('-o') + 1]
    $name = Split-Path $out -Leaf
    switch ($name) {
        'VERSION' { Set-Content -LiteralPath $out -Value $env:AST_TEST_VERSION -Encoding Ascii }
        'SHA256SUMS' { Set-Content -LiteralPath $out -Value "$env:AST_TEST_HASH  $(Split-Path $env:AST_TEST_ZIP -Leaf)" -Encoding Ascii }
        default {
            if ($name -ne (Split-Path $env:AST_TEST_ZIP -Leaf)) { throw "Wrong platform $name" }
            Copy-Item -LiteralPath $env:AST_TEST_ZIP -Destination $out
        }
    }
    $global:LASTEXITCODE = 0
}
Get-Content install.ps1 -Raw | Invoke-Expression
Get-Content install.ps1 -Raw | Invoke-Expression
$root = $env:ASTERISM_DIR
$env:ASTERISM_INSTALL_ROOT = $root
& "$root\releases\$env:AST_TEST_VERSION\install.ps1" $env:AST_TEST_VERSION
$programs = [Environment]::GetFolderPath('Programs')
$link = (New-Object -ComObject WScript.Shell).CreateShortcut("$programs\Asterism.lnk")
if ($link.TargetPath -ne "$root\asterism-launch.exe") { throw 'Incorrect shortcut' }
$launcher = Start-Process -FilePath $link.TargetPath -WorkingDirectory $link.WorkingDirectory -PassThru
foreach ($i in 1..100) {
    if (Test-Path "$root\.instance") { break }
    if ($launcher.HasExited) { break }
    Start-Sleep -Milliseconds 500
}
if (!(Test-Path "$root\.instance")) {
    if (Test-Path "$root\launcher.log") { Get-Content "$root\launcher.log" -Tail 10 }
    throw "Launcher failed to start the installed server (exit code $($launcher.ExitCode))"
}
$port = (Get-Content "$root\.instance").Split(' ')[0]
$server = "http://127.0.0.1:$port"
if (!(Invoke-RestMethod "$server/api/state").updates.managed) { throw 'Unmanaged server' }
Invoke-RestMethod "$server/api/updates/stop" -Method Post -ContentType application/json -Body '{}'
if (!$launcher.WaitForExit(15000) -or $launcher.ExitCode) { throw 'Launcher did not stop cleanly' }
