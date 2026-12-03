# Runs the game for a few seconds through game\Multispy.exe (or DATA\spy32.exe directly with -Direct), takes screenshots,
# lists the process windows (catches message boxes), closes it and prints any crash and the wrapper log.
# Usage: pwsh -File tools/run_test.ps1 [-Seconds 20] [-Shots "5 10 15"] [-FrameShots 3] [-Front] [-Direct]
# -Front: bring the game window to the foreground once it appears (the game idles while inactive).
# -FrameShots n: our ddraw.dll saves the frame it shows every n seconds in game\shots (works when covered).
# -Clicks "14:330,77 30:100,200": left clicks at seconds:x,y of the 640x480 stage.
# -Keys "10:altenter 15:alttab 20:front 25:esc": key presses (altenter, alttab, esc, space, enter) or `front`
# (give the game the foreground again) at those seconds.
# -GameDir path: the game folder to run (default game\, e.g. "dist\Multispy").
# -Direct: runs DATA\spy32.exe without the launcher. -Unscaled: clicks for the original unscaled stage (no msvfw32.dll).
param([int]$Seconds = 20, [string]$Shots = "5 10 15", [int]$FrameShots = 0, [string]$Clicks = "", [string]$Keys = "", [switch]$Front, [switch]$Direct, [switch]$Unscaled, [string]$GameDir = "", [int]$LogLevel = 2)
$Exe = "spy32.exe"

$root = Split-Path -Parent $PSScriptRoot
$game = if ($GameDir) { (Resolve-Path $GameDir).Path } else { Join-Path $root "game" }
$out = Join-Path $root "logs"
New-Item -ItemType Directory -Force $out | Out-Null

Add-Type -AssemblyName System.Drawing, System.Windows.Forms
Add-Type @"
using System; using System.Text; using System.Runtime.InteropServices; using System.Collections.Generic;
public static class W {
  delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32")] static extern bool EnumWindows(EnumProc f, IntPtr l);
  [DllImport("user32")] static extern bool EnumChildWindows(IntPtr p, EnumProc f, IntPtr l);
  [DllImport("user32")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32", CharSet = CharSet.Unicode)] static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
  [DllImport("user32", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr h, StringBuilder s, int n);
  [DllImport("user32")] static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32")] static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32")] static extern IntPtr GetForegroundWindow();
  public static bool IsFront(uint pid) { uint p; GetWindowThreadProcessId(GetForegroundWindow(), out p); return p == pid; }
  [DllImport("user32")] static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32")] static extern void keybd_event(byte vk, byte sc, uint f, UIntPtr x);
  // a synthetic Alt press lets a background process hand the foreground to another window
  public static void Front(uint pid) {
    foreach (var h in Handles(pid)) { keybd_event(0x12, 0, 0, UIntPtr.Zero); keybd_event(0x12, 0, 2, UIntPtr.Zero); SetForegroundWindow(h); }
  }
  public static void Key(string k) {
    byte vk = k == "esc" ? (byte)0x1B : k == "space" ? (byte)0x20 : k == "alttab" ? (byte)0x09 : (byte)0x0D;
    bool alt = k.StartsWith("alt");
    if (alt) keybd_event(0x12, 0x38, 0, UIntPtr.Zero);
    keybd_event(vk, 0, 0, UIntPtr.Zero); System.Threading.Thread.Sleep(60); keybd_event(vk, 0, 2, UIntPtr.Zero);
    if (alt) { System.Threading.Thread.Sleep(60); keybd_event(0x12, 0x38, 2, UIntPtr.Zero); }
  }
  [DllImport("user32")] static extern bool SetCursorPos(int x, int y);
  [DllImport("user32")] static extern void mouse_event(uint f, int dx, int dy, uint data, UIntPtr x);
  // left click at a point of the 640x480 picture, shown with its aspect kept in the middle of the w x h screen
  public static void Click(int x, int y, int w, int h, bool unscaled) {
    double k = unscaled ? 1 : Math.Min(w / 640.0, h / 480.0);
    SetCursorPos((int)((w - 640 * k) / 2 + (x + 0.5) * k), (int)((h - 480 * k) / 2 + (y + 0.5) * k));
    System.Threading.Thread.Sleep(100);
    mouse_event(2, 0, 0, 0, UIntPtr.Zero); System.Threading.Thread.Sleep(80); mouse_event(4, 0, 0, 0, UIntPtr.Zero);
  }
  [DllImport("user32")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint f);
  public static List<IntPtr> Handles(uint pid) {
    var res = new List<IntPtr>();
    EnumWindows((h, l) => { uint p; GetWindowThreadProcessId(h, out p); if (p == pid && IsWindowVisible(h)) res.Add(h); return true; }, IntPtr.Zero);
    return res;
  }
  public static int[] Rect(IntPtr h) { RECT r; GetWindowRect(h, out r); return new[] { r.L, r.T, r.R - r.L, r.B - r.T }; }
  public struct RECT { public int L, T, R, B; }
  static string Txt(IntPtr h) { var s = new StringBuilder(512); GetWindowText(h, s, 512); return s.ToString(); }
  static string Cls(IntPtr h) { var s = new StringBuilder(256); GetClassName(h, s, 256); return s.ToString(); }
  public static List<string> List(uint pid) {
    var res = new List<string>();
    EnumWindows((h, l) => {
      uint p; GetWindowThreadProcessId(h, out p);
      if (p == pid && IsWindowVisible(h)) {
        RECT r; GetWindowRect(h, out r);
        res.Add(string.Format("[{0}] '{1}' {2}x{3} at {4},{5}", Cls(h), Txt(h), r.R - r.L, r.B - r.T, r.L, r.T));
        EnumChildWindows(h, (c, l2) => { var t = Txt(c); if (t.Length > 0) res.Add("    child [" + Cls(c) + "] '" + t + "'"); return true; }, IntPtr.Zero);
      }
      return true; }, IntPtr.Zero);
    return res;
  }
}
"@

