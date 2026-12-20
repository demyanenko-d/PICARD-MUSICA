// Окно: поток захвата ($frame full, дальше $frame с изменёнными строками),
// показ с целым увеличением, сервер канала со снимком последнего кадра.
using System;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.IO;
using System.IO.Pipes;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using System.Windows.Forms;

namespace ZxView
{
    sealed class ViewerForm : Form
    {
        sealed class View : Control
        {
            public Bitmap Image;
            public View() { DoubleBuffered = true; BackColor = Color.Black; }

            protected override void OnPaint(PaintEventArgs e)
            {
                var img = Image;
                if (img == null)
                    return;
                // целое увеличение; окно меньше кадра - уменьшение с сохранением пропорций
                double s = Math.Min((double)ClientSize.Width / img.Width, (double)ClientSize.Height / img.Height);
                if (s >= 1)
                    s = Math.Floor(s);
                int w = (int)(img.Width * s), h = (int)(img.Height * s);
                e.Graphics.InterpolationMode = InterpolationMode.NearestNeighbor;
                e.Graphics.PixelOffsetMode = PixelOffsetMode.Half;
                e.Graphics.DrawImage(img, (ClientSize.Width - w) / 2, (ClientSize.Height - h) / 2, w, h);
            }
        }

        readonly string portArg;
        readonly View view = new View();
        readonly ToolStripStatusLabel status = new ToolStripStatusLabel { Text = "starting", Spring = true, TextAlign = ContentAlignment.MiddleLeft };
        readonly Thread worker, pipeThread;
        volatile bool stop;
        volatile Frame latest;
        volatile string port = "-", fpsText = "0", statusText = "starting";
        int repaintPending;
        int[] px;

        public ViewerForm(string portArg)
        {
            this.portArg = portArg;
            Text = "zxview";
            view.Dock = DockStyle.Fill;
            var strip = new StatusStrip();
            strip.Items.Add(status);
            Controls.Add(view);
            Controls.Add(strip);
            // кадр 416x304 вдвое: поправка по размеру области после масштабирования формы (у полосы сразу есть текст - высота окончательная)
            Shown += (o, e) => BeginInvoke((Action)(() => ClientSize += new Size(416 * 2 - view.ClientSize.Width, 304 * 2 - view.ClientSize.Height)));
            worker = new Thread(CaptureLoop) { IsBackground = true, Name = "capture" };
            pipeThread = new Thread(PipeServer) { IsBackground = true, Name = "pipe" };
            worker.Start();
            pipeThread.Start();
        }

        protected override void OnFormClosing(FormClosingEventArgs e)
        {
            stop = true;
            worker.Join(3000); // порт закрывает поток захвата
            base.OnFormClosing(e);
        }

        void SetStatus(string s)
        {
            statusText = s;
            if (!stop && IsHandleCreated)
                BeginInvoke((Action)(() => { status.Text = s; Text = "zxview - " + s; }));
        }

        // Захват: переподключение раз в секунду; сбой разбора - кадр заново целиком.
        void CaptureLoop()
        {
            while (!IsHandleCreated && !stop)
                Thread.Sleep(20);
            while (!stop)
            {
                try
                {
                    using (var c = Converter.Open(portArg))
                    {
                        port = c.Port;
                        SetStatus(c.Port + " connected");
                        bool full = true;
                        int errors = 0, frames = 0;
                        long bytes = 0;
                        var sw = System.Diagnostics.Stopwatch.StartNew();
                        while (!stop)
                        {
                            Frame f;
                            try
                            {
                                f = c.Next(full);
                            }
                            catch (Exception e) when (e is TimeoutException || e is InvalidDataException)
                            {
                                if (++errors >= 5) // устройство молчит: переоткрыть порт
                                    throw new IOException("no answer: " + e.Message);
                                SetStatus(c.Port + " resync: " + e.Message);
                                Thread.Sleep(100);
                                c.Resync();
                                full = true;
                                continue;
                            }
                            full = false;
                            errors = 0;
                            latest = f;
                            frames++;
                            bytes += c.LastBytes;
                            if (Interlocked.Exchange(ref repaintPending, 1) == 0)
                                BeginInvoke((Action)Repaint);
                            if (sw.ElapsedMilliseconds >= 1000)
                            {
                                double fps = frames * 1000.0 / sw.ElapsedMilliseconds;
                                fpsText = fps.ToString("0.0", System.Globalization.CultureInfo.InvariantCulture);
                                SetStatus($"{c.Port}  {fpsText} fps  {bytes / frames} B/frame  {f.W}x{f.H} mode {f.Mode}  #{f.No}");
                                frames = 0;
                                bytes = 0;
                                sw.Restart();
                            }
                        }
                    }
                }
                catch (Exception e)
                {
                    latest = null; // старый кадр по каналу не отдавать
                    port = "-";
                    fpsText = "0";
                    SetStatus("waiting for converter: " + e.Message);
                    for (int i = 0; i < 10 && !stop; i++)
                        Thread.Sleep(100);
                }
            }
        }

        void Repaint()
        {
            Interlocked.Exchange(ref repaintPending, 0);
            var f = latest;
            if (f == null)
                return;
            if (px == null || px.Length != f.W * f.H)
                px = new int[f.W * f.H];
            for (int i = 0; i < px.Length; i++)
                px[i] = Frame.Palette[f.Idx[i]];
            var old = view.Image;
            view.Image = Frame.ToBitmap(px, f.W, f.H);
            old?.Dispose();
            view.Invalidate();
        }

        // Сервер канала: на каждое подключение - отдельная задача, ждущая следующего клиента не держит.
        void PipeServer()
        {
            while (!stop)
            {
                NamedPipeServerStream s = null;
                try
                {
                    s = new NamedPipeServerStream(Program.PipeName, PipeDirection.InOut, NamedPipeServerStream.MaxAllowedServerInstances,
                                                  PipeTransmissionMode.Byte, PipeOptions.Asynchronous | PipeOptions.CurrentUserOnly);
                    s.WaitForConnection();
                    var conn = s;
                    s = null;
                    Task.Run(() => Serve(conn));
                }
                catch (Exception)
                {
                    s?.Dispose();
                    Thread.Sleep(500);
                }
            }
        }

        async Task Serve(NamedPipeServerStream s)
        {
            using (s)
            using (var cts = new CancellationTokenSource(5000))
            {
                try
                {
                    var sb = new StringBuilder();
                    var one = new byte[1];
                    while (sb.Length < 64)
                    {
                        if (await s.ReadAsync(one, 0, 1, cts.Token) <= 0)
                            return;
                        if (one[0] == '\n')
                            break;
                        sb.Append((char)one[0]);
                    }
                    byte[] head;
                    Frame f = null;
                    if (sb.ToString().Trim() != "shot")
                        head = Encoding.ASCII.GetBytes("err unknown request\n");
                    else
                    {
                        // первого кадра ещё нет: подождать до 3 с
                        for (int i = 0; i < 30 && (f = latest) == null; i++)
                            await Task.Delay(100, cts.Token);
                        head = Encoding.ASCII.GetBytes(f == null ? "err no frame yet (" + statusText + ")\n"
                                                                 : $"ok {f.Mode} {f.W} {f.H} {f.No} {port} {fpsText}\n");
                    }
                    await s.WriteAsync(head, 0, head.Length, cts.Token);
                    if (f != null)
                        await s.WriteAsync(f.Idx, 0, f.Idx.Length, cts.Token);
                    await s.FlushAsync(cts.Token);
                    s.WaitForPipeDrain();
                }
                catch (Exception) { }
            }
        }
    }
}
