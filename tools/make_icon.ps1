# Regenerates src\app.ico: a dark tile with three load bars, in five sizes.
# Run:  powershell -ExecutionPolicy Bypass -File tools\make_icon.ps1
Add-Type -AssemblyName System.Drawing

$sizes = 16, 24, 32, 48, 256
$target = Join-Path $PSScriptRoot '..\src\app.ico'
$images = @()

foreach ($size in $sizes) {
    $bitmap = New-Object System.Drawing.Bitmap($size, $size, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
    $graphics.SmoothingMode = 'AntiAlias'
    $graphics.Clear([System.Drawing.Color]::Transparent)

    # Rounded dark tile.
    $radius = [Math]::Max(2, [int]($size * 0.18))
    $d = 2 * $radius
    $w = $size - 1
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    $path.AddArc(0, 0, $d, $d, 180, 90)
    $path.AddArc($w - $d, 0, $d, $d, 270, 90)
    $path.AddArc($w - $d, $w - $d, $d, $d, 0, 90)
    $path.AddArc(0, $w - $d, $d, $d, 90, 90)
    $path.CloseFigure()
    $tile = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 30, 30, 34))
    $graphics.FillPath($tile, $path)

    # Three bars: calm, busy, hot.
    $graphics.SmoothingMode = 'None'
    $colours = @(
        [System.Drawing.Color]::FromArgb(255, 92, 200, 120),
        [System.Drawing.Color]::FromArgb(255, 240, 190, 70),
        [System.Drawing.Color]::FromArgb(255, 245, 95, 95))
    $heights = 0.35, 0.55, 0.78
    $margin = [Math]::Max(2, [int][Math]::Round($size * 0.17))
    $gap = [Math]::Max(1, [int][Math]::Round($size * 0.07))
    $barWidth = [int](($size - 2 * $margin - 2 * $gap) / 3)
    $left = [int](($size - (3 * $barWidth + 2 * $gap)) / 2)
    $bottom = $size - $margin
    for ($i = 0; $i -lt 3; $i++) {
        $barHeight = [Math]::Max(1, [int][Math]::Round(($size - 2 * $margin) * $heights[$i]))
        $brush = New-Object System.Drawing.SolidBrush($colours[$i])
        $graphics.FillRectangle($brush, $left + $i * ($barWidth + $gap), $bottom - $barHeight, $barWidth, $barHeight)
        $brush.Dispose()
    }
    $graphics.Dispose()

    $stream = New-Object System.IO.MemoryStream
    $bitmap.Save($stream, [System.Drawing.Imaging.ImageFormat]::Png)
    $images += , $stream.ToArray()
    $bitmap.Dispose()
}

# ICO container with PNG-compressed entries.
$out = New-Object System.IO.MemoryStream
$writer = New-Object System.IO.BinaryWriter($out)
$writer.Write([uint16]0)
$writer.Write([uint16]1)
$writer.Write([uint16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $dimension = if ($sizes[$i] -ge 256) { 0 } else { $sizes[$i] }
    $writer.Write([byte]$dimension)
    $writer.Write([byte]$dimension)
    $writer.Write([byte]0)
    $writer.Write([byte]0)
    $writer.Write([uint16]1)
    $writer.Write([uint16]32)
    $writer.Write([uint32]$images[$i].Length)
    $writer.Write([uint32]$offset)
    $offset += $images[$i].Length
}
foreach ($image in $images) { $writer.Write($image) }
$writer.Flush()
[System.IO.File]::WriteAllBytes($target, $out.ToArray())
Write-Host "Wrote $target ($($out.Length) bytes)"
