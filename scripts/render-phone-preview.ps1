# repo root, resolved from this script's location
$repo = Split-Path $PSScriptRoot -Parent
# Renders the OpenWire phone screen from the same layout constants as
# MainActivity.kt / SignalCore.kt, at 3x density, so the design can be reviewed
# without a device. This is a preview of the code, not a screenshot of a running
# app. Pure ASCII: PowerShell 5.1 parses .ps1 as ANSI, so no non-ASCII literals.
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing

$W = 1080
$H = 3180

$bg       = [System.Drawing.Color]::FromArgb(255, 6, 8, 11)
$card     = [System.Drawing.Color]::FromArgb(255, 13, 18, 24)
$cardHi   = [System.Drawing.Color]::FromArgb(255, 17, 24, 32)
$stroke   = [System.Drawing.Color]::FromArgb(255, 27, 36, 46)
$strokeHi = [System.Drawing.Color]::FromArgb(255, 42, 56, 70)
$accent   = [System.Drawing.Color]::FromArgb(255, 110, 231, 183)
$accent2  = [System.Drawing.Color]::FromArgb(255, 56, 189, 248)
$main     = [System.Drawing.Color]::FromArgb(255, 234, 240, 246)
$dim      = [System.Drawing.Color]::FromArgb(255, 125, 135, 148)
$faint    = [System.Drawing.Color]::FromArgb(255, 74, 85, 97)
$onAccent = [System.Drawing.Color]::FromArgb(255, 4, 20, 14)
$warn     = [System.Drawing.Color]::FromArgb(255, 245, 165, 36)
$mid      = [System.Drawing.Color]::FromArgb(255, 0, 0, 0) -as [System.Drawing.Color]

# U+00B7, built at runtime so the file stays 7-bit.
$dot = [string][char]0x00B7

$bmp = New-Object System.Drawing.Bitmap $W, $H
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
$g.TextRenderingHint = [System.Drawing.Text.TextRenderingHint]::ClearTypeGridFit
$g.Clear($bg)

$alignNear = [System.Drawing.StringAlignment]::Near
$alignCenter = [System.Drawing.StringAlignment]::Center
$alignFar = [System.Drawing.StringAlignment]::Far
$styleReg = [System.Drawing.FontStyle]::Regular
$unitPx = [System.Drawing.GraphicsUnit]::Pixel
$styleBold = [System.Drawing.FontStyle]::Bold

function Align-Of([string]$name) {
    switch ($name) {
        "Center" { return [System.Drawing.StringAlignment]::Center }
        "Far"    { return [System.Drawing.StringAlignment]::Far }
        default  { return [System.Drawing.StringAlignment]::Near }
    }
}

function Round-Rect($rect, [double]$radius, $fill, $pen) {
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    $d = $radius * 2
    $path.AddArc($rect.X, $rect.Y, $d, $d, 180, 90)
    $path.AddArc($rect.Right - $d, $rect.Y, $d, $d, 270, 90)
    $path.AddArc($rect.Right - $d, $rect.Bottom - $d, $d, $d, 0, 90)
    $path.AddArc($rect.X, $rect.Bottom - $d, $d, $d, 90, 90)
    $path.CloseFigure()
    if ($null -ne $fill) {
        $brush = New-Object System.Drawing.SolidBrush $fill
        $g.FillPath($brush, $path)
        $brush.Dispose()
    }
    if ($null -ne $pen) { $g.DrawPath($pen, $path) }
    return $path
}

function Text($value, [float]$x, [float]$y, [float]$w, [float]$h, [float]$size, $color, $style, [string]$align) {
    $font = New-Object System.Drawing.Font "Segoe UI", $size, $style, $unitPx
    $brush = New-Object System.Drawing.SolidBrush $color
    $fmt = New-Object System.Drawing.StringFormat
    $fmt.Alignment = Align-Of $align
    $fmt.LineAlignment = [System.Drawing.StringAlignment]::Center
    $g.DrawString($value, $font, $brush, (New-Object System.Drawing.RectangleF $x, $y, $w, $h), $fmt)
    $fmt.Dispose(); $brush.Dispose(); $font.Dispose()
}

