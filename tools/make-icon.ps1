# Draws the app icon at 1024 px: a clean full-size redraw of the red "VR" badge from
# Borderlands2VR.exe's own icon (the exe only stores it up to 48 px). Writes:
#   bl2vr\launcher\icon-512.png                       (512x512, store listing / SideQuest)
#   bl2vr\launcher\res\mipmap-*dpi\ic_launcher.png   (APK icon, 48-192 px)
Add-Type -AssemblyName System.Drawing
$root = 'C:\Users\ilove\pvz-wiiu-port\bl2vr\launcher'
$S = 1024; $C = $S / 2
$bmp = New-Object Drawing.Bitmap $S, $S
$g = [Drawing.Graphics]::FromImage($bmp)
$g.SmoothingMode = 'AntiAlias'; $g.Clear([Drawing.Color]::Transparent)
function Col([string]$h) { [Drawing.ColorTranslator]::FromHtml($h) }
function Disk([float]$r) { $p = New-Object Drawing.Drawing2D.GraphicsPath; $p.AddEllipse($C - $r, $C - $r, 2*$r, 2*$r); $p }
$rnd = New-Object Random 7

# ring: orange-red, a black outline outside
$g.FillPath((New-Object Drawing.SolidBrush (Col '#160200')), (Disk 500))
$ring = Disk 486
$rb = New-Object Drawing.Drawing2D.PathGradientBrush $ring
$rb.CenterPoint = New-Object Drawing.PointF $C, ($C - 60)
$rb.CenterColor = Col '#FF5A14'; $rb.SurroundColors = @(Col '#C42204')
$g.FillPath($rb, $ring)
# yellow glow along the bottom of the ring
$g.SetClip($ring)
$yb = New-Object Drawing.Drawing2D.LinearGradientBrush ((New-Object Drawing.PointF 0, 700), (New-Object Drawing.PointF 0, 1010), [Drawing.Color]::FromArgb(0, 238, 202, 0), (Col '#FFD21A'))
$yb.WrapMode = 'TileFlipXY'; $g.FillRectangle($yb, 0, 702, $S, 330)
$g.ResetClip()

# inner disk: dark red rim fading to orange, warm brown/yellow at the bottom
$inner = Disk 410
$g.FillPath((New-Object Drawing.SolidBrush (Col '#2A0100')), (Disk 424))
$ib = New-Object Drawing.Drawing2D.PathGradientBrush $inner
$ib.CenterPoint = New-Object Drawing.PointF ($C - 40), ($C - 80)
$ib.CenterColor = Col '#F23600'; $ib.SurroundColors = @(Col '#5A0800')
$g.FillPath($ib, $inner)
$g.SetClip($inner)
$db = New-Object Drawing.Drawing2D.LinearGradientBrush ((New-Object Drawing.PointF 0, 690), (New-Object Drawing.PointF 0, 1022), [Drawing.Color]::FromArgb(0, 101, 55, 0), (Col '#E0A000'))
$db.WrapMode = 'TileFlipXY'; $g.FillRectangle($db, 0, 692, $S, 330)
# grunge: dark scratches inside the disk
$sp = New-Object Drawing.Pen ([Drawing.Color]::FromArgb(90, 40, 0, 0)), 5
for ($i = 0; $i -lt 70; $i++) {
    $x = $rnd.Next(140, 880); $y = $rnd.Next(140, 880); $a = $rnd.NextDouble() * 6.28; $l = $rnd.Next(12, 60)
    $g.DrawLine($sp, $x, $y, $x + [Math]::Cos($a) * $l, $y + [Math]::Sin($a) * $l)
}
$g.ResetClip()
# speckles on the ring
$g.SetClip($ring); $g.ExcludeClip((New-Object Drawing.Region (Disk 424)))
$spk = New-Object Drawing.SolidBrush ([Drawing.Color]::FromArgb(110, 90, 10, 0))
for ($i = 0; $i -lt 260; $i++) { $r = $rnd.Next(3, 9); $g.FillEllipse($spk, $rnd.Next(0, $S), $rnd.Next(0, $S), $r, $r) }
$g.ResetClip()

