# Лог платы в файл по мере прихода (сырые байты, без разбора) и команды
# авторежима: строки файла -Cmd уходят в порт, файл удаляется. Писать его
# целиком и переименованием (remote.sh), чтобы не прочитать половину.
#   powershell -File scripts\remote\capture_stream.ps1 -Seconds 1200 -Port COM3 -Out tmp\claude\x.log
param(
    [string]$Port = "COM3",
    [int]$Seconds = 1200,
    [string]$Out = "tmp\claude\stream.log",
    [int]$Baud = 115200,
    [string]$Cmd = "tmp\claude\remote_cmd.txt"
)
$sp = New-Object System.IO.Ports.SerialPort $Port, $Baud, "None", 8, "One"
$sp.ReadTimeout = 500
$sp.DtrEnable = $true
try { $sp.Open() } catch { Write-Output "ERROR: cannot open $Port -- $($_.Exception.Message)"; exit 1 }
$fs = [System.IO.File]::Open($Out, [System.IO.FileMode]::Create, [System.IO.FileAccess]::Write, [System.IO.FileShare]::ReadWrite)
$buf = New-Object byte[] 4096
$script:rx = ""
# CRC32 (как util::crc32 платы).
$crcTable = New-Object 'uint32[]' 256
for ($i = 0; $i -lt 256; $i++) { $c = [uint32]$i; for ($k = 0; $k -lt 8; $k++) { if ($c -band 1) { $c = [uint32](3988292384 -bxor ($c -shr 1)) } else { $c = [uint32]($c -shr 1) } }; $crcTable[$i] = $c }
function Crc32([byte[]]$d, [int]$off, [int]$n) {
    $c = [uint32]4294967295
    for ($i = $off; $i -lt $off + $n; $i++) { $c = [uint32]($crcTable[($c -bxor $d[$i]) -band 0xFF] -bxor ($c -shr 8)) }
    return [uint32]($c -bxor 4294967295)
}
function Note([string]$t) { $m = [System.Text.Encoding]::ASCII.GetBytes("## $t`n"); $fs.Write($m, 0, $m.Length); $fs.Flush() }
# Принятое - в журнал и в $script:rx для ожидания ответов.
function Pump {
    $want = $sp.BytesToRead
    if ($want -le 0) { return $false }
    if ($want -gt $buf.Length) { $want = $buf.Length }
    $got = $sp.Read($buf, 0, $want)
    if ($got -gt 0) { $fs.Write($buf, 0, $got); $fs.Flush(); $script:rx += [System.Text.Encoding]::ASCII.GetString($buf, 0, $got); if ($script:rx.Length -gt 8192) { $script:rx = $script:rx.Substring($script:rx.Length - 4096) } }
    return $true
}
function WaitFor([string]$pattern, [int]$ms) {
    $t = (Get-Date).AddMilliseconds($ms)
    while ((Get-Date) -lt $t) {
        [void](Pump)
        $m = [regex]::Match($script:rx, $pattern)
        if ($m.Success) { $script:rx = $script:rx.Substring($m.Index + $m.Length); return $m }
        Start-Sleep -Milliseconds 3
    }
    return $null
}
# @upload ЛОКАЛЬНЫЙ ТОМ ПУТЬ: fput, куски fd по 48 Б с подтверждением, fend.
function Upload([string]$local, [string]$vol, [string]$path) {
    if (-not (Test-Path $local)) { Note "upload fail no file $local"; return }
    $d = [System.IO.File]::ReadAllBytes((Resolve-Path $local))
    $script:rx = ""
    $sp.Write("fput $vol $path $($d.Length)`n")
    if (-not (WaitFor 'remote: fput ok' 4000)) { Note "upload fail fput $path"; return }
    $seq = 0
    for ($off = 0; $off -lt $d.Length; $off += 48) {
        $n = [Math]::Min(48, $d.Length - $off)
        $hex = -join ($d[$off..($off + $n - 1)] | ForEach-Object { $_.ToString('x2') })
        $crc = (Crc32 $d $off $n).ToString('x8')
        $ok = $false
        for ($try = 0; $try -lt 12 -and -not $ok; $try++) {
            $sp.Write("fd $seq $crc $hex`n")
            $m = WaitFor "remote: fd $seq (ok|bad|fail[^\r\n]*)\r?\n" 1000
            $ok = $m -ne $null -and $m.Groups[1].Value -eq 'ok'
        }
        if (-not $ok) { Note "upload fail chunk $seq of $path"; return }
        $seq++
    }
    $all = (Crc32 $d 0 $d.Length).ToString('x8')
    $sp.Write("fend $all`n")
    $m = WaitFor 'remote: fend (ok|fail[^\r\n]*)' 8000
    if ($m -ne $null -and $m.Groups[1].Value -eq 'ok') { Note "upload ok $path $($d.Length) bytes crc $all" } else { Note "upload fail fend $path" }
}
$deadline = (Get-Date).AddSeconds($Seconds)
while ((Get-Date) -lt $deadline) {
    $idle = $true
    try { if (Pump) { $idle = $false } } catch {}
    if (Test-Path $Cmd) {
        try {
            $lines = [System.IO.File]::ReadAllLines($Cmd)
            Remove-Item $Cmd
            foreach ($l in $lines) {
                if ($l.StartsWith('@upload ')) { $w = $l.Substring(8).Split(' ', 3); Upload $w[0] $w[1] $w[2]; continue }
                $sp.Write($l + "`n")
                $m = [System.Text.Encoding]::ASCII.GetBytes("## remote sent: $l`n"); $fs.Write($m, 0, $m.Length); $fs.Flush()
                Start-Sleep -Milliseconds 30
            }
        } catch {
            $m = [System.Text.Encoding]::ASCII.GetBytes("## remote send failed: $($_.Exception.Message)`n"); $fs.Write($m, 0, $m.Length); $fs.Flush()
        }
    }
    if ($idle) { Start-Sleep -Milliseconds 50 }
}
$fs.Close()
$sp.Close()
