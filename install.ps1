# Installs asterism on Windows 10 and 11: the program from the latest GitHub release, then the model from
# Hugging Face.
#
#   irm https://raw.githubusercontent.com/gslf/asterism/main/install.ps1 | iex
#
# $env:ASTERISM_DIR: where to install (default: asterism in your user folder). $env:ASTERISM_NO_MODEL = 1: the
# program only. Run it again to update the program; the model is kept.
$ErrorActionPreference = 'Stop'

$dir = if ($env:ASTERISM_DIR) { $env:ASTERISM_DIR } else { Join-Path $HOME 'asterism' }
$url = 'https://github.com/gslf/asterism/releases/latest/download'
$file = 'asterism-windows-x64.zip'

if ($env:PROCESSOR_ARCHITECTURE -ne 'AMD64') { throw "asterism needs an x86-64 CPU, this is $env:PROCESSOR_ARCHITECTURE" }

$tmp = Join-Path ([IO.Path]::GetTempPath()) "asterism-install-$PID"
New-Item -ItemType Directory -Force $tmp | Out-Null
try {
    Write-Host 'install: downloading the program'
    curl.exe -fL --progress-bar -o "$tmp\$file" "$url/$file"
    if ($LASTEXITCODE) { throw "the download of $file failed" }
    curl.exe -fsSL -o "$tmp\SHA256SUMS" "$url/SHA256SUMS"
    if ($LASTEXITCODE) { throw 'the download of SHA256SUMS failed' }
    $want = (Select-String -Path "$tmp\SHA256SUMS" -Pattern " $([regex]::Escape($file))$").Line.Split(' ')[0]
    if ((Get-FileHash "$tmp\$file" -Algorithm SHA256).Hash -ne $want) { throw "$file does not match its checksum" }

    Expand-Archive "$tmp\$file" -DestinationPath $tmp -Force
    New-Item -ItemType Directory -Force $dir | Out-Null
    Copy-Item "$tmp\asterism\*" $dir -Recurse -Force
} finally {
    Remove-Item $tmp -Recurse -Force -ErrorAction SilentlyContinue
}
Write-Host "install: the program is in $dir"

if ($env:ASTERISM_NO_MODEL -ne '1') {
    & "$dir\asterism.exe" download
    if ($LASTEXITCODE) { throw 'the model is not complete: run this again to go on' }
}

Write-Host ''
Write-Host "Start it with:  $dir\start.cmd"
Write-Host 'Then open:      http://127.0.0.1:8080'
