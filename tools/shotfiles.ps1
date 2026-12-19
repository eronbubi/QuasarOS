# Starts QuasarFiles, puts it on top for a moment, captures it and closes it again (developer tool).
param([string[]]$Args2 = @(), [string]$Out = "$PSScriptRoot\..\build\files.png", [double]$Delay = 1.6)
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System; using System.Runtime.InteropServices; using System.Text;
public static class FW {
  public delegate bool EnumProc(IntPtr h, IntPtr p);
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc f, IntPtr p);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetClassName(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr a, int x, int y, int cx, int cy, uint f);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  public static IntPtr Find(uint pid) {
    IntPtr found = IntPtr.Zero;
    EnumWindows((h,p)=>{ uint wp; GetWindowThreadProcessId(h, out wp); var sb=new StringBuilder(64); GetClassName(h,sb,64);
      if (wp==pid && sb.ToString()=="QuasarFilesWindow" && IsWindowVisible(h)) { found=h; return false; } return true; }, IntPtr.Zero);
    return found;
  }
}
"@
[FW]::SetProcessDPIAware() | Out-Null
$exe = Join-Path $PSScriptRoot '..\files\target\release\QuasarFiles.exe'
$p = if ($Args2.Count) { Start-Process $exe -ArgumentList $Args2 -PassThru } else { Start-Process $exe -PassThru }
$h = [IntPtr]::Zero
for ($i = 0; $i -lt 50 -and $h -eq [IntPtr]::Zero; $i++) { Start-Sleep -Milliseconds 100; $h = [FW]::Find([uint32]$p.Id) }
if ($h -eq [IntPtr]::Zero) { 'no window'; exit 1 }
[FW]::SetWindowPos($h, [IntPtr](-1), 200, 120, 1120, 700, 0x0040) | Out-Null
Start-Sleep -Milliseconds ([int]($Delay * 1000))
$bmp = New-Object System.Drawing.Bitmap 1120, 700
$gr = [System.Drawing.Graphics]::FromImage($bmp)
$gr.CopyFromScreen(200, 120, 0, 0, $bmp.Size)
$full = [IO.Path]::GetFullPath($Out)
$bmp.Save($full); $gr.Dispose(); $bmp.Dispose()
[FW]::PostMessage($h, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
$full
