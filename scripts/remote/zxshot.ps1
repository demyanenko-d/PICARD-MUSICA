# Снимок экрана машины с конвертора zx-rgbi-to-vga-hdmi по его USB-порту:
# команда "$frame full", кадр как его захватил конвертор, в PNG.
#   powershell -NoProfile -File scripts\remote\zxshot.ps1 -Out tmp\claude\shot.png [-Port COM4] [-Scale 2] [-Crop]
# -Crop - без чёрных полей вокруг картинки. Формат ответа - print_serial_frame
# в src/serial_menu.c конвертора: строка "$frame <режим> <ширина> <высота>
# <шаг> <номер>", затем записи "пропуск, строка в RLE", затем "$ok".
param(
    [string]$Out = "tmp\claude\shot.png",
    [string]$Port = "COM4",
    [int]$Scale = 1,
    [switch]$Crop,
    [int]$TimeoutMs = 5000
)
Add-Type -AssemblyName System.Drawing

$sp = New-Object System.IO.Ports.SerialPort $Port, 115200, "None", 8, "One"
$sp.DtrEnable = $true
$sp.ReadTimeout = $TimeoutMs
try { $sp.Open() } catch { Write-Output "ERROR: cannot open $Port -- $($_.Exception.Message)"; exit 1 }

# Принятое копится в $buf, $pos - первый неразобранный байт.
$script:buf = New-Object byte[] 0
$script:pos = 0
$chunk = New-Object byte[] 65536
function Fill {
    $n = $sp.Read($chunk, 0, $chunk.Length)
    $rest = $script:buf.Length - $script:pos
    $nb = New-Object byte[] ($rest + $n)
    [Array]::Copy($script:buf, $script:pos, $nb, 0, $rest)
    [Array]::Copy($chunk, 0, $nb, $rest, $n)
    $script:buf = $nb
    $script:pos = 0
}
function NextByte {
    while ($script:pos -ge $script:buf.Length) { Fill }
    $b = $script:buf[$script:pos]
    $script:pos++
    return $b
}
function NextLine {
    $sb = New-Object System.Text.StringBuilder
    while ($true) {
        $b = NextByte
        if ($b -eq 10) { return $sb.ToString().TrimEnd("`r") }
        [void]$sb.Append([char]$b)
    }
}

try {
    $sp.DiscardInBuffer()
    $sp.Write("`$frame full`n")
    $head = $null
    for ($i = 0; $i -lt 200 -and $head -eq $null; $i++) {
        $l = NextLine
        if ($l.StartsWith('$frame ')) { $head = $l }
        elseif ($l.StartsWith('$err')) { Write-Output "ERROR: converter answered $l"; exit 1 }
    }
    if ($head -eq $null) { Write-Output "ERROR: no `$frame header"; exit 1 }
    $f = $head.Split(' ')
    $mode = [int]$f[1]; $w = [int]$f[2]; $h = [int]$f[3]; $stride = [int]$f[4]
    $mono = $mode -eq 3

    # Записи: пропуск 255 - 255 строк без строки; 0..254 - столько строк, затем
    # строка в RLE (если не дошли до конца). RLE: байт c < 0x80 - (c + 1) байт
    # как есть, c >= 0x80 - следующий байт (c - 0x80 + 3) раз.
    $data = New-Object byte[] ($stride * $h)
    $y = 0
    while ($y -lt $h) {
        $s = NextByte
        if ($s -eq 255) { $y += 255; continue }
        $y += $s
        if ($y -ge $h) { break }
        $at = $y * $stride
        $end = $at + $stride
        while ($at -lt $end) {
            $c = NextByte
            if ($c -lt 0x80) {
                for ($k = 0; $k -le $c; $k++) { $data[$at++] = NextByte }
            } else {
                $v = NextByte
                for ($k = 0; $k -lt $c - 0x80 + 3; $k++) { $data[$at++] = $v }
            }
        }
        $y++
    }
    $tail = NextLine
    if ($tail -ne '$ok') { Write-Output "WARNING: after the frame: '$tail'" }
} catch {
    Write-Output "ERROR: $($_.Exception.Message)"; exit 1
} finally {
    $sp.Close()
}

# Цвет точки: ниббл IRGB (младший - левая точка), уровень 0xCD или 0xFF;
# моно - бит на точку, старший - левая.
$idx = New-Object byte[] ($w * $h)
for ($yy = 0; $yy -lt $h; $yy++) {
    $row = $yy * $stride
    for ($x = 0; $x -lt $w; $x++) {
        if ($mono) { $c = (($data[$row + ($x -shr 3)] -shr (7 - ($x -band 7))) -band 1) * 15 }
        else { $c = ($data[$row + ($x -shr 1)] -shr (($x -band 1) * 4)) -band 15 }
        $idx[$yy * $w + $x] = $c
    }
}
$x0 = 0; $y0 = 0; $x1 = $w - 1; $y1 = $h - 1
if ($Crop) {
    $x0 = $w; $y0 = $h; $x1 = -1; $y1 = -1
    for ($yy = 0; $yy -lt $h; $yy++) {
        for ($x = 0; $x -lt $w; $x++) {
            if ($idx[$yy * $w + $x] -ne 0) {
                if ($x -lt $x0) { $x0 = $x }; if ($x -gt $x1) { $x1 = $x }
                if ($yy -lt $y0) { $y0 = $yy }; if ($yy -gt $y1) { $y1 = $yy }
            }
        }
    }
    if ($x1 -lt 0) { $x0 = 0; $y0 = 0; $x1 = $w - 1; $y1 = $h - 1 }
}
$cw = $x1 - $x0 + 1; $ch = $y1 - $y0 + 1
$pal = New-Object 'int[]' 16
for ($i = 0; $i -lt 16; $i++) {
    $lv = if ($i -band 8) { 255 } else { 205 }
    $r = if ($i -band 4) { $lv } else { 0 }; $g = if ($i -band 2) { $lv } else { 0 }; $b = if ($i -band 1) { $lv } else { 0 }
    $pal[$i] = [int](0xFF000000 -bor ($r -shl 16) -bor ($g -shl 8) -bor $b)
}
$ow = $cw * $Scale; $oh = $ch * $Scale
$px = New-Object 'int[]' ($ow * $oh)
for ($yy = 0; $yy -lt $oh; $yy++) {
    $sy = $y0 + [int][Math]::Floor($yy / $Scale)
    for ($x = 0; $x -lt $ow; $x++) {
        $px[$yy * $ow + $x] = $pal[$idx[$sy * $w + $x0 + [int][Math]::Floor($x / $Scale)]]
    }
}
$bmp = New-Object System.Drawing.Bitmap $ow, $oh, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
$rect = New-Object System.Drawing.Rectangle 0, 0, $ow, $oh
$bd = $bmp.LockBits($rect, [System.Drawing.Imaging.ImageLockMode]::WriteOnly, $bmp.PixelFormat)
[System.Runtime.InteropServices.Marshal]::Copy($px, 0, $bd.Scan0, $px.Length)
$bmp.UnlockBits($bd)
$full = [System.IO.Path]::GetFullPath($Out)
$bmp.Save($full, [System.Drawing.Imaging.ImageFormat]::Png)
$bmp.Dispose()
Write-Output "shot: $full ${ow}x${oh} (frame ${w}x${h}, mode $mode)"
