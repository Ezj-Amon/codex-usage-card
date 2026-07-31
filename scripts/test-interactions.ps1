param(
    [string]$ExePath = (Join-Path (Split-Path -Parent $PSScriptRoot) 'dist\CodexUsageCard.exe')
)

$ErrorActionPreference = 'Stop'

if (-not (Test-Path -LiteralPath $ExePath)) { throw "Executable not found: $ExePath" }
if (Get-Process -Name 'CodexUsageCard' -ErrorAction SilentlyContinue) {
    throw 'Close the running CodexUsageCard instance before running interaction tests.'
}

Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

public sealed class CardMotionSample {
    public int Changes;
    public double DurationMs;
    public double MaxGapMs;
    public int MaxStep;
    public int StartX;
    public int StartY;
    public int EndX;
    public int EndY;
}

public static class CardInteractionNative {
    [StructLayout(LayoutKind.Sequential)]
    public struct RECT { public int Left, Top, Right, Bottom; }

    private delegate bool EnumWindowsProc(IntPtr window, IntPtr parameter);

    [DllImport("user32.dll")]
    public static extern bool PostMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern IntPtr SendMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern bool GetWindowRect(IntPtr window, out RECT rect);

    [DllImport("user32.dll")]
    public static extern bool IsWindow(IntPtr window);

    [DllImport("user32.dll")]
    private static extern bool EnumWindows(EnumWindowsProc callback, IntPtr parameter);

    [DllImport("user32.dll")]
    private static extern uint GetWindowThreadProcessId(IntPtr window, out uint processId);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetClassName(IntPtr window, StringBuilder className, int maximum);

    [DllImport("user32.dll")]
    public static extern bool SetCursorPos(int x, int y);

    [DllImport("user32.dll")]
    public static extern int GetSystemMetrics(int index);

    [DllImport("user32.dll")]
    private static extern void mouse_event(uint flags, uint dx, uint dy, uint data, UIntPtr extraInfo);

    [DllImport("user32.dll")]
    private static extern void keybd_event(byte virtualKey, byte scanCode, uint flags, UIntPtr extraInfo);

    [DllImport("winmm.dll")]
    private static extern uint timeBeginPeriod(uint period);

    [DllImport("winmm.dll")]
    private static extern uint timeEndPeriod(uint period);

    public static CardMotionSample SampleMotion(IntPtr window, uint message, int sampleMs) {
        var times = new List<double>();
        var xs = new List<int>();
        var ys = new List<int>();
        RECT rect;
        GetWindowRect(window, out rect);
        int lastX = rect.Left, lastY = rect.Top;
        times.Add(0); xs.Add(lastX); ys.Add(lastY);
        timeBeginPeriod(1);
        try {
            var watch = Stopwatch.StartNew();
            SendMessage(window, message, IntPtr.Zero, IntPtr.Zero);
            while (watch.Elapsed.TotalMilliseconds < sampleMs) {
                Thread.Sleep(4);
                double elapsed = watch.Elapsed.TotalMilliseconds;
                GetWindowRect(window, out rect);
                if (rect.Left != lastX || rect.Top != lastY) {
                    times.Add(elapsed); xs.Add(rect.Left); ys.Add(rect.Top);
                    lastX = rect.Left; lastY = rect.Top;
                }
            }
        } finally {
            timeEndPeriod(1);
        }

        double maxGap = 0;
        int maxStep = 0;
        for (int index = 1; index < times.Count; ++index) {
            maxGap = Math.Max(maxGap, times[index] - times[index - 1]);
            maxStep = Math.Max(maxStep, Math.Max(Math.Abs(xs[index] - xs[index - 1]),
                                                Math.Abs(ys[index] - ys[index - 1])));
        }
        return new CardMotionSample {
            Changes = times.Count,
            DurationMs = times[times.Count - 1],
            MaxGapMs = maxGap,
            MaxStep = maxStep,
            StartX = xs[0], StartY = ys[0],
            EndX = xs[xs.Count - 1], EndY = ys[ys.Count - 1]
        };
    }

