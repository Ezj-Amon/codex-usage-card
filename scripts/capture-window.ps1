param(
    [string]$OutputPath = (Join-Path (Split-Path -Parent $PSScriptRoot) 'captures\implementation.png')
)

$ErrorActionPreference = 'Stop'
$ProjectRoot = Split-Path -Parent $PSScriptRoot
$Exe = Join-Path $ProjectRoot 'dist\CodexUsageCard.exe'
if (-not (Test-Path -LiteralPath $Exe)) { throw 'Build the application first.' }
if (Get-Process -Name 'CodexUsageCard' -ErrorAction SilentlyContinue) {
    throw 'Close the running CodexUsageCard instance before capturing.'
}

$absoluteOutput = [System.IO.Path]::GetFullPath($OutputPath)
$directory = Split-Path -Parent $absoluteOutput
New-Item -ItemType Directory -Force -Path $directory | Out-Null
if (Test-Path -LiteralPath $absoluteOutput) { Remove-Item -LiteralPath $absoluteOutput -Force }

$env:CODEX_CARD_CAPTURE = $absoluteOutput
$env:CODEX_CARD_CAPTURE_AFTER_DATA = '1'
$env:CODEX_CARD_EXIT_AFTER_CAPTURE = '1'
try {
    $process = Start-Process -FilePath $Exe -PassThru -WindowStyle Hidden
} finally {
    Remove-Item Env:CODEX_CARD_CAPTURE -ErrorAction SilentlyContinue
    Remove-Item Env:CODEX_CARD_CAPTURE_AFTER_DATA -ErrorAction SilentlyContinue
    Remove-Item Env:CODEX_CARD_EXIT_AFTER_CAPTURE -ErrorAction SilentlyContinue
}

try {
    $deadline = (Get-Date).AddSeconds(10)
    while (-not (Test-Path -LiteralPath $absoluteOutput) -and (Get-Date) -lt $deadline -and -not $process.HasExited) {
        Start-Sleep -Milliseconds 100
    }
    if (-not (Test-Path -LiteralPath $absoluteOutput)) { throw 'The native renderer did not produce a capture.' }
    Write-Output $absoluteOutput
} finally {
    if (-not $process.HasExited) { $process.WaitForExit(5000) | Out-Null }
    if (-not $process.HasExited) { Stop-Process -Id $process.Id -Force }
}
