param(
    [int]$WarmupSeconds = 60,
    [int]$Samples = 15
)

$ErrorActionPreference = 'Stop'
$ProjectRoot = Split-Path -Parent $PSScriptRoot
$Exe = Join-Path $ProjectRoot 'dist\CodexUsageCard.exe'
if (-not (Test-Path -LiteralPath $Exe)) { throw 'Build the application first.' }

$existing = Get-Process -Name 'CodexUsageCard' -ErrorAction SilentlyContinue
if ($existing) { throw 'Close the existing CodexUsageCard process before measuring.' }

$process = Start-Process -FilePath $Exe -PassThru -WindowStyle Hidden
try {
    Start-Sleep -Seconds $WarmupSeconds
    $workingSets = @()
    $privateBytes = @()
    $process.Refresh()
    $startCpu = $process.TotalProcessorTime.TotalSeconds
    $started = Get-Date
    for ($i = 0; $i -lt $Samples; $i++) {
        $process.Refresh()
        $workingSets += $process.WorkingSet64
        $privateBytes += $process.PrivateMemorySize64
        Start-Sleep -Seconds 1
    }
    $process.Refresh()
    $elapsed = ((Get-Date) - $started).TotalSeconds
    $cpuPercent = (($process.TotalProcessorTime.TotalSeconds - $startCpu) / $elapsed) * 100
    [PSCustomObject]@{
        Samples = $Samples
        WorkingSetMedianMB = [math]::Round(($workingSets | Sort-Object)[[int]($workingSets.Count / 2)] / 1MB, 2)
        WorkingSetMaxMB = [math]::Round(($workingSets | Measure-Object -Maximum).Maximum / 1MB, 2)
        PrivateBytesMedianMB = [math]::Round(($privateBytes | Sort-Object)[[int]($privateBytes.Count / 2)] / 1MB, 2)
        AverageCpuPercent = [math]::Round($cpuPercent, 3)
        ExeSizeMB = [math]::Round((Get-Item -LiteralPath $Exe).Length / 1MB, 2)
    } | Format-List
} finally {
    if (-not $process.HasExited) { Stop-Process -Id $process.Id -Force }
}