    public static bool HasPopupMenu(uint expectedProcessId) {
        bool found = false;
        EnumWindows(delegate(IntPtr window, IntPtr parameter) {
            uint processId;
            GetWindowThreadProcessId(window, out processId);
            if (processId != expectedProcessId) return true;
            var className = new StringBuilder(64);
            GetClassName(window, className, className.Capacity);
            if (className.ToString() == "#32768") { found = true; return false; }
            return true;
        }, IntPtr.Zero);
        return found;
    }

    public static void PressEscape() {
        const byte escape = 0x1B;
        keybd_event(escape, 0, 0, UIntPtr.Zero);
        keybd_event(escape, 0, 2, UIntPtr.Zero);
    }

    public static void LeftClick(int x, int y) {
        SetCursorPos(x, y);
        mouse_event(0x0002, 0, 0, 0, UIntPtr.Zero);
        mouse_event(0x0004, 0, 0, 0, UIntPtr.Zero);
    }

    public static void RightClick(int x, int y) {
        SetCursorPos(x, y);
        mouse_event(0x0008, 0, 0, 0, UIntPtr.Zero);
        mouse_event(0x0010, 0, 0, 0, UIntPtr.Zero);
    }
}
'@

$CollapseMessage = [uint32](0x8000 + 20)
$ExpandMessage = [uint32](0x8000 + 21)
$TrayMessage = [uint32](0x8000 + 1)
$RightButtonUp = [uint32]0x0205

function Start-TestCard([string]$Edge) {
    $env:CODEX_CARD_TEST_DOCK = $Edge
    $env:CODEX_CARD_TEST_NO_REFRESH = '1'
    try {
        $process = Start-Process -FilePath $ExePath -PassThru
    } finally {
        Remove-Item Env:CODEX_CARD_TEST_DOCK -ErrorAction SilentlyContinue
        Remove-Item Env:CODEX_CARD_TEST_NO_REFRESH -ErrorAction SilentlyContinue
    }
    $deadline = [Diagnostics.Stopwatch]::StartNew()
    do {
        Start-Sleep -Milliseconds 20
        $process.Refresh()
    } while (-not $process.HasExited -and $process.MainWindowHandle -eq 0 -and $deadline.ElapsedMilliseconds -lt 3000)
    if ($process.HasExited -or $process.MainWindowHandle -eq 0) {
        if (-not $process.HasExited) { Stop-Process -Id $process.Id -Force }
        throw "The test window did not start for dock edge '$Edge'."
    }
    Start-Sleep -Milliseconds 250
    return $process
}

function Stop-TestCard($Process) {
    if ($Process -and -not $Process.HasExited) { Stop-Process -Id $Process.Id -Force }
    Start-Sleep -Milliseconds 100
}

function Assert-Condition([bool]$Condition, [string]$Message) {
    if (-not $Condition) { throw $Message }
}

function Move-CursorOutside([IntPtr]$Window) {
    $rect = New-Object CardInteractionNative+RECT
    [CardInteractionNative]::GetWindowRect($Window, [ref]$rect) | Out-Null
    $screenWidth = [CardInteractionNative]::GetSystemMetrics(0)
    $screenHeight = [CardInteractionNative]::GetSystemMetrics(1)
    $points = @(
        [PSCustomObject]@{ X = 10; Y = 10 },
        [PSCustomObject]@{ X = $screenWidth - 10; Y = $screenHeight - 10 },
        [PSCustomObject]@{ X = $screenWidth / 2; Y = $screenHeight / 2 }
    )
    foreach ($point in $points) {
        if ($point.X -lt $rect.Left -or $point.X -ge $rect.Right -or $point.Y -lt $rect.Top -or $point.Y -ge $rect.Bottom) {
            [CardInteractionNative]::SetCursorPos([int]$point.X, [int]$point.Y) | Out-Null
            Start-Sleep -Milliseconds 30
            return
        }
    }
    throw 'Could not place the cursor outside the test card.'
}

function Wait-PopupState([uint32]$ProcessId, [bool]$Expected, [int]$TimeoutMs = 500) {
    $watch = [Diagnostics.Stopwatch]::StartNew()
    do {
        if ([CardInteractionNative]::HasPopupMenu($ProcessId) -eq $Expected) { return $true }
        Start-Sleep -Milliseconds 10
    } while ($watch.ElapsedMilliseconds -lt $TimeoutMs)
    return $false
}