function Mono($value, [float]$x, [float]$y, [float]$w, [float]$h, [float]$size, $color, [string]$align) {
    $font = New-Object System.Drawing.Font "Consolas", $size, $styleReg, $unitPx
    $brush = New-Object System.Drawing.SolidBrush $color
    $fmt = New-Object System.Drawing.StringFormat
    $fmt.Alignment = Align-Of $align
    $fmt.LineAlignment = [System.Drawing.StringAlignment]::Center
    $g.DrawString($value, $font, $brush, (New-Object System.Drawing.RectangleF $x, $y, $w, $h), $fmt)
    $fmt.Dispose(); $brush.Dispose(); $font.Dispose()
}

function Gradient-Pill($rect, [double]$radius) {
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    $d = $radius * 2
    $path.AddArc($rect.X, $rect.Y, $d, $d, 180, 90)
    $path.AddArc($rect.Right - $d, $rect.Y, $d, $d, 270, 90)
    $path.AddArc($rect.Right - $d, $rect.Bottom - $d, $d, $d, 0, 90)
    $path.AddArc($rect.X, $rect.Bottom - $d, $d, $d, 90, 90)
    $path.CloseFigure()
    $br = New-Object System.Drawing.Drawing2D.LinearGradientBrush(
        $rect, $accent, $accent2, [System.Drawing.Drawing2D.LinearGradientMode]::Horizontal)
    $g.FillPath($br, $path)
    $br.Dispose(); $path.Dispose()
}

# ---------------------------------------------------------------- the mark
function Draw-Mark([float]$x, [float]$y, [int]$size) {
    $m = New-Object System.Drawing.Bitmap $size, $size
    $mg = [System.Drawing.Graphics]::FromImage($m)
    $mg.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $mg.Clear([System.Drawing.Color]::Transparent)
    $k = $size / 108.0
    $mg.ScaleTransform($k, $k)
    # matches the vector group: 0.8 about (54,54), then +3/-3
    $mg.TranslateTransform(3, -3)
    $mg.TranslateTransform(54, 54)
    $mg.ScaleTransform(0.8, 0.8)
    $mg.TranslateTransform(-54, -54)
    # System.Drawing has no (PointF, PointF, Color, Color) brush overload: the
    # two-point form takes a RectangleF as the gradient extent.
    $from = New-Object System.Drawing.RectangleF 24, 24, 56, 56
    $specs = @(
        @(20, 255),
        @(32, 205),
        @(44, 135)
    )
    foreach ($spec in $specs) {
        $r = $spec[0]
        $a = $spec[1]
        $br = New-Object System.Drawing.Drawing2D.LinearGradientBrush(
            $from,
            [System.Drawing.Color]::FromArgb($a, 110, 231, 183),
            [System.Drawing.Color]::FromArgb($a, 56, 189, 248),
            [System.Drawing.Drawing2D.LinearGradientMode]::ForwardDiagonal)
        $pen = New-Object System.Drawing.Pen $br, 8
        $pen.StartCap = [System.Drawing.Drawing2D.LineCap]::Flat
        $pen.EndCap = [System.Drawing.Drawing2D.LineCap]::Flat
        $rect = New-Object System.Drawing.RectangleF (34 - $r), (74 - $r), ($r * 2), ($r * 2)
        $mg.DrawArc($pen, $rect, -90, 90)
        $pen.Dispose()
    }
    $dotBr = New-Object System.Drawing.Drawing2D.LinearGradientBrush(
        $from,
        [System.Drawing.Color]::FromArgb(255, 110, 231, 183),
        [System.Drawing.Color]::FromArgb(255, 56, 189, 248),
        [System.Drawing.Drawing2D.LinearGradientMode]::ForwardDiagonal)
    $mg.FillEllipse($dotBr, (New-Object System.Drawing.RectangleF 24, 64, 20, 20))
    $dotBr.Dispose()
    $mg.Dispose()
    $g.DrawImage($m, $x, $y, $size, $size)
    $m.Dispose()
}

Draw-Mark 60 66 90
Text "OpenWire" 183 48 600 114 63 $main $styleBold "Near"

$chipRect = New-Object System.Drawing.RectangleF 834, 78, 186, 78
$chipPen = New-Object System.Drawing.Pen $accent, 3
Round-Rect $chipRect 39 $cardHi $chipPen | Out-Null
$chipPen.Dispose()
Text "LIVE" 834 78 186 78 28 $accent $styleBold "Center"

