# Лог платы в файл по мере прихода (сырые байты, без разбора) и команды
# авторежима: строки файла -Cmd уходят в порт, файл удаляется. Писать его
# целиком и переименованием (remote.sh), чтобы не прочитать половину.
#   powershell -File scripts\remote\capture_stream.ps1 -Seconds 1200 -Port COM3 -Out tmp\claude\x.log
param(
    [string]$Port = "COM3",
    [int]$Seconds = 1200,
    [string]$Out = "tmp\claude\stream.log",
    [int]$Baud = 115200,
    [int]$UploadBaud = 921600,   # скорость порта на время @upload; 0 - не менять
    [string]$Cmd = "tmp\claude\remote_cmd.txt"
)
$sp = New-Object System.IO.Ports.SerialPort $Port, $Baud, "None", 8, "One"
$sp.ReadTimeout = 500
$sp.DtrEnable = $true
try { $sp.Open() } catch { Write-Output "ERROR: cannot open $Port -- $($_.Exception.Message)"; exit 1 }
$fs = [System.IO.File]::Open($Out, [System.IO.FileMode]::Create, [System.IO.FileAccess]::Write, [System.IO.FileShare]::ReadWrite)
$buf = New-Object byte[] 4096
$script:rx = ""
# CRC-32 стандартный (с финальной инверсией) и таймер Windows на 1 мс: без
# него каждая пауза ожидания - около 15 мс.
Add-Type -TypeDefinition @"
using System; using System.Runtime.InteropServices;
public static class CapUtil {
    static uint[] t;
    public static uint Crc32(byte[] d, int off, int n) {
        if (t == null) { t = new uint[256]; for (uint i = 0; i < 256; i++) { uint c = i; for (int k = 0; k < 8; k++) c = (c & 1) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1; t[i] = c; } }
        uint r = 0xFFFFFFFFu; for (int i = off; i < off + n; i++) r = t[(r ^ d[i]) & 0xFF] ^ (r >> 8); return r ^ 0xFFFFFFFFu;
    }
    [DllImport("winmm.dll")] public static extern uint timeBeginPeriod(uint ms);
}
"@
[void][CapUtil]::timeBeginPeriod(1)
$BlockBytes = 2048   # kRemoteBlockBytes платы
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
        [System.Threading.Thread]::Sleep(1)
    }
    return $null
}
# Скорость порта: fbaud, ответ на прежней, переход своего порта, ping на
# новой. Не ответила - назад на $Baud: плата вернётся сама через 10 с без строк.
function SetBaud([int]$rate) {
    $script:rx = ""
    $sp.Write("fbaud $rate`n")
    if (-not (WaitFor "remote: fbaud $rate" 3000)) { Note "baud ${rate}: no answer"; return $false }
    [System.Threading.Thread]::Sleep(100)   # плата переходит, когда ответ ушёл
    [void](Pump)
    $sp.BaudRate = $rate
    for ($i = 0; $i -lt 10; $i++) {
        $sp.Write("ping`n")
        if (WaitFor 'remote: pong' 300) { Note "baud $rate"; return $true }
    }
    Note "baud ${rate}: no pong, back to $Baud"
    $sp.BaudRate = $Baud
    for ($i = 0; $i -lt 30; $i++) { $sp.Write("ping`n"); if (WaitFor 'remote: pong' 500) { break } }
    return $false
}
# @upload ЛОКАЛЬНЫЙ ТОМ ПУТЬ: fput, блоки fb по $BlockBytes с подтверждением, fend.
function Upload([string]$local, [string]$vol, [string]$path) {
    if (-not (Test-Path $local)) { Note "upload fail no file $local"; return }
    $d = [System.IO.File]::ReadAllBytes((Resolve-Path $local))
    $t0 = Get-Date
    $script:rx = ""
    $sp.Write("fput $vol $path $($d.Length)`n")
    $m = WaitFor 'remote: fput (ok|fail)' 30000   # первая запись на флешку - до 10 с
    if ($m -eq $null -or $m.Groups[1].Value -ne 'ok') { Note "upload fail fput $path"; return }
    $seq = 0
    $wait = [int](1500 + $BlockBytes * 10000 / $sp.BaudRate * 2)
    for ($off = 0; $off -lt $d.Length; $off += $BlockBytes) {
        $n = [Math]::Min($BlockBytes, $d.Length - $off)
        $head = "fb $seq $n $(([CapUtil]::Crc32($d, $off, $n)).ToString('x8'))`n"
        $ok = $false
        for ($try = 0; $try -lt 8 -and -not $ok; $try++) {
            # Блок - только после байта 0x06: плата уже в цикле приёма.
            $script:rx = ""
            $sp.Write($head)
            if (WaitFor "\x06" 600) { $sp.Write($d, $off, $n) }
            $m = WaitFor "remote: fb $seq (ok|bad|fail)[^\r\n]*\r?\n" $wait
            $ok = $m -ne $null -and $m.Groups[1].Value -eq 'ok'
            if (-not $ok) { [System.Threading.Thread]::Sleep(50) }   # плата ждёт тишины после обрыва
        }
        if (-not $ok) { Note "upload fail block $seq of $path"; return }
        $seq++
    }
    $all = ([CapUtil]::Crc32($d, 0, $d.Length)).ToString('x8')
    $sp.Write("fend $all`n")
    $m = WaitFor 'remote: fend (ok|fail[^\r\n]*)' 8000
    $sec = ((Get-Date) - $t0).TotalSeconds
    if ($m -ne $null -and $m.Groups[1].Value -eq 'ok') { Note ("upload ok $path $($d.Length) bytes crc $all, {0:N1} s, {1:N1} KB/s at $($sp.BaudRate)" -f $sec, ($d.Length / 1024 / $sec)) } else { Note "upload fail fend $path" }
}
$deadline = (Get-Date).AddSeconds($Seconds)
while ((Get-Date) -lt $deadline) {
    $idle = $true
    try { if (Pump) { $idle = $false } } catch {}
    if (Test-Path $Cmd) {
        try {
            $lines = [System.IO.File]::ReadAllLines($Cmd)
            Remove-Item $Cmd
            $fast = $false
            foreach ($l in $lines) {
                if ($l.StartsWith('@upload ')) {
                    $w = $l.Substring(8).Split(' ', 3)
                    if (-not $fast -and $UploadBaud -gt $Baud -and $sp.BaudRate -eq $Baud) {
                        $fast = SetBaud $UploadBaud
                    }
                    Upload $w[0] $w[1] $w[2]; continue
                }
                $sp.Write($l + "`n")
                $m = [System.Text.Encoding]::ASCII.GetBytes("## remote sent: $l`n"); $fs.Write($m, 0, $m.Length); $fs.Flush()
                Start-Sleep -Milliseconds 30
            }
            # Без подтверждения - тоже на $Baud: плата вернётся сама через 10 с.
            if ($fast -and -not (SetBaud $Baud)) { $sp.BaudRate = $Baud }
        } catch {
            $m = [System.Text.Encoding]::ASCII.GetBytes("## remote send failed: $($_.Exception.Message)`n"); $fs.Write($m, 0, $m.Length); $fs.Flush()
        }
    }
    if ($idle) { Start-Sleep -Milliseconds 50 }
}
$fs.Close()
$sp.Close()
