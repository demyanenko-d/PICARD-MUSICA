// SPDX-License-Identifier: MIT
// Окно моста ESP32-C3: устройства Bluetooth и сеть Wi-Fi.
// С модулем говорит bridge_bt_link.exe, лежащий рядом.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.IO.Ports;
using System.Text;
using System.Windows.Forms;

class Device {
    public string Address, Kind, Name = "", Look = "", State = "", About = "", Interval = "", Raw = "", Meaning = "", Count = "0", Rate = "0";
    public int Rssi;
    public bool Paired, Hid;
    public DateTime Heard;
    public int Number = -1;
    public ListViewItem Row;
}

class BridgeBt : Form {
    const int ScanSeconds = 60, GoneSeconds = 20;

    readonly ComboBox port_ = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, Width = 80 };
    readonly Button scan_ = MakeButton("Search"), connect_ = MakeButton("Connect"), disconnect_ = MakeButton("Disconnect"), forget_ = MakeButton("Forget");
    readonly CheckBox all_ = new CheckBox { Text = "Show all devices", AutoSize = true, Margin = new Padding(10, 8, 3, 3) };
    readonly Label link_ = new Label { AutoSize = true, Margin = new Padding(10, 9, 3, 3) };
    readonly ListView list_ = new ListView { Dock = DockStyle.Fill, View = View.Details, FullRowSelect = true, HideSelection = false, MultiSelect = false };
    readonly TextBox info_ = new TextBox { Dock = DockStyle.Fill, Multiline = true, ReadOnly = true, Font = new Font("Consolas", 10), BackColor = SystemColors.Window };
    readonly ListBox log_ = new ListBox { Dock = DockStyle.Fill, IntegralHeight = false };
    readonly Timer timer_ = new Timer { Interval = 500 };
    readonly Dictionary<string, Device> devices_ = new Dictionary<string, Device>();
    readonly string[] about_ = new string[16], name_ = new string[16];
    readonly ListView nets_ = new ListView { Dock = DockStyle.Fill, View = View.Details, FullRowSelect = true, HideSelection = false, MultiSelect = false };
    readonly Button find_ = MakeButton("Search"), join_ = MakeButton("Connect"), leave_ = MakeButton("Forget network");
    readonly TextBox ssid_ = new TextBox { Width = 200, Margin = new Padding(3, 6, 3, 3) };
    readonly TextBox pass_ = new TextBox { Width = 200, Margin = new Padding(3, 6, 3, 3), UseSystemPasswordChar = true };
    readonly Label net_ = new Label { Dock = DockStyle.Bottom, Height = 110, Font = new Font("Consolas", 10), Padding = new Padding(6) };
    string life_ = "0", joined_ = "";
    bool finding_;
    Process helper_;
    bool scanning_, up_;

    static Button MakeButton(string text) { return new Button { Text = text, AutoSize = true, Height = 28 }; }

    BridgeBt(string port) {
        Text = "Picard bridge";
        ClientSize = new Size(900, 560);
        StartPosition = FormStartPosition.CenterScreen;

        var top = new FlowLayoutPanel { Dock = DockStyle.Top, Height = 34, WrapContents = false };
        top.Controls.AddRange(new Control[] { port_, link_ });
        var bar = new FlowLayoutPanel { Dock = DockStyle.Top, Height = 38, WrapContents = false };
        bar.Controls.AddRange(new Control[] { scan_, connect_, disconnect_, forget_, all_ });
        list_.Columns.Add("Name", 230);
        list_.Columns.Add("Type", 90);
        list_.Columns.Add("Signal", 80);
        list_.Columns.Add("Heard", 90);
        list_.Columns.Add("Address", 150);
        list_.Columns.Add("State", 200);
        var bottom = new SplitContainer { Dock = DockStyle.Fill, Orientation = Orientation.Vertical };
        bottom.Panel1.Controls.Add(info_);
        bottom.Panel2.Controls.Add(log_);
        var main = new SplitContainer { Dock = DockStyle.Fill, Orientation = Orientation.Horizontal };
        main.Panel1.Controls.Add(list_);
        main.Panel2.Controls.Add(bottom);
        var bluetooth = new TabPage("Bluetooth");
        bluetooth.Controls.Add(main);
        bluetooth.Controls.Add(bar);
        var tabs = new TabControl { Dock = DockStyle.Fill };
        tabs.TabPages.Add(bluetooth);
        tabs.TabPages.Add(MakeWifi());
        Controls.Add(tabs);
        Controls.Add(top);

        port_.Items.AddRange(SerialPort.GetPortNames());
        if (port != null && !port_.Items.Contains(port)) port_.Items.Add(port);
        port_.SelectedItem = port ?? "COM5";
        port_.SelectedIndexChanged += delegate { Open(); };
        scan_.Click += delegate { Say(scanning_ ? "scan 0" : "scan " + ScanSeconds); SetScan(!scanning_); };
        connect_.Click += delegate { Ask("connect"); };
        disconnect_.Click += delegate { Ask("disconnect"); };
        forget_.Click += delegate { Ask("forget"); };
        list_.DoubleClick += delegate { Ask("connect"); };
        list_.SelectedIndexChanged += delegate { ShowInfo(); };
        all_.CheckedChanged += delegate { ShowList(); };
        timer_.Tick += delegate { ShowList(); };
        FormClosed += delegate { Close(helper_); };
        Shown += delegate {
            main.SplitterDistance = main.Height * 55 / 100;
            bottom.SplitterDistance = bottom.Width * 60 / 100;
            Open();
            timer_.Start();
        };
    }

    TabPage MakeWifi() {
        var bar = new FlowLayoutPanel { Dock = DockStyle.Top, Height = 38, WrapContents = false };
        bar.Controls.AddRange(new Control[] { find_, Caption("Network"), ssid_, Caption("Password"), pass_, join_, leave_ });
        nets_.Columns.Add("Network", 300);
        nets_.Columns.Add("Signal", 90);
        nets_.Columns.Add("Channel", 80);
        nets_.Columns.Add("Password", 90);
        nets_.SelectedIndexChanged += delegate { if (nets_.SelectedItems.Count != 0) ssid_.Text = nets_.SelectedItems[0].Text; };
        nets_.DoubleClick += delegate { pass_.Focus(); };
        find_.Click += delegate {
            nets_.Items.Clear();
            finding_ = true;
            Say("wifiscan");
            ShowWifi();
        };
        join_.Click += delegate { Join(); };
        pass_.KeyDown += (sender, e) => { if (e.KeyCode == Keys.Enter && join_.Enabled) Join(); };
        ssid_.TextChanged += delegate { ShowWifi(); };
        leave_.Click += delegate {
            Log("forget network " + joined_);
            Say("wifijoin\t\t");
        };
        var page = new TabPage("Wi-Fi");
        page.Controls.Add(nets_);
        page.Controls.Add(net_);
        page.Controls.Add(bar);
        return page;
    }

    static Label Caption(string text) { return new Label { Text = text, AutoSize = true, Margin = new Padding(10, 9, 0, 3) }; }

    void Join() {
        Log("connect to network " + ssid_.Text);
        Say("wifijoin\t" + ssid_.Text + "\t" + pass_.Text);
        pass_.Text = "";
    }

    void ShowWifi() {
        find_.Enabled = up_ && !finding_;
        find_.Text = finding_ ? "Searching..." : "Search";
        join_.Enabled = up_ && ssid_.Text != "" && life_ != "1";
        leave_.Enabled = up_ && joined_ != "";
    }

    void TakeWifi(string[] f) {
        string[] life = { "not connected", "connecting", "connected", "cannot connect" };
        string[] why = { "", "no answer in time", "wrong password", "network not found", "refused" };
        string state = life[int.Parse(f[1])] + (f[2] != "0" ? ": " + why[int.Parse(f[2])] + ", code " + f[10] : "");
        if (f[1] != life_ || f[5] != joined_) Log("Wi-Fi " + f[5] + ": " + state);
        life_ = f[1];
        joined_ = f[5];
        net_.Text = "Network  " + (f[5] != "" ? f[5] : "not set") + "\r\nState    " + state +
                    (f[1] != "2" ? "" : "\r\nSignal   " + f[3] + " dBm, channel " + f[4] + "\r\nAddress  " + f[6] + ", mask " + f[8] + ", gateway " + f[7]) +
                    "\r\nMAC      " + f[9];
        ShowWifi();
    }

    // Помощник.

    static void Close(Process p) {
        if (p == null) return;
        try {
            p.StandardInput.Close();
            if (!p.WaitForExit(1500)) p.Kill();
        } catch (Exception) {
        }
    }

    void Open() {
        Close(helper_);
        helper_ = null;
        up_ = false;
        finding_ = false;
        net_.Text = "";
        ShowWifi();
        SetScan(false);
        devices_.Clear();
        list_.Items.Clear();
        if (port_.SelectedItem == null) {
            Log("choose the port of the module");
            ShowList();
            return;
        }
        var start = new ProcessStartInfo(Path.Combine(Path.GetDirectoryName(typeof(BridgeBt).Assembly.Location), "bridge_bt_link.exe"), (string)port_.SelectedItem) {
            UseShellExecute = false, CreateNoWindow = true, RedirectStandardInput = true, RedirectStandardOutput = true, StandardOutputEncoding = Encoding.UTF8
        };
        try {
            var p = Process.Start(start);
            helper_ = p;
            p.OutputDataReceived += (sender, e) => {
                if (e.Data == null || !IsHandleCreated) return;
                try {
                    BeginInvoke((Action)delegate { if (p == helper_) Take(e.Data.Split('\t')); });
                } catch (InvalidOperationException) { // окно закрывается
                }
            };
            p.BeginOutputReadLine();
        } catch (Exception e) {
            Log(e.Message);
        }
        ShowList();
    }

    void Say(string line) {
        try {
            if (helper_ == null) return;
            var bytes = Encoding.UTF8.GetBytes(line + "\n"); // имена сетей бывают не латиницей
            helper_.StandardInput.BaseStream.Write(bytes, 0, bytes.Length);
            helper_.StandardInput.BaseStream.Flush();
        } catch (IOException) {
            Log("no link to the module");
        }
    }

    void Ask(string what) {
        var d = Selected();
        if (d == null) return;
        Log(what + " " + Title(d));
        Say(what + " " + d.Address + " " + d.Kind);
        SetScan(false); // модуль прекращает поиск сам
        if (what == "connect") d.State = "connecting...";
        if (what == "forget") {
            d.Paired = false;
            d.State = "";
        }
        ShowList();
    }

    void Take(string[] f) {
        switch (f[0]) {
        case "link":
            up_ = f[1] == "up";
            Log(up_ ? "module connected" : "module lost");
            finding_ = false;
            ShowWifi();
            break;
        case "scan": SetScan(false); break;
        case "wifi": TakeWifi(f); break;
        case "net": nets_.Items.Add(new ListViewItem(new[] { f[4] != "" ? f[4] : "(hidden)", f[2] + " dBm", f[3], f[1] == "1" ? "yes" : "no" })); break;
        case "nets":
            finding_ = false;
            ShowWifi();
            break;
        case "error": Log(f[1]); break;
        case "seen": {
            var d = Get(f[1], f[2]);
            d.Rssi = int.Parse(f[3]);
            d.Paired = f[4] == "1";
            d.Hid |= f[5] == "1";
            if (f[6] != "0") d.Look = Look(int.Parse(f[6]));
            if (f[7] != "") d.Name = f[7];
            if (d.Rssi != 0) d.Heard = DateTime.Now;
            break;
        }
        case "device":
            // Чьё это, скажет следующее за ним state.
            about_[int.Parse(f[1])] = string.Format("VID:PID     {0}:{1}, version {2}\r\nDescriptor  {3} bytes", f[2], f[3], f[4], f[5]);
            name_[int.Parse(f[1])] = f[6];
            break;
        case "state": {
            var d = Get(f[2], f[3]);
            foreach (var x in devices_.Values) {
                if (x != d && x.Number == int.Parse(f[1])) x.Number = -1;
            }
            d.Number = int.Parse(f[1]);
            d.Interval = string.Format("every {0} ms, may skip {1}", f[6], f[7]);
            if (d.State != f[4]) Log(Title(d) + ": " + f[4] + (f[5] != "0" ? ", code " + f[5] : ""));
            d.State = f[4];
            if (f[4] == "ready") {
                d.Paired = d.Hid = true;
                d.About = about_[d.Number] ?? "";
                if (!string.IsNullOrEmpty(name_[d.Number])) d.Name = name_[d.Number];
            }
            if (f[4] == "lost" || f[4] == "failed") d.Number = -1;
            ShowList();
            break;
        }
        case "report":
            foreach (var d in devices_.Values) {
                if (d.Number != int.Parse(f[1])) continue;
                d.Count = f[2];
                d.Rate = f[3];
                d.Raw = f[4];
                d.Meaning = f[5];
            }
            ShowInfo();
            break;
        }
    }

    Device Get(string address, string kind) {
        Device d;
        if (!devices_.TryGetValue(address, out d)) {
            d = new Device { Address = address };
            devices_[address] = d;
        }
        d.Kind = kind;
        return d;
    }

    static string Look(int look) {
        switch (look) {
        case 0x03C1: return "keyboard";
        case 0x03C2: return "mouse";
        case 0x03C3: return "joystick";
        case 0x03C4: return "gamepad";
        default: return look >> 6 == 0x03C0 >> 6 ? "HID" : "";
        }
    }

    static string Title(Device d) { return d.Name != "" ? d.Name : d.Address; }

    // Показ.

    Device Selected() { return list_.SelectedItems.Count != 0 ? (Device)list_.SelectedItems[0].Tag : null; }

    void SetScan(bool on) {
        scanning_ = on;
        scan_.Text = on ? "Stop search" : "Search";
    }

    void Log(string line) {
        log_.Items.Add(DateTime.Now.ToString("HH:mm:ss  ") + line);
        log_.TopIndex = log_.Items.Count - 1;
    }

    static void Set(ListViewItem row, int column, string text) {
        if (row.SubItems[column].Text != text) row.SubItems[column].Text = text;
    }

    void ShowList() {
        var gone = new List<string>();
        int hidden = 0;
        foreach (var d in devices_.Values) {
            var age = (DateTime.Now - d.Heard).TotalSeconds;
            bool live = d.Number >= 0 || d.State == "connecting...";
            bool show = (d.Hid || all_.Checked) && (d.Paired || live || age < GoneSeconds);
            if (!show && d.Row != null) {
                list_.Items.Remove(d.Row);
                d.Row = null;
            }
            if (!d.Paired && !live && age >= GoneSeconds) gone.Add(d.Address);
            if (!show && age < GoneSeconds) ++hidden;
            if (!show) continue;
            if (d.Row == null) {
                d.Row = new ListViewItem(new[] { "", "", "", "", "", "" }) { Tag = d };
                list_.Items.Add(d.Row);
            }
            bool heard = d.Heard != default(DateTime);
            Set(d.Row, 0, d.Name != "" ? d.Name : "(no name)");
            Set(d.Row, 1, d.Look != "" ? d.Look : d.Hid ? "HID" : "");
            Set(d.Row, 2, heard ? d.Rssi + " dBm" : "");
            Set(d.Row, 3, d.State == "ready" ? "" : heard ? (int)age + " s ago" : "not heard");
            Set(d.Row, 4, d.Address);
            Set(d.Row, 5, (d.State == "ready" ? "CONNECTED" : d.State) + (d.Paired && d.State != "ready" ? (d.State != "" ? ", " : "") + "paired" : ""));
        }
        foreach (var address in gone) {
            devices_.Remove(address);
        }
        link_.Text = !up_ ? "No link to the module" : (scanning_ ? "Searching..." : "Module connected") + (hidden != 0 ? "  (" + hidden + " other devices hidden)" : "");
        link_.ForeColor = up_ ? Color.DarkGreen : Color.DarkRed;
        ShowInfo();
    }

    void ShowInfo() {
        var d = Selected();
        scan_.Enabled = up_;
        connect_.Enabled = up_ && d != null && d.Number < 0;
        disconnect_.Enabled = up_ && d != null && d.Number >= 0;
        forget_.Enabled = up_ && d != null && d.Paired;
        string s = "Press Search, switch the device to Bluetooth LE pairing,\r\nselect it in the list and press Connect.";
        if (d != null) {
            s = Title(d) + "\r\nAddress     " + d.Address + (d.Kind == "0" ? " (public)" : " (random)");
            if (d.About != "") s += "\r\n" + d.About;
            if (d.State == "ready") {
                s += "\r\nPolled      " + d.Interval + "\r\nReports     " + d.Count + ", " + d.Rate + " per second\r\n\r\nLast        " + d.Raw + "\r\nMeans       " + d.Meaning;
            }
        }
        if (info_.Text != s) info_.Text = s;
    }

    [STAThread]
    static void Main(string[] args) {
        Application.EnableVisualStyles();
        Application.Run(new BridgeBt(args.Length != 0 ? args[0] : null));
    }
}
