// zxview: без аргументов - окно с живым захватом конвертора и сервер канала
// "zxview"; с --shot - снимок в PNG через канал окна, без окна - с порта.
using System;
using System.IO;
using System.IO.Pipes;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Windows.Forms;

namespace ZxView
{
    static class Program
    {
        public const string PipeName = "zxview";

        const string Usage =
            "usage: zxview                 live view window (pipe server \\\\.\\pipe\\zxview)\n" +
            "       zxview --shot <file.png> [--scale N] [--crop] [--port COMn] [--no-pipe]\n" +
            "         --crop     cut black margins, --scale integer upscale\n" +
            "         --port     converter port (default: USB VID 2E8A PID 000A)\n" +
            "         --no-pipe  do not ask a running window, open the port";

        [DllImport("kernel32.dll")] static extern uint GetConsoleProcessList(uint[] list, uint count);
        [DllImport("kernel32.dll")] static extern IntPtr GetConsoleWindow();
        [DllImport("kernel32.dll")] static extern bool FreeConsole();
        [DllImport("user32.dll")] static extern bool ShowWindow(IntPtr hwnd, int cmd);
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        static extern bool CreateProcess(string app, StringBuilder cmd, IntPtr pa, IntPtr ta, bool inherit, uint flags,
                                         IntPtr env, string dir, ref StartupInfo si, out ProcessInfo pi);
        [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
        [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
        struct StartupInfo { public int cb; public string r, desk, title; public int x, y, w, h, cw, ch, fill, flags; public short show, r2; public IntPtr r3, hin, hout, herr; }
        struct ProcessInfo { public IntPtr hp, ht; public int pid, tid; }

        [STAThread]
        static int Main(string[] args)
        {
            if (args.Length == 0 || args[0] == "--gui")
            {
                string port = args.Length >= 3 && args[1] == "--port" ? args[2] : null;
                bool shared = GetConsoleProcessList(new uint[4], 4) > 1;
                if (args.Length == 0 && shared)
                {
                    // запуск из терминала: окно отдельным процессом без наследования
                    // описателей, иначе ждущий вывода терминал ждёт и окно
                    var si = new StartupInfo { cb = Marshal.SizeOf<StartupInfo>() };
                    var cmd = new StringBuilder("\"" + Environment.ProcessPath + "\" --gui");
                    if (!CreateProcess(null, cmd, IntPtr.Zero, IntPtr.Zero, false, 0x08000000 /* CREATE_NO_WINDOW */, IntPtr.Zero, null, ref si, out var pi))
                    {
                        Console.Error.WriteLine("error: cannot start the window process, code " + Marshal.GetLastWin32Error());
                        return 1;
                    }
                    CloseHandle(pi.hp);
                    CloseHandle(pi.ht);
                    Console.WriteLine("zxview: window started, pid " + pi.pid);
                    return 0;
                }
                if (!shared) // своя консоль (запуск из проводника): спрятать
                    ShowWindow(GetConsoleWindow(), 0);
                FreeConsole();
                return Gui(port);
            }
            try
            {
                return Shot(args);
            }
            catch (Exception e)
            {
                Console.Error.WriteLine("error: " + e.Message);
                return 1;
            }
        }

        static int Gui(string port)
        {
            using (var single = new Mutex(true, @"Local\zxview_gui", out bool first))
            {
                if (!first)
                {
                    MessageBox.Show("zxview window is already running", "zxview");
                    return 1;
                }
                Application.EnableVisualStyles();
                Application.SetHighDpiMode(HighDpiMode.SystemAware);
                Application.Run(new ViewerForm(port));
            }
            return 0;
        }

        static int Shot(string[] args)
        {
            string outPath = null, port = null;
            int scale = 1;
            bool crop = false, noPipe = false;
            for (int i = 0; i < args.Length; i++)
            {
                string Val() => i + 1 < args.Length ? args[++i] : throw new ArgumentException(args[i] + " needs a value");
                switch (args[i])
                {
                    case "--shot": outPath = Val(); break;
                    case "--scale":
                        if (!int.TryParse(Val(), out scale) || scale < 1 || scale > 16)
                            throw new ArgumentException("--scale must be 1..16");
                        break;
                    case "--crop": crop = true; break;
                    case "--port": port = Val(); break;
                    case "--no-pipe": noPipe = true; break;
                    case "-h": case "--help": Console.WriteLine(Usage); return 0;
                    default: throw new ArgumentException("unknown argument " + args[i] + "\n" + Usage);
                }
            }
            if (outPath == null)
                throw new ArgumentException("--shot <file.png> is required\n" + Usage);

            Frame f = null;
            string via = null;
            if (!noPipe && port == null)
            {
                f = FromPipe(out string guiPort);
                if (f != null)
                    via = "pipe (window on " + guiPort + ")";
            }
            if (f == null)
            {
                using (var c = Converter.Open(port))
                {
                    f = c.Next(true);
                    via = "port " + c.Port;
                }
            }
            string full = Path.GetFullPath(outPath);
            var sz = f.SavePng(full, scale, crop);
            Console.WriteLine($"shot: {full} {sz.Width}x{sz.Height} (frame {f.W}x{f.H}, mode {f.Mode}, via {via})");
            return 0;
        }

        // Канал окна: запрос "shot\n", ответ "ok <mode> <w> <h> <no> <port> <fps>\n" и w * h байт
        // индексов цвета, либо "err <текст>\n". Окна нет - null.
        static Frame FromPipe(out string guiPort)
        {
            guiPort = null;
            using (var pc = new NamedPipeClientStream(".", PipeName, PipeDirection.InOut, PipeOptions.None))
            {
                try { pc.Connect(300); }
                catch (TimeoutException) { return null; }
                pc.ReadMode = PipeTransmissionMode.Byte;
                var req = Encoding.ASCII.GetBytes("shot\n");
                pc.Write(req, 0, req.Length);
                pc.Flush();
                var sb = new StringBuilder();
                for (int b; (b = pc.ReadByte()) != '\n';)
                {
                    if (b < 0 || sb.Length > 256)
                        throw new IOException("window closed the pipe");
                    sb.Append((char)b);
                }
                var head = sb.ToString().Split(' ');
                if (head[0] != "ok")
                    throw new IOException("window answered: " + sb);
                var f = new Frame { Mode = int.Parse(head[1]), W = int.Parse(head[2]), H = int.Parse(head[3]), No = uint.Parse(head[4]) };
                guiPort = head[5];
                f.Idx = new byte[f.W * f.H];
                for (int at = 0, n; at < f.Idx.Length; at += n)
                    if ((n = pc.Read(f.Idx, at, f.Idx.Length - at)) <= 0)
                        throw new IOException("pipe frame cut short");
                return f;
            }
        }
    }
}
