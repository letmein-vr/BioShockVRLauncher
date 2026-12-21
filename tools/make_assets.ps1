# Builds assets\background.png and assets\app.ico from the BioShock art in Steam's local library cache.
#   powershell -ExecutionPolicy Bypass -File tools\make_assets.ps1
# The art belongs to 2K / Take-Two, so it is not in this repository. A built exe contains it.
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$steam = (Get-ItemProperty 'HKCU:\Software\Valve\Steam').SteamPath
$cache = Join-Path $steam 'appcache\librarycache\409710'
$hero = [Drawing.Image]::FromFile((Get-ChildItem $cache -Recurse -Filter library_hero.jpg | Select-Object -First 1).FullName)
$logo = [Drawing.Image]::FromFile((Get-ChildItem $cache -Recurse -Filter logo.png | Select-Object -First 1).FullName)
$out = Join-Path $PSScriptRoot '..\assets'
New-Item -ItemType Directory -Force $out | Out-Null
function New-Canvas($w, $h) {
    $b = New-Object Drawing.Bitmap $w, $h
    $g = [Drawing.Graphics]::FromImage($b)
    $g.SmoothingMode = 'AntiAlias'; $g.InterpolationMode = 'HighQualityBicubic'; $g.PixelOffsetMode = 'HighQuality'
    $g.TextRenderingHint = 'AntiAliasGridFit'
    $b, $g
}
function Get-Rgba($a, $r, $g, $b) { [Drawing.Color]::FromArgb($a, $r, $g, $b) }
function Add-Fade($g, $rect, $c1, $c2, $angle) {
    $br = New-Object Drawing.Drawing2D.LinearGradientBrush $rect, $c1, $c2, ([single]$angle)
    $br.WrapMode = 'TileFlipXY'
    $g.FillRectangle($br, $rect); $br.Dispose()
}

# ---- background: 1920x1008 = the 1280x672 window at 150% ----
$W = 1920; $H = 1008
$bg, $g = New-Canvas $W $H
$g.Clear((Get-Rgba 255 2 14 20))
# Big Daddy centred in the right half, raised so his lit portholes clear the logo.
$k = 1.626; $x0 = 391; $up = 90
$g.DrawImage($hero, (New-Object Drawing.RectangleF (-$x0 * $k), (-$up), ($hero.Width * $k), ($hero.Height * $k)))
Add-Fade $g (New-Object Drawing.Rectangle 0, 0, 1000, $H) (Get-Rgba 215 1 12 18) (Get-Rgba 0 1 12 18) 0
Add-Fade $g (New-Object Drawing.Rectangle 0, 470, $W, 300) (Get-Rgba 0 1 10 15) (Get-Rgba 238 1 10 15) 90
$g.FillRectangle((New-Object Drawing.SolidBrush (Get-Rgba 238 1 10 15)), 0, 769, $W, ($H - 769))
# "VIRTUAL REALITY" takes the place of the logo's "LEGACY EDITION" line.
$cx = 1398; $lw = 660; $lh = [int]($lw * 212 / 600); $ly = 536
$g.DrawImage($logo, (New-Object Drawing.Rectangle ($cx - $lw / 2), $ly, $lw, $lh), (New-Object Drawing.Rectangle 20, 100, 600, 212), 'Pixel')
$family = if ([Drawing.FontFamily]::Families.Name -contains 'Gill Sans MT') { 'Gill Sans MT' } else { 'Segoe UI' }
$font = New-Object Drawing.Font $family, 25, ([Drawing.FontStyle]::Bold), ([Drawing.GraphicsUnit]::Pixel)
$text = 'VIRTUAL REALITY'; $fmt = [Drawing.StringFormat]::GenericTypographic
$gap = 21; $widths = $text.ToCharArray() | ForEach-Object { if ($_ -eq ' ') { 14 } else { $g.MeasureString([string]$_, $font, 200, $fmt).Width } }
$total = ($widths | Measure-Object -Sum).Sum + $gap * ($text.Length - 1); $x = $cx - $total / 2
for ($i = 0; $i -lt $text.Length; $i++) {
    $s = [string]$text[$i]
    $g.DrawString($s, $font, (New-Object Drawing.SolidBrush (Get-Rgba 170 0 0 0)), ($x + 2), 506, $fmt)
    $g.DrawString($s, $font, (New-Object Drawing.SolidBrush (Get-Rgba 255 232 200 130)), $x, 504, $fmt)
    $x += $widths[$i] + $gap
}
$g.Dispose(); $bg.Save((Join-Path $out 'background.png'), 'Png'); $bg.Dispose()

# ---- icon: his helmet in a brass porthole ----
$master, $g = New-Canvas 256 256
$g.Clear([Drawing.Color]::Transparent)
$clip = New-Object Drawing.Drawing2D.GraphicsPath; $clip.AddEllipse(12, 12, 232, 232)
$g.SetClip($clip)
$g.DrawImage($hero, (New-Object Drawing.Rectangle 12, 12, 232, 232), (New-Object Drawing.Rectangle 945, 0, 590, 590), 'Pixel')
$g.ResetClip()
$ring = New-Object Drawing.Drawing2D.LinearGradientBrush (New-Object Drawing.Rectangle 0, 0, 256, 256), (Get-Rgba 255 240 205 130), (Get-Rgba 255 120 78 30), ([single]60)
$g.DrawEllipse((New-Object Drawing.Pen $ring, 16), 11, 11, 234, 234)
for ($i = 0; $i -lt 8; $i++) {
    $a = [math]::PI * $i / 4 + 0.39
    $g.FillEllipse((New-Object Drawing.SolidBrush (Get-Rgba 255 70 44 18)), [single](128 + 117 * [math]::Cos($a) - 5), [single](128 + 117 * [math]::Sin($a) - 5), 10, 10)
}
$g.Dispose()
$sizes = 16, 20, 24, 32, 40, 48, 64, 128, 256
$pngs = foreach ($s in $sizes) {
    $b, $g = New-Canvas $s $s
    $g.DrawImage($master, 0, 0, $s, $s); $g.Dispose()
    $ms = New-Object IO.MemoryStream; $b.Save($ms, [Drawing.Imaging.ImageFormat]::Png); $b.Dispose()
    , $ms.ToArray()
}
$bw = New-Object IO.BinaryWriter ([IO.File]::Create((Join-Path $out 'app.ico')))
$bw.Write([int16]0); $bw.Write([int16]1); $bw.Write([int16]$sizes.Count)
$off = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $d = [byte]($sizes[$i] % 256)
    $bw.Write($d); $bw.Write($d); $bw.Write([int16]0); $bw.Write([int16]1); $bw.Write([int16]32)
    $bw.Write([int]$pngs[$i].Length); $bw.Write([int]$off); $off += $pngs[$i].Length
}
foreach ($p in $pngs) { $bw.Write([byte[]]$p) }
$bw.Close(); $master.Dispose(); $hero.Dispose(); $logo.Dispose()
'assets written'
