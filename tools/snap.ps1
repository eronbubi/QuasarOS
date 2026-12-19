# Runs QuasarOS with a self-snapshot and optionally crops/enlarges a region (developer tool).
param(
    [string[]]$Args2 = @('--lab'),
    [string]$Out = "$PSScriptRoot\..\build\snap.png",
    [int[]]$Crop = @(),          # x,y,w,h
    [int]$Zoom = 2,
    [double]$Delay = 2.5
)
$exe = Join-Path $PSScriptRoot '..\build\QuasarOS.exe'
$full = [IO.Path]::GetFullPath($Out)
Remove-Item $full -ErrorAction SilentlyContinue
$argList = @($Args2) + @('--snapshot', $full, '--snapshot-delay', "$Delay", '--exit-after-snapshot')
$p = Start-Process $exe -ArgumentList $argList -PassThru
if (-not $p.WaitForExit(30000)) { $p.Kill(); Write-Output 'killed (timeout)' }
if (-not (Test-Path $full)) { Write-Output 'no snapshot'; exit 1 }
if ($Crop.Count -eq 4) {
    Add-Type -AssemblyName System.Drawing
    $src = [System.Drawing.Bitmap]::FromFile($full)
    $r = New-Object System.Drawing.Rectangle $Crop[0], $Crop[1], $Crop[2], $Crop[3]
    $dst = New-Object System.Drawing.Bitmap ($Crop[2] * $Zoom), ($Crop[3] * $Zoom)
    $gr = [System.Drawing.Graphics]::FromImage($dst)
    $gr.InterpolationMode = 'NearestNeighbor'
    $gr.DrawImage($src, (New-Object System.Drawing.Rectangle 0, 0, $dst.Width, $dst.Height), $r, [System.Drawing.GraphicsUnit]::Pixel)
    $src.Dispose()
    $cropPath = [IO.Path]::ChangeExtension($full, '.crop.png')
    $dst.Save($cropPath)
    $gr.Dispose(); $dst.Dispose()
    Write-Output $cropPath
} else { Write-Output $full }
