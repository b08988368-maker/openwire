# repo root, resolved from this script's location
$repo = Split-Path $PSScriptRoot -Parent
# Draws the OpenWire mark and packs it as a multi-size .ico.
# Geometry matches res/drawable/ic_launcher_foreground.xml: solid origin at
# (34,74) in a 108-unit square, three arcs of radius 20/32/44 sweeping 90 degrees.
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing

$out = "$repo\res\icon.ico"
New-Item -ItemType Directory -Force (Split-Path $out) | Out-Null

$mint = [System.Drawing.Color]::FromArgb(255, 110, 231, 183)
$cyan = [System.Drawing.Color]::FromArgb(255, 56, 189, 248)

function Draw-Mark($g, [float]$scale, [int]$px = 256) {
    $g.ScaleTransform($scale, $scale)

    # tile
    $tile = New-Object System.Drawing.RectangleF 0, 0, 108, 108
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    $r = 24.0
    $path.AddArc(0, 0, $r * 2, $r * 2, 180, 90)
    $path.AddArc(108 - $r * 2, 0, $r * 2, $r * 2, 270, 90)
    $path.AddArc(108 - $r * 2, 108 - $r * 2, $r * 2, $r * 2, 0, 90)
    $path.AddArc(0, 108 - $r * 2, $r * 2, $r * 2, 90, 90)
    $path.CloseFigure()

    $bgBrush = New-Object System.Drawing.Drawing2D.LinearGradientBrush(
        $tile,
        [System.Drawing.Color]::FromArgb(255, 10, 15, 20),
        [System.Drawing.Color]::FromArgb(255, 6, 8, 11),
        [System.Drawing.Drawing2D.LinearGradientMode]::ForwardDiagonal)
    $g.FillPath($bgBrush, $path)

    $gradRect = New-Object System.Drawing.RectangleF 24, 24, 56, 56
    $grad = New-Object System.Drawing.Drawing2D.LinearGradientBrush(
        $gradRect, $mint, $cyan, [System.Drawing.Drawing2D.LinearGradientMode]::ForwardDiagonal)

    # Below 48 px three arcs collapse into mush: drop to two, thicker.
    if ($px -le 48) {
        $radii = @(24, 44)
        $alphas = @(255, 170)
        $strokeW = 13
    } else {
        $radii = @(20, 32, 44)
        $alphas = @(255, 205, 135)
        $strokeW = 8
    }
    for ($i = 0; $i -lt $radii.Count; $i++) {
        $rr = $radii[$i]
        $col = [System.Drawing.Color]::FromArgb($alphas[$i], $mint.R, $mint.G, $mint.B)
        $col2 = [System.Drawing.Color]::FromArgb($alphas[$i], $cyan.R, $cyan.G, $cyan.B)
        $br = New-Object System.Drawing.Drawing2D.LinearGradientBrush($gradRect, $col, $col2,
            [System.Drawing.Drawing2D.LinearGradientMode]::ForwardDiagonal)
        $pen = New-Object System.Drawing.Pen $br, $strokeW
        $pen.StartCap = [System.Drawing.Drawing2D.LineCap]::Flat
        $pen.EndCap = [System.Drawing.Drawing2D.LineCap]::Flat
        $rect = New-Object System.Drawing.RectangleF (34 - $rr), (74 - $rr), ($rr * 2), ($rr * 2)
        $g.DrawArc($pen, $rect, -90, 90)
        $pen.Dispose()
    }

    # origin dot
    $dot = New-Object System.Drawing.RectangleF 24, 64, 20, 20
    $g.FillEllipse($grad, $dot)

    $g.ResetTransform()
    $grad.Dispose()
    $bgBrush.Dispose()
    $path.Dispose()
}

$sizes = @(16, 24, 32, 48, 64, 128, 256)
$pngs = @()
foreach ($s in $sizes) {
    $bmp = New-Object System.Drawing.Bitmap $s, $s
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $g.Clear([System.Drawing.Color]::Transparent)
    Draw-Mark $g ([float]$s / 108.0) $s
    $g.Dispose()

    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $pngs += ,$ms.ToArray()
    $ms.Dispose()
    $bmp.Dispose()
}

$fs = [System.IO.File]::Create($out)
$bw = New-Object System.IO.BinaryWriter $fs
$bw.Write([uint16]0)
$bw.Write([uint16]1)
$bw.Write([uint16]$sizes.Count)

$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $s = $sizes[$i]
    $bw.Write([byte]$(if ($s -ge 256) { 0 } else { $s }))
    $bw.Write([byte]$(if ($s -ge 256) { 0 } else { $s }))
    $bw.Write([byte]0)
    $bw.Write([byte]0)
    $bw.Write([uint16]1)
    $bw.Write([uint16]32)
    $bw.Write([uint32]$pngs[$i].Length)
    $bw.Write([uint32]$offset)
    $offset += $pngs[$i].Length
}
foreach ($data in $pngs) { $bw.Write($data) }
$bw.Flush(); $bw.Dispose(); $fs.Dispose()

# preview at 256 so the shape can be eyeballed
$preview = New-Object System.Drawing.Bitmap 256, 256
$pg = [System.Drawing.Graphics]::FromImage($preview)
$pg.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
$pg.Clear([System.Drawing.Color]::FromArgb(255, 6, 8, 11))
Draw-Mark $pg (256.0 / 108.0) 256
$pg.Dispose()
$preview.Save("$repo\docs\logo.png", [System.Drawing.Imaging.ImageFormat]::Png)
$preview.Dispose()

"icon: $out  $((Get-Item $out).Length) bytes, $($sizes.Count) sizes"