if (Get-Process spy32 -ErrorAction SilentlyContinue) { "spy32.exe is already running (the user may be playing): not starting"; exit 1 }
$env:MSW_LOG_LEVEL = $LogLevel
if ($FrameShots) { $env:MSW_SHOTS = $FrameShots; Remove-Item (Join-Path $game "shots") -Recurse -ErrorAction SilentlyContinue }
$t0 = Get-Date
if ($Direct) { $p = Start-Process -FilePath (Join-Path $game "DATA\$Exe") -WorkingDirectory (Join-Path $game "DATA") -PassThru }
else {
    # not Start-Process -Wait: it would wait for spy32.exe too
    (Start-Process -FilePath (Join-Path $game "Multispy.exe") -WorkingDirectory $game -PassThru).WaitForExit()
    $p = Get-Process spy32 -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $p) { "Multispy.exe did not start spy32.exe"; exit 1 }
}
if ($Front) {
    for ($i = 0; $i -lt 40 -and -not $p.HasExited -and [W]::Handles([uint32]$p.Id).Count -eq 0; $i++) { Start-Sleep -Milliseconds 100 }
    Start-Sleep -Milliseconds 300; [W]::Front([uint32]$p.Id)
}
# one timeline of screenshots (seconds) and clicks (seconds:x,y)
$events = @($Shots -split "[, ]+" | Where-Object { $_ } | ForEach-Object { [pscustomobject]@{ At = [double]$_; Click = $null } })
$events += @($Keys -split " +" | Where-Object { $_ } | ForEach-Object { $t, $k = $_ -split ":"; [pscustomobject]@{ At = [double]$t; Click = $null; Key = $k } })
$events += @($Clicks -split " +" | Where-Object { $_ } | ForEach-Object { $t, $xy = $_ -split ":"; [pscustomobject]@{ At = [double]$t; Click = $xy } })
foreach ($e in ($events | Sort-Object At)) {
    $at = $e.At
    $left = $at * 1000 - ((Get-Date) - $t0).TotalMilliseconds
    if ($left -gt 0 -and $p.WaitForExit([int]$left)) { break }
    if ($e.Key -eq "front") { [W]::Front([uint32]$p.Id); "front at $at s"; continue }
    if ($e.Key) { [W]::Key($e.Key); "key $($e.Key) at $at s"; continue }
    if ($e.Click) {
        $x, $y = $e.Click -split ","; $b = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
        [W]::Click([int]$x, [int]$y, $b.Width, $b.Height, [bool]$Unscaled) # -Unscaled: the original 640x480 stage in the middle
        "click $($e.Click) at $at s"; continue
    }
    $b = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
    $bmp = New-Object System.Drawing.Bitmap $b.Width, $b.Height
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.CopyFromScreen($b.Location, [System.Drawing.Point]::Empty, $b.Size)
    $shot = Join-Path $out "shot_$at.png"
    $bmp.Save($shot); $g.Dispose(); $bmp.Dispose()
    "screenshot $shot (screen $($b.Width)x$($b.Height))"
    [W]::List($p.Id) | ForEach-Object { "  window $_" }
    $i = 0
    foreach ($h in [W]::Handles([uint32]$p.Id)) {   # PrintWindow works when the window is covered
        $r = [W]::Rect($h); if ($r[2] -le 0 -or $r[3] -le 0) { continue }
        $wb = New-Object System.Drawing.Bitmap $r[2], $r[3]; $wg = [System.Drawing.Graphics]::FromImage($wb)
        $dc = $wg.GetHdc(); [W]::PrintWindow($h, $dc, 2) | Out-Null; $wg.ReleaseHdc($dc)
        $wb.Save((Join-Path $out "win_${at}_$i.png")); $wg.Dispose(); $wb.Dispose(); $i++
    }
    "  game window in front: $([W]::IsFront([uint32]$p.Id))"
}
$p.WaitForExit([Math]::Max(0, $Seconds * 1000 - ((Get-Date) - $t0).TotalMilliseconds)) | Out-Null
if ($p.HasExited) { "game exited after {0:n1}s with code 0x{1:X8}" -f ((Get-Date) - $t0).TotalSeconds, $p.ExitCode }
else { $p.Refresh(); "game still running after $Seconds s ({0:n1} s of CPU): closing it" -f $p.TotalProcessorTime.TotalSeconds; Stop-Process -Id $p.Id -Force }
Start-Sleep -Seconds 2
Get-WinEvent -FilterHashtable @{ LogName = 'Application'; Id = 1000; StartTime = $t0 } -ErrorAction SilentlyContinue |
    Where-Object { $_.Message -match [regex]::Escape($Exe) } | ForEach-Object { "WER: " + (($_.Message -split "`n")[0..4] -join " | ") }
$log = Join-Path $game "multispy_log.txt"
if (Test-Path $log) { "---- multispy_log.txt"; Get-Content $log -TotalCount 80 }