# ------------------------------------------------------------------- hero
$heroRect = New-Object System.Drawing.RectangleF 60, 216, 960, 708
$heroPen = New-Object System.Drawing.Pen $stroke, 3
Round-Rect $heroRect 84 $card $heroPen | Out-Null
$heroPen.Dispose()

$cx = 540.0
$cy = 570.0
$radius = 254.88
$level = 0.62

$glowPath = New-Object System.Drawing.Drawing2D.GraphicsPath
$gr = $radius * 1.25
$glowPath.AddEllipse(($cx - $gr), ($cy - $gr), ($gr * 2), ($gr * 2))
$glow = New-Object System.Drawing.Drawing2D.PathGradientBrush $glowPath
$glow.CenterColor = [System.Drawing.Color]::FromArgb(40, 110, 231, 183)
$glow.SurroundColors = @([System.Drawing.Color]::Transparent)
$g.FillPath($glow, $glowPath)
$glow.Dispose(); $glowPath.Dispose()

$trackPen = New-Object System.Drawing.Pen $stroke, 4.8
$g.DrawEllipse($trackPen, ($cx - $radius), ($cy - $radius), ($radius * 2), ($radius * 2))
$trackPen.Dispose()

$ticks = 72
$activeTicks = [int]($level * $ticks)
for ($i = 0; $i -lt $ticks; $i++) {
    $ang = (($i * 360.0 / $ticks) - 90) * [math]::PI / 180
    $on = $i -lt $activeTicks
    $col = if ($on) { $accent } else { $stroke }
    $tp = New-Object System.Drawing.Pen $col, 5.4
    $tp.StartCap = [System.Drawing.Drawing2D.LineCap]::Round
    $tp.EndCap = [System.Drawing.Drawing2D.LineCap]::Round
    $r0 = $radius + 15
    $r1 = $radius + $(if ($on) { 33 } else { 24 })
    $g.DrawLine($tp,
        ($cx + [math]::Cos($ang) * $r0), ($cy + [math]::Sin($ang) * $r0),
        ($cx + [math]::Cos($ang) * $r1), ($cy + [math]::Sin($ang) * $r1))
    $tp.Dispose()
}

$inner = $radius - 21
$arcRect = New-Object System.Drawing.RectangleF ($cx - $inner), ($cy - $inner), ($inner * 2), ($inner * 2)
$arcPen = New-Object System.Drawing.Pen $accent, 10.5
$arcPen.StartCap = [System.Drawing.Drawing2D.LineCap]::Round
$arcPen.EndCap = [System.Drawing.Drawing2D.LineCap]::Round
$g.DrawArc($arcPen, $arcRect, 135, 270 * $level)
$arcPen.Dispose()

$pulsePen = New-Object System.Drawing.Pen ([System.Drawing.Color]::FromArgb(55, 110, 231, 183)), 3.6
$g.DrawEllipse($pulsePen, ($cx - $radius * 0.62), ($cy - $radius * 0.62), ($radius * 1.24), ($radius * 1.24))
$pulsePen.Dispose()

$streaming = "STREAMING " + $dot + " UDP"
Text $streaming 120 468 840 54 30 $accent $styleBold "Center"
Text "studio" 120 540 840 90 54 $main $styleBold "Center"
Mono "192.168.1.24:47810" 120 630 840 54 33 $faint "Center"

# ---------------------------------------------------------------- servers
Text "SERVERS" 60 1002 400 60 30 $dim $styleBold "Near"
Text "SCAN" 858 1002 162 60 31.5 $accent $styleBold "Far"

