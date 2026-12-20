// Конвертор zx-rgbi-to-vga-hdmi по USB CDC: поиск порта, команда $frame,
// разбор ответа (print_serial_frame в src/serial_menu.c конвертора).
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Imaging;
using System.IO;
using System.IO.Ports;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32;

namespace ZxView
{
    // Кадр: индекс цвета IRGB на точку, w * h байт.
    sealed class Frame
    {
        public int Mode, W, H;
        public uint No;
        public byte[] Idx;

        // Без чёрных полей (crop), увеличение в scale раз, PNG.
        public Size SavePng(string path, int scale, bool crop)
        {
            int x0 = 0, y0 = 0, x1 = W - 1, y1 = H - 1;
            if (crop)
            {
                x0 = W; y0 = H; x1 = -1; y1 = -1;
                for (int y = 0; y < H; y++)
                    for (int x = 0; x < W; x++)
                        if (Idx[y * W + x] != 0)
                        {
                            if (x < x0) x0 = x;
                            if (x > x1) x1 = x;
                            if (y < y0) y0 = y;
                            if (y > y1) y1 = y;
                        }
                if (x1 < 0) { x0 = 0; y0 = 0; x1 = W - 1; y1 = H - 1; }
            }
            int ow = (x1 - x0 + 1) * scale, oh = (y1 - y0 + 1) * scale;
            var px = new int[ow * oh];
            for (int y = 0; y < oh; y++)
            {
                int row = (y0 + y / scale) * W + x0;
                for (int x = 0; x < ow; x++)
                    px[y * ow + x] = Palette[Idx[row + x / scale]];
            }
            using (var bmp = ToBitmap(px, ow, oh))
                bmp.Save(path, ImageFormat.Png);
            return new Size(ow, oh);
        }

        public static Bitmap ToBitmap(int[] px, int w, int h)
        {
            var bmp = new Bitmap(w, h, PixelFormat.Format32bppArgb);
            var bd = bmp.LockBits(new Rectangle(0, 0, w, h), ImageLockMode.WriteOnly, bmp.PixelFormat);
            for (int y = 0; y < h; y++) // шаг строки Bitmap может быть больше w * 4
                Marshal.Copy(px, y * w, bd.Scan0 + y * bd.Stride, w);
            bmp.UnlockBits(bd);
            return bmp;
        }

        // IRGB: уровень 0xFF с I, иначе 0xCD
        public static readonly int[] Palette = MakePalette();
        static int[] MakePalette()
        {
            var p = new int[16];
            for (int i = 0; i < 16; i++)
            {
                int lv = (i & 8) != 0 ? 255 : 205;
                int r = (i & 4) != 0 ? lv : 0, g = (i & 2) != 0 ? lv : 0, b = (i & 1) != 0 ? lv : 0;
                p[i] = unchecked((int)0xFF000000) | (r << 16) | (g << 8) | b;
            }
            return p;
        }
    }

    sealed class Converter : IDisposable
    {
        const string VidPid = "VID_2E8A&PID_000A"; // конвертор; PID_000C - журнал платы, не трогать

        readonly SerialPort sp;
        readonly byte[] buf = new byte[65536];
        int pos, len;
        long consumed; // разобрано байт с открытия
        byte[] raw; // кадр как у конвертора: stride байт на строку
        int mode = -1, w, h, stride;
        public string Port { get; }
        public int LastBytes { get; private set; } // байт в ответе последнего кадра

        Converter(string port)
        {
            Port = port;
            sp = new SerialPort(port, 115200, Parity.None, 8, StopBits.One) { DtrEnable = true, ReadTimeout = 2000, WriteTimeout = 2000 };
            try { sp.Open(); }
            catch (UnauthorizedAccessException) { throw new IOException(port + " is busy (another program holds it)"); }
        }

        public void Dispose() => sp.Dispose();

        // Порт задан или найден по VID/PID; из нескольких - тот, что отвечает на $get.
        public static Converter Open(string port)
        {
            if (port != null)
                return new Converter(port);
            var found = FindPorts();
            if (found.Count == 0)
                throw new IOException("converter not found (USB VID 2E8A PID 000A)");
            if (found.Count == 1)
                return new Converter(found[0]);
            foreach (var p in found)
            {
                Converter c = null;
                try
                {
                    c = new Converter(p);
                    if (c.Probe())
                        return c;
                }
                catch (Exception) { }
                c?.Dispose();
            }
            throw new IOException("no converter answered $get on " + string.Join(", ", found));
        }