function Test-MotionEdge([string]$Edge) {
    $process = Start-TestCard $Edge
    try {
        $window = [IntPtr]$process.MainWindowHandle
        Move-CursorOutside $window
        $collapse = [CardInteractionNative]::SampleMotion($window, $CollapseMessage, 340)
        $expand = [CardInteractionNative]::SampleMotion($window, $ExpandMessage, 340)

        [CardInteractionNative]::SendMessage($window, $CollapseMessage, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
        Start-Sleep -Milliseconds 80
        $reverse = [CardInteractionNative]::SampleMotion($window, $ExpandMessage, 340)

        Write-Host ("{0} samples: collapse={1}/{8:N1}ms ({2},{3} -> {4},{5}); expand={6}/{9:N1}ms ({11},{12} -> {13},{14}); reverse={7}/{10:N1}ms" -f
            $Edge, $collapse.Changes, $collapse.StartX, $collapse.StartY, $collapse.EndX, $collapse.EndY,
            $expand.Changes, $reverse.Changes, $collapse.MaxGapMs, $expand.MaxGapMs, $reverse.MaxGapMs,
            $expand.StartX, $expand.StartY, $expand.EndX, $expand.EndY)

        foreach ($sample in @($collapse, $expand, $reverse)) {
            Assert-Condition ($sample.Changes -ge 8) "$Edge animation produced only $($sample.Changes) positions."
            Assert-Condition ($sample.MaxGapMs -le 80) "$Edge animation had a $([math]::Round($sample.MaxGapMs, 1)) ms frame gap."
        }
        $distance = if ($Edge -eq 'top') {
            [math]::Abs($collapse.EndY - $collapse.StartY)
        } else {
            [math]::Abs($collapse.EndX - $collapse.StartX)
        }
        Assert-Condition ($distance -ge 100) "$Edge collapse did not travel far enough to validate animation."

        [PSCustomObject]@{
            Edge = $Edge
            CollapsePositions = $collapse.Changes
            ExpandPositions = $expand.Changes
            ReversePositions = $reverse.Changes
            MaxFrameGapMs = [math]::Round((@($collapse.MaxGapMs, $expand.MaxGapMs, $reverse.MaxGapMs) | Measure-Object -Maximum).Maximum, 1)
            MaxPixelStep = (@($collapse.MaxStep, $expand.MaxStep, $reverse.MaxStep) | Measure-Object -Maximum).Maximum
        }
    } finally {
        Stop-TestCard $process
    }
}

function Test-MenuCancellation {
    $process = Start-TestCard 'right'
    try {
        $window = [IntPtr]$process.MainWindowHandle
        $rect = New-Object CardInteractionNative+RECT
        [CardInteractionNative]::GetWindowRect($window, [ref]$rect) | Out-Null
        [CardInteractionNative]::RightClick($rect.Left + 40, $rect.Top + 40)
        Assert-Condition (Wait-PopupState $process.Id $true) 'Card context menu did not open.'
        [CardInteractionNative]::PressEscape()
        Assert-Condition (Wait-PopupState $process.Id $false) 'Card context menu did not close after Escape.'

        [CardInteractionNative]::SetCursorPos(40, 40) | Out-Null
        [CardInteractionNative]::PostMessage($window, $TrayMessage, [IntPtr]::Zero, [IntPtr]$RightButtonUp) | Out-Null
        Assert-Condition (Wait-PopupState $process.Id $true) 'Tray context menu did not open.'
        [CardInteractionNative]::LeftClick(500, 500)
        Assert-Condition (Wait-PopupState $process.Id $false) 'Tray context menu did not close after an outside click.'
        Assert-Condition ([CardInteractionNative]::IsWindow($window)) 'An empty menu dismissal closed the application.'

        [PSCustomObject]@{
            CardEscapeDismissal = 'Passed'
            TrayOutsideClickDismissal = 'Passed'
            EmptyCommandSideEffects = 'None'
        }
    } finally {
        Stop-TestCard $process
    }
}

$motionResults = foreach ($edge in @('left', 'right', 'top')) { Test-MotionEdge $edge }
$motionResults | Format-Table -AutoSize
Test-MenuCancellation | Format-List
Write-Host 'All interaction tests passed.'