$srvNames = @("studio", "desktop-7f2")
$srvAddrs = @("192.168.1.24:47810", "192.168.1.31:47810")
$srvOn = @($true, $false)
$rowY = 1080
for ($i = 0; $i -lt 2; $i++) {
    $r = New-Object System.Drawing.RectangleF 60, $rowY, 960, 186
    $pen = New-Object System.Drawing.Pen $(if ($srvOn[$i]) { $accent } else { $stroke }), 3
    Round-Rect $r 48 $(if ($srvOn[$i]) { $cardHi } else { $card }) $pen | Out-Null
    $pen.Dispose()

    $dotCx = 115.5
    $dotCy = $rowY + 93
    if ($srvOn[$i]) {
        $db = New-Object System.Drawing.SolidBrush $accent
        $g.FillEllipse($db, ($dotCx - 13.5), ($dotCy - 13.5), 27, 27)
        $db.Dispose()
    } else {
        $dp = New-Object System.Drawing.Pen $strokeHi, 4.5
        $g.DrawEllipse($dp, ($dotCx - 13.5), ($dotCy - 13.5), 27, 27)
        $dp.Dispose()
    }

    Text $srvNames[$i] 171 ($rowY + 24) 720 72 43.5 $main $styleReg "Near"
    Mono $srvAddrs[$i] 171 ($rowY + 96) 780 60 33 $dim "Near"
    Mono "47812" 810 ($rowY + 24) 168 72 31.5 $faint "Far"
    $rowY += 210
}

# ------------------------------------------------------------------ manual
$field = New-Object System.Drawing.RectangleF 60, 1506, 960, 138
$fpen = New-Object System.Drawing.Pen $stroke, 3
Round-Rect $field 42 $card $fpen | Out-Null
$fpen.Dispose()
Text "or type an address" 108 1518 900 114 42 $faint $styleReg "Near"

# ----------------------------------------------------------------- tuning
# One card holding MODE / CODEC / QUALITY with rules between them, then a
# single line that states what the three choices add up to. Mirrors the panel
# built in MainActivity.onCreate.
$panelRect = New-Object System.Drawing.RectangleF 60, 1716, 960, 990
$panelPen = New-Object System.Drawing.Pen $stroke, 3
Round-Rect $panelRect 60 $card $panelPen | Out-Null
$panelPen.Dispose()

$innerX = 108
$innerW = 864

function Rule([float]$y) {
    $b = New-Object System.Drawing.SolidBrush $stroke
    $g.FillRectangle($b, $innerX, $y, $innerW, 3)
    $b.Dispose()
}

function Pill-Row($names, [float]$y, [int]$on) {
    $gap = 24
    $w = ($innerW - $gap * ($names.Count - 1)) / $names.Count
    for ($i = 0; $i -lt $names.Count; $i++) {
        $px = $innerX + $i * ($w + $gap)
        $r = New-Object System.Drawing.RectangleF $px, $y, $w, 108
        if ($i -eq $on) {
            Gradient-Pill $r 39
            Text $names[$i] $px $y $w 108 39 $onAccent $styleBold "Center"
        } else {
            $pen = New-Object System.Drawing.Pen $stroke, 3
            Round-Rect $r 39 $card $pen | Out-Null
            $pen.Dispose()
            Text $names[$i] $px $y $w 108 39 $dim $styleBold "Center"
        }
    }
}

Text "MODE" $innerX 1764 $innerW 42 30 $dim $styleBold "Near"
Pill-Row @("Music", "Video", "Game") 1836 0
Text "Game is sharpest, but music can crackle in it" $innerX 1974 $innerW 45 31.5 $warn $styleReg "Near"

Rule 2067
Text "CODEC" $innerX 2118 $innerW 42 30 $dim $styleBold "Near"
Pill-Row @("Opus", "Direct") 2190 1

Rule 2346
Text "QUALITY" $innerX 2397 $innerW 42 30 $dim $styleBold "Near"
Pill-Row @("64", "128", "256", "510") 2469 2

$summary = "video " + $dot + " 40 ms queue " + $dot + " 40 ms track " + $dot + " raw pcm"
Text $summary $innerX 2613 $innerW 54 31.5 $faint $styleReg "Near"

# ------------------------------------------------------------------ action
$btn = New-Object System.Drawing.RectangleF 60, 2778, 960, 168
Gradient-Pill $btn 54
Text "Connect" 60 2778 960 168 46.5 $onAccent $styleBold "Center"

Text "Disconnect" 60 2991 960 66 39 $dim $styleBold "Center"

# ------------------------------------------------------------------ footer
$footer = "openwire 2.0  " + $dot + "  udp + jitter buffer"
Mono $footer 60 3065 960 48 27 $faint "Center"

$g.Dispose()
$out = "$repo\docs\phone-ui.png"
$bmp.Save($out, [System.Drawing.Imaging.ImageFormat]::Png)
$bmp.Dispose()