        // COM-порты устройств VID_2E8A&PID_000A из реестра, только присутствующие.
        public static List<string> FindPorts()
        {
            var present = new HashSet<string>(SerialPort.GetPortNames(), StringComparer.OrdinalIgnoreCase);
            var res = new List<string>();
            using (var usb = Registry.LocalMachine.OpenSubKey(@"SYSTEM\CurrentControlSet\Enum\USB"))
            {
                if (usb == null)
                    return res;
                foreach (var dev in usb.GetSubKeyNames())
                {
                    if (!dev.StartsWith(VidPid, StringComparison.OrdinalIgnoreCase))
                        continue;
                    using (var dk = usb.OpenSubKey(dev))
                        foreach (var inst in dk.GetSubKeyNames())
                            using (var pk = dk.OpenSubKey(inst + @"\Device Parameters"))
                                if (pk?.GetValue("PortName") is string name && present.Contains(name) && !res.Contains(name))
                                    res.Add(name);
                }
            }
            return res;
        }

        // $get: в ответе есть строка fw=...
        bool Probe()
        {
            sp.ReadTimeout = 1000;
            Resync();
            sp.Write("$get\n");
            try
            {
                for (int i = 0; i < 200; i++)
                {
                    var l = NextLine();
                    if (l.StartsWith("fw="))
                        return true;
                    if (l.StartsWith("$ok") || l.StartsWith("$err"))
                        return false;
                }
            }
            catch (TimeoutException) { }
            finally { sp.ReadTimeout = 2000; }
            return false;
        }

        // Сброс принятого: после ошибки середина ответа неизвестна.
        public void Resync()
        {
            sp.DiscardInBuffer();
            pos = len = 0;
        }

        byte NextByte()
        {
            if (pos == len)
            {
                len = sp.Read(buf, 0, buf.Length);
                pos = 0;
            }
            consumed++;
            return buf[pos++];
        }

        string NextLine()
        {
            var sb = new StringBuilder();
            for (byte b; (b = NextByte()) != 10;)
                if (sb.Length < 4096)
                    sb.Append((char)b);
            return sb.ToString().TrimEnd('\r');
        }

        // Кадр: full - все строки, иначе только изменённые с прошлого $frame.
        public Frame Next(bool full)
        {
            sp.Write(full ? "$frame full\n" : "$frame\n");
            long from = consumed;
            string head = null;
            for (int i = 0; i < 200 && head == null; i++)
            {
                var l = NextLine();
                if (l.StartsWith("$frame "))
                    head = l;
                else if (l.StartsWith("$err"))
                    throw new InvalidDataException("converter answered " + l);
            }
            if (head == null)
                throw new InvalidDataException("no $frame header");
            var f = head.Split(' ');
            int nm, nw, nh, ns;
            uint no;
            if (f.Length < 6 || !int.TryParse(f[1], out nm) || !int.TryParse(f[2], out nw) || !int.TryParse(f[3], out nh)
                || !int.TryParse(f[4], out ns) || !uint.TryParse(f[5], out no)
                || nw <= 0 || nh <= 0 || nw > 2048 || nh > 2048 || ns < (nm == 3 ? (nw + 7) / 8 : (nw + 1) / 2) || ns > 4096)
                throw new InvalidDataException("bad header: " + head);
            if (raw == null || nm != mode || nw != w || nh != h || ns != stride)
            {
                if (!full) // конвертор сам шлёт все строки при смене режима; иначе кадр неполный
                    throw new InvalidDataException("frame format changed in a delta");
                raw = new byte[ns * nh];
                mode = nm; w = nw; h = nh; stride = ns;
            }

            // Записи: пропуск 255 - 255 строк без строки; 0..254 - столько строк,
            // затем строка в RLE: c < 0x80 - (c + 1) байт как есть, иначе байт (c - 0x80 + 3) раз.
            for (int y = 0; y < h;)
            {
                int s = NextByte();
                y += s;
                if (s == 255 || y >= h)
                    continue;
                int at = y * stride, end = at + stride;
                while (at < end)
                {
                    int c = NextByte();
                    if (c < 0x80)
                    {
                        if (at + c + 1 > end) throw new InvalidDataException("RLE overruns line " + y);
                        for (int k = 0; k <= c; k++) raw[at++] = NextByte();
                    }
                    else
                    {
                        int n = c - 0x80 + 3;
                        if (at + n > end) throw new InvalidDataException("RLE overruns line " + y);
                        byte v = NextByte();
                        for (int k = 0; k < n; k++) raw[at++] = v;
                    }
                }
                y++;
            }
            var tail = NextLine();
            if (tail != "$ok")
                throw new InvalidDataException("after the frame: '" + tail + "'");
            LastBytes = (int)(consumed - from);
            return Decode(no);
        }

        Frame Decode(uint no)
        {
            var idx = new byte[w * h];
            bool mono = mode == 3; // бит на точку, старший - левая; иначе ниббл, младший - левая
            for (int y = 0; y < h; y++)
            {
                int row = y * stride, o = y * w;
                for (int x = 0; x < w; x++)
                    idx[o + x] = mono ? (byte)(((raw[row + (x >> 3)] >> (7 - (x & 7))) & 1) * 15)
                                      : (byte)((raw[row + (x >> 1)] >> ((x & 1) * 4)) & 15);
            }
            return new Frame { Mode = mode, W = w, H = h, No = no, Idx = idx };
        }
    }
}
