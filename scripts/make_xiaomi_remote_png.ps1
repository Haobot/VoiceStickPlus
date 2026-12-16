# 生成 desktop/windows/resources/xiaomi_remote_2pro.png（小米蓝牙遥控器 2 Pro 产品示意图）。
# 用途：按键映射对话框画布（RCDATA 内嵌 PNG，运行时 GDI+ 解码）。
# 布局坐标与 desktop/windows/src/xiaomi_keymap_dialog.cc 的 kCanvasButtons 热区表
# 必须保持一致（设计稿 600x1280）。
param(
    [string]$OutPath = "$PSScriptRoot\..\desktop\windows\resources\xiaomi_remote_2pro.png"
)

Add-Type -AssemblyName System.Drawing

$W = 600; $H = 1280
$bmp = New-Object System.Drawing.Bitmap($W, $H, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
$g.TextRenderingHint = [System.Drawing.Text.TextRenderingHint]::AntiAlias

function New-RoundedRect([double]$x, [double]$y, [double]$w, [double]$h, [double]$r) {
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    $d = $r * 2
    $path.AddArc($x, $y, $d, $d, 180, 90)
    $path.AddArc($x + $w - $d, $y, $d, $d, 270, 90)
    $path.AddArc($x + $w - $d, $y + $h - $d, $d, $d, 0, 90)
    $path.AddArc($x, $y + $h - $d, $d, $d, 90, 90)
    $path.CloseFigure()
    return $path
}

# 机身（深灰圆角矩形，顶部略窄的锥形用两段圆角矩形近似：直接一个圆角矩形）。
$bodyBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 38, 38, 44))
$bodyPen = New-Object System.Drawing.Pen([System.Drawing.Color]::FromArgb(255, 70, 70, 80), 3)
$body = New-RoundedRect 70 40 460 1200 90
$g.FillPath($bodyBrush, $body)
$g.DrawPath($bodyPen, $body)
$body.Dispose(); $bodyBrush.Dispose(); $bodyPen.Dispose()

# 按键底座与符号。
$keyFill = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 26, 26, 30))
$keyEdge = New-Object System.Drawing.Pen([System.Drawing.Color]::FromArgb(255, 88, 88, 98), 2.5)
$symBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 225, 225, 232))
$symPen = New-Object System.Drawing.Pen([System.Drawing.Color]::FromArgb(255, 225, 225, 232), 5)
$symPen.StartCap = [System.Drawing.Drawing2D.LineCap]::Round
$symPen.EndCap = [System.Drawing.Drawing2D.LineCap]::Round
$font = New-Object System.Drawing.Font('Segoe UI', 20, [System.Drawing.FontStyle]::Bold, [System.Drawing.GraphicsUnit]::Pixel)

function Draw-CircleKey([double]$cx, [double]$cy, [double]$r) {
    $script:g.FillEllipse($script:keyFill, $cx - $r, $cy - $r, $r * 2, $r * 2)
    $script:g.DrawEllipse($script:keyEdge, $cx - $r, $cy - $r, $r * 2, $r * 2)
}

function Draw-Triangle([double]$cx, [double]$cy, [double]$r, [string]$dir) {
    $s = $r * 0.52
    $p1 = [System.Drawing.PointF]::new(0.0, 0.0)
    $p2 = [System.Drawing.PointF]::new(0.0, 0.0)
    $p3 = [System.Drawing.PointF]::new(0.0, 0.0)
    switch ($dir) {
        'up' {
            $p1 = [System.Drawing.PointF]::new($cx, $cy - $s)
            $p2 = [System.Drawing.PointF]::new($cx - $s * 1.1, $cy + $s * 0.7)
            $p3 = [System.Drawing.PointF]::new($cx + $s * 1.1, $cy + $s * 0.7)
        }
        'down' {
            $p1 = [System.Drawing.PointF]::new($cx, $cy + $s)
            $p2 = [System.Drawing.PointF]::new($cx - $s * 1.1, $cy - $s * 0.7)
            $p3 = [System.Drawing.PointF]::new($cx + $s * 1.1, $cy - $s * 0.7)
        }
        'left' {
            $p1 = [System.Drawing.PointF]::new($cx - $s, $cy)
            $p2 = [System.Drawing.PointF]::new($cx + $s * 0.7, $cy - $s * 1.1)
            $p3 = [System.Drawing.PointF]::new($cx + $s * 0.7, $cy + $s * 1.1)
        }
        'right' {
            $p1 = [System.Drawing.PointF]::new($cx + $s, $cy)
            $p2 = [System.Drawing.PointF]::new($cx - $s * 0.7, $cy - $s * 1.1)
            $p3 = [System.Drawing.PointF]::new($cx - $s * 0.7, $cy + $s * 1.1)
        }
    }
    $pts = [System.Drawing.PointF[]]@($p1, $p2, $p3)
    $script:g.FillPolygon($script:symBrush, $pts)
}

