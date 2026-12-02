# repo root, resolved from this script's location
$repo = Split-Path $PSScriptRoot -Parent
# Renders the adaptive icon exactly as a launcher composites it: the 108-unit
# tile scaled so only the central 72 units are visible, masked to a circle and to
# a squircle. Used to prove the mark sits inside the safe zone and nothing clips.
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing

$mint = [System.Drawing.Color]::FromArgb(255, 110, 231, 183)
$cyan = [System.Drawing.Color]::FromArgb(255, 56, 189, 248)
$tileTop = [System.Drawing.Color]::FromArgb(255, 10, 15, 20)
$tileBot = [System.Drawing.Color]::FromArgb(255, 6, 8, 11)

# The mark, already shifted +3/-3 like the vector group.
function Draw-Mark($g, [float]$scale) {
    $g.ScaleTransform($scale, $scale)
    # Same order as the vector group: scale about the viewport centre, then shift.
    $g.TranslateTransform(3, -3)
    $g.TranslateTransform(54, 54)
    $g.ScaleTransform(0.8, 0.8)
    $g.TranslateTransform(-54, -54)

    $gradRect = New-Object System.Drawing.RectangleF 24, 24, 56, 56
    $specs = @(
        @(20, 255),
        @(32, 205),
        @(44, 135)
    )
    foreach ($spec in $specs) {
        $r = $spec[0]
        $a = $spec[1]
        $br = New-Object System.Drawing.Drawing2D.LinearGradientBrush(
            $gradRect,
            [System.Drawing.Color]::FromArgb($a, $mint.R, $mint.G, $mint.B),
            [System.Drawing.Color]::FromArgb($a, $cyan.R, $cyan.G, $cyan.B),
            [System.Drawing.Drawing2D.LinearGradientMode]::ForwardDiagonal)
        $pen = New-Object System.Drawing.Pen $br, 8
        $pen.StartCap = [System.Drawing.Drawing2D.LineCap]::Flat
        $pen.EndCap = [System.Drawing.Drawing2D.LineCap]::Flat
        $rect = New-Object System.Drawing.RectangleF (34 - $r), (74 - $r), ($r * 2), ($r * 2)
        $g.DrawArc($pen, $rect, -90, 90)
        $pen.Dispose()
    }

    $dotBr = New-Object System.Drawing.Drawing2D.LinearGradientBrush(
        $gradRect, $mint, $cyan, [System.Drawing.Drawing2D.LinearGradientMode]::ForwardDiagonal)
    $g.FillEllipse($dotBr, (New-Object System.Drawing.RectangleF 24, 64, 20, 20))
    $dotBr.Dispose()
}

function Icon-Bitmap([int]$px, [string]$mask) {
    $bmp = New-Object System.Drawing.Bitmap $px, $px
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.Clear([System.Drawing.Color]::Transparent)

    $clip = New-Object System.Drawing.Drawing2D.GraphicsPath
    if ($mask -eq "circle") {
        $clip.AddEllipse(0, 0, $px, $px)
    } else {
        # Squircle: the usual 22.5% corner radius launchers use.
        $r = [math]::Round($px * 0.225)
        $d = $r * 2
        $clip.AddArc(0, 0, $d, $d, 180, 90)
        $clip.AddArc($px - $d, 0, $d, $d, 270, 90)
        $clip.AddArc($px - $d, $px - $d, $d, $d, 0, 90)
        $clip.AddArc(0, $px - $d, $d, $d, 90, 90)
        $clip.CloseFigure()
    }
    $g.SetClip($clip)

    # background layer: full bleed gradient tile
    $bgBr = New-Object System.Drawing.Drawing2D.LinearGradientBrush(
        (New-Object System.Drawing.RectangleF 0, 0, $px, $px),
        $tileTop, $tileBot, [System.Drawing.Drawing2D.LinearGradientMode]::ForwardDiagonal)
    $g.FillRectangle($bgBr, 0, 0, $px, $px)
    $bgBr.Dispose()

    # foreground layer: 108 units scaled so 72 units fill the icon. The viewport
    # centre (54,54) has to land on the icon centre, hence the -0.25*px offset.
    $k = $px / 72.0
    $g.TranslateTransform($px / 2.0 - 54 * $k, $px / 2.0 - 54 * $k)
    Draw-Mark $g $k
    $g.ResetTransform()

    $g.ResetClip()
    $clip.Dispose()
    $g.Dispose()
    return $bmp
}

$sizes = @(192, 96, 48, 32)
$gap = 24
$w = 0
foreach ($s in $sizes) { $w += $s * 2 + $gap }
$w += $gap
$h = 192 + $gap * 2

$sheet = New-Object System.Drawing.Bitmap $w, $h
$sg = [System.Drawing.Graphics]::FromImage($sheet)
$sg.Clear([System.Drawing.Color]::FromArgb(255, 20, 22, 26))

$x = $gap
$y = $gap
foreach ($s in $sizes) {
    $c = Icon-Bitmap $s "circle"
    $sg.DrawImage($c, $x, $y, $s, $s)
    $c.Dispose()
    $x += $s + $gap

    $q = Icon-Bitmap $s "squircle"
    $sg.DrawImage($q, $x, $y, $s, $s)
    $q.Dispose()
    $x += $s + $gap
}

$sg.Dispose()
$out = "$repo\docs\icon-masks.png"
$sheet.Save($out, [System.Drawing.Imaging.ImageFormat]::Png)
$sheet.Dispose()
"rendered: $out  ${w}x${h}"
