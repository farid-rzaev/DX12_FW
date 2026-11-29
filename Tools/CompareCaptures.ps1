<#
.SYNOPSIS
    Compares two folders of capture PNGs (see CaptureSamples.ps1) pixel by pixel.

.DESCRIPTION
    For every PNG in -Baseline: reads the same-named PNG from -Current and prints size, share of changed
    pixels, number of pixels whose largest RGB channel difference exceeds -MaxChannelDiff, the largest
    channel difference and the mean channel difference (0..255). Alpha is ignored.
    PASS if that pixel count is <= the allowed budget: -MaxPixelsOver, or the entry for that name in
    -PixelBudget. A missing file, an unreadable file or a different size is FAIL.
    Exit code 1 if any FAIL, otherwise 0.

.EXAMPLE
    .\Tools\CompareCaptures.ps1 -Baseline _Output\Captures\FXC_Debug -Current _Output\Captures\DXC_Debug `
        -PixelBudget @{ '08_PBR_CookTorrance_SSAO' = 20 }
#>
param(
    [Parameter(Mandatory = $true)][string]$Baseline,
    [Parameter(Mandatory = $true)][string]$Current,
    [int]$MaxChannelDiff = 1,
    [int]$MaxPixelsOver = 0,
    [hashtable]$PixelBudget = @{}
)

$ErrorActionPreference = 'Stop'

Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System;
using System.Drawing;
using System.Drawing.Imaging;
using System.Runtime.InteropServices;

public class CaptureDiffResult
{
    public int Width, Height;
    public bool SizeMatches;
    public long Changed, Over, Total;
    public int Max;
    public double Mean;
}

public static class CaptureDiff
{
    static byte[] Load(string path, out int w, out int h)
    {
        using (var bmp = new Bitmap(path))
        {
            w = bmp.Width; h = bmp.Height;
            var data = bmp.LockBits(new Rectangle(0, 0, w, h), ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
            try
            {
                // Copy row by row: Stride may include padding, and may be negative for bottom-up bitmaps.
                var bytes = new byte[w * h * 4];
                for (int y = 0; y < h; y++)
                    Marshal.Copy(IntPtr.Add(data.Scan0, y * data.Stride), bytes, y * w * 4, w * 4);
                return bytes;
            }
            finally { bmp.UnlockBits(data); }
        }
    }

    public static CaptureDiffResult Compare(string a, string b, int threshold)
    {
        int wa, ha, wb, hb;
        byte[] pa = Load(a, out wa, out ha);
        byte[] pb = Load(b, out wb, out hb);
        var r = new CaptureDiffResult { Width = wa, Height = ha };
        if (wa != wb || ha != hb) { r.SizeMatches = false; r.Width = wb; r.Height = hb; return r; }
        r.SizeMatches = true;
        r.Total = (long)wa * ha;
        long sum = 0;
        for (long i = 0; i < r.Total; i++)
        {
            int m = 0;
            for (int c = 0; c < 3; c++) // B, G, R - alpha ignored
            {
                int d = Math.Abs(pa[i * 4 + c] - pb[i * 4 + c]);
                sum += d;
                if (d > m) m = d;
            }
            if (m > 0) r.Changed++;
            if (m > threshold) r.Over++;
            if (m > r.Max) r.Max = m;
        }
        r.Mean = sum / (r.Total * 3.0);
        return r;
    }
}
'@

foreach ($d in @($Baseline, $Current)) {
    if (-not (Test-Path -LiteralPath $d -PathType Container)) { throw "Folder not found: $d" }
}
$Baseline = (Resolve-Path -LiteralPath $Baseline).Path
$Current  = (Resolve-Path -LiteralPath $Current).Path

$files = Get-ChildItem -LiteralPath $Baseline -Filter *.png | Sort-Object Name
if (-not $files) { Write-Host "No PNG files in baseline folder $Baseline"; exit 1 }

Write-Host ("{0,-44} {1,-10} {2,9} {3,10} {4,5} {5,9}  {6}" -f 'Name', 'Size', 'Changed%', ">$MaxChannelDiff px", 'Max', 'Mean', 'Result')
$failures = 0
foreach ($f in $files) {
    $name = $f.BaseName
    $cur  = Join-Path $Current $f.Name
    if (-not (Test-Path -LiteralPath $cur)) {
        Write-Host ("{0,-44} missing in current folder  FAIL" -f $name) -ForegroundColor Red
        $failures++
        continue
    }
    try {
        $r = [CaptureDiff]::Compare($f.FullName, $cur, $MaxChannelDiff)
    } catch {
        Write-Host ("{0,-44} unreadable image ({1})  FAIL" -f $name, $_.Exception.Message) -ForegroundColor Red
        $failures++
        continue
    }
    if (-not $r.SizeMatches) {
        Write-Host ("{0,-44} size differs (current {1}x{2})  FAIL" -f $name, $r.Width, $r.Height) -ForegroundColor Red
        $failures++
        continue
    }
    $budget = $MaxPixelsOver
    if ($PixelBudget.ContainsKey($name)) { $budget = [int]$PixelBudget[$name] }
    $pass = $r.Over -le $budget
    if (-not $pass) { $failures++ }
    $line = "{0,-44} {1,-10} {2,9:F4} {3,10} {4,5} {5,9:F5}  {6}" -f $name, "$($r.Width)x$($r.Height)",
        (100.0 * $r.Changed / $r.Total), $r.Over, $r.Max, $r.Mean, $(if ($pass) { "PASS (budget $budget)" } else { "FAIL (budget $budget)" })
    if ($pass) { Write-Host $line } else { Write-Host $line -ForegroundColor Red }
}

Write-Host ""
if ($failures -gt 0) { Write-Host "$failures of $($files.Count) FAILED"; exit 1 }
Write-Host "All $($files.Count) passed"
exit 0