function Draw-Text([double]$cx, [double]$cy, [string]$text) {
    $fmt = New-Object System.Drawing.StringFormat
    $fmt.Alignment = [System.Drawing.StringAlignment]::Center
    $fmt.LineAlignment = [System.Drawing.StringAlignment]::Center
    $rect = New-Object System.Drawing.RectangleF(($cx - 60), ($cy - 22), 120, 44)
    $script:g.DrawString($text, $script:font, $script:symBrush, $rect, $fmt)
    $fmt.Dispose()
}

# ---- power (300,130) r=55：经典电源符号（顶部缺口弧 + 竖线）。
Draw-CircleKey 300 130 55
$g.DrawArc($symPen, 300 - 26, 130 - 26, 52, 52, 210, 300)
$g.DrawLine($symPen, 300, 130 - 34, 300, 130 + 2)

# ---- mic (300,250) r=48：录音胶囊 + 支架。
Draw-CircleKey 300 250 48
$micPath = New-RoundedRect (300 - 13) (250 - 26) 26 40 13
$g.FillPath($symBrush, $micPath); $micPath.Dispose()
$g.DrawArc($symPen, 300 - 22, 250 - 12, 44, 36, 0, 180)
$g.DrawLine($symPen, 300, 250 + 24, 300, 250 + 30)

# ---- 导航环：up (300,350) ok (300,470) down (300,590) left (185,470) right (415,470)。
foreach ($k in @(@('up', 300, 350, 48), @('down', 300, 590, 48), @('left', 185, 470, 48), @('right', 415, 470, 48))) {
    Draw-CircleKey $k[1] $k[2] $k[3]
    Draw-Triangle $k[1] $k[2] ($k[3] * 0.72) $k[0]
}
Draw-CircleKey 300 470 62
Draw-Text 300 470 'OK'

# ---- back (210,720) / home (390,720) r=48：折线箭头 / 房子。
Draw-CircleKey 210 720 48
$g.DrawLine($symPen, 232, 720, 188, 720)
$g.DrawLine($symPen, 188, 720, 202, 704)
$g.DrawLine($symPen, 188, 720, 202, 736)
Draw-CircleKey 390 720 48
$g.DrawLines($symPen, [System.Drawing.PointF[]]@(
    (New-Object System.Drawing.PointF(368, 722)),
    (New-Object System.Drawing.PointF(390, 700)),
    (New-Object System.Drawing.PointF(412, 722))
))
$g.DrawRectangle($symPen, 376, 722, 28, 22)

# ---- volume_up (210,840) / volume_down (390,840) r=48。
Draw-CircleKey 210 840 48
Draw-Text 210 840 'Vol+'
Draw-CircleKey 390 840 48
Draw-Text 390 840 'Vol-'

# ---- menu (300,960) r=48：三横线。
Draw-CircleKey 300 960 48
foreach ($dy in @(-14, 0, 14)) {
    $g.DrawLine($symPen, 278, 960 + $dy, 322, 960 + $dy)
}

# ---- tv (300,1080) r=55。
Draw-CircleKey 300 1080 55
Draw-Text 300 1080 'TV'

$symBrush.Dispose(); $symPen.Dispose(); $keyFill.Dispose(); $keyEdge.Dispose(); $font.Dispose()
$g.Dispose()

$dir = Split-Path -Parent $OutPath
if (!(Test-Path $dir)) { New-Item -ItemType Directory -Path $dir | Out-Null }
$bmp.Save($OutPath, [System.Drawing.Imaging.ImageFormat]::Png)
$bmp.Dispose()
Write-Host "PNG saved: $OutPath"