# "VR": chunky cyan letters, tilted, dark teal 3D side to the lower left, black outline
$font = New-Object Drawing.FontFamily 'Impact'
$txt = New-Object Drawing.Drawing2D.GraphicsPath
$sf = New-Object Drawing.StringFormat; $sf.Alignment = 'Center'; $sf.LineAlignment = 'Center'
$txt.AddString('VR', $font, 0, 560, (New-Object Drawing.RectangleF 0, 0, $S, $S), $sf)
$m = New-Object Drawing.Drawing2D.Matrix
$m.Translate($C, $C); $m.Rotate(-4); $m.Scale(1.12, 1.30); $m.Translate(-$C + 22, -$C - 18)
$txt.Transform($m)
$ext = New-Object Drawing.SolidBrush (Col '#0B3A3C')
$out = New-Object Drawing.Pen (Col '#020606'), 22; $out.LineJoin = 'Round'
for ($k = 44; $k -ge 1; $k -= 1) {                       # extrusion, back to front
    $e = $txt.Clone(); $mm = New-Object Drawing.Drawing2D.Matrix; $mm.Translate(-0.9 * $k, 1.0 * $k); $e.Transform($mm)
    if ($k -eq 44) { $g.DrawPath($out, $e) }
    $g.FillPath($ext, $e); $e.Dispose()
}
$g.DrawPath($out, $txt)
$lb = New-Object Drawing.Drawing2D.LinearGradientBrush ((New-Object Drawing.PointF 0, 90), (New-Object Drawing.PointF 0, 940), (Col '#3FFBFF'), (Col '#00D8E0'))
$lb.WrapMode = 'TileFlipXY'; $g.FillPath($lb, $txt)
# worn cracks on the letter faces
$g.SetClip($txt)
$cp = New-Object Drawing.Pen ([Drawing.Color]::FromArgb(200, 0, 41, 40)), 7; $cp.StartCap = 'Round'; $cp.EndCap = 'Round'
for ($i = 0; $i -lt 34; $i++) {
    $x = $rnd.Next(220, 820); $y = $rnd.Next(230, 800)
    $pts = @(); for ($j = 0; $j -lt 4; $j++) { $pts += New-Object Drawing.PointF $x, $y; $x += $rnd.Next(-22, 23); $y += $rnd.Next(4, 30) }
    $g.DrawLines($cp, [Drawing.PointF[]]$pts)
}
$dk = New-Object Drawing.SolidBrush ([Drawing.Color]::FromArgb(170, 0, 50, 50))
for ($i = 0; $i -lt 120; $i++) { $r = $rnd.Next(4, 12); $g.FillEllipse($dk, $rnd.Next(200, 840), $rnd.Next(220, 820), $r, $r) }
$g.ResetClip()
$g.Dispose()

function Save-Size([int]$n, [string]$path) {
    New-Item -ItemType Directory -Force (Split-Path $path) | Out-Null
    $o = New-Object Drawing.Bitmap $n, $n
    $q = [Drawing.Graphics]::FromImage($o); $q.InterpolationMode = 'HighQualityBicubic'; $q.SmoothingMode = 'AntiAlias'; $q.PixelOffsetMode = 'HighQuality'
    $q.DrawImage($bmp, 0, 0, $n, $n); $q.Dispose()
    $o.Save($path, [Drawing.Imaging.ImageFormat]::Png); $o.Dispose()
}
Save-Size 512 "$root\icon-512.png"
Save-Size 512 "$root\res\drawable-nodpi\badge.png"     # the launcher's own background (no game art)
foreach ($d in @(@('mdpi', 48), @('hdpi', 72), @('xhdpi', 96), @('xxhdpi', 144), @('xxxhdpi', 192))) {
    Save-Size $d[1] "$root\res\mipmap-$($d[0])\ic_launcher.png"
}
$bmp.Dispose()
"icon written: $root\icon-512.png (512x512) and res\mipmap-*"
