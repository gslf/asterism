param([string]$ProgressName)
$ErrorActionPreference = 'Stop'
$meter = Join-Path $PSScriptRoot "$ProgressName.curl"
$root = Join-Path $env:LOCALAPPDATA 'asterism\runtimes'
$dest = Join-Path $root 'ollama-0.40.25'
if (Test-Path -LiteralPath "$dest\ollama.exe") { exit 0 }
if ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64') {
    $arch = 'arm64'
    $hash = '52b7b14809a96b14f982600a73dac4d23b9d53bdda49ead6018ea0fdb8570d3a'
} else {
    $arch = 'amd64'
    $hash = '200af8fb0c11526e1f35fff6302edd18908e571da77d30a228eeed49a73b0ec1'
}
$tmp = Join-Path $root ([guid]::NewGuid().ToString())
New-Item -ItemType Directory -Force -Path "$tmp\unpack" | Out-Null
try {
    $url = "https://github.com/ollama/ollama/releases/download/v0.40.25/ollama-windows-$arch.zip"
    curl.exe -q --proto '=https' --proto-redir '=https' -fL --retry 3 --progress-bar --stderr $meter -o "$tmp\ollama.zip" $url
    Remove-Item -LiteralPath $meter -Force -ErrorAction SilentlyContinue
    if ($LASTEXITCODE -ne 0 -or (Get-FileHash -LiteralPath "$tmp\ollama.zip" -Algorithm SHA256).Hash -ne $hash) {
        throw 'Ollama download or checksum failed'
    }
    tar.exe -xf "$tmp\ollama.zip" -C "$tmp\unpack"
    if ($LASTEXITCODE -ne 0 -or !(Test-Path -LiteralPath "$tmp\unpack\ollama.exe")) { throw 'Ollama extraction failed' }
    Move-Item -LiteralPath "$tmp\unpack" -Destination $dest
} finally {
    Remove-Item -LiteralPath $meter -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $tmp -Recurse -Force
}
