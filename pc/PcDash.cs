using System;
using System.Collections.Generic;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Net;
using System.Net.NetworkInformation;
using System.Net.Sockets;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Windows.Forms;
using LibreHardwareMonitor.Hardware;

static class PcDash
{
    const int Port = 45454;
    const int MaxPacket = 1400;
    const string Ack = "PCDASH?";
    const int AckTimeoutSeconds = 6; // menor que o limite do 3DS, para o broadcast voltar antes de ele desistir
    const int SioUdpConnReset = -1744830452;
    const int StorageEverySeconds = 30; // SMART muda devagar e acorda HD parado

    static Computer pc;
    static long lastRx, lastTx;
    static DateTime lastNet;
    static volatile Dictionary<string, string> disks = new Dictionary<string, string>();
    static volatile string status = "Procurando o 3DS";

    [STAThread]
    static void Main()
    {
        AppDomain.CurrentDomain.UnhandledException += (s, e) =>
            File.WriteAllText(Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "pcdash-error.log"),
                DateTime.Now + "\r\n" + e.ExceptionObject);

        bool first;
        using (new Mutex(true, "PcDash3DS", out first))
        {
            if (!first) return;

            pc = new Computer
            {
                IsCpuEnabled = true,
                IsGpuEnabled = true,
                IsMemoryEnabled = true,
                IsMotherboardEnabled = true
            };
            pc.Open();

            var menu = new ContextMenuStrip();
            var ipItem = menu.Items.Add("IP");
            ipItem.Enabled = false;
            var statusItem = menu.Items.Add(status);
            statusItem.Enabled = false;
            menu.Opening += (s, e) => { ipItem.Text = "IP do PC: " + LocalIp(); statusItem.Text = status; };
            menu.Items.Add("Sair", null, (s, e) => Application.Exit());
            using (var tray = new NotifyIcon
            {
                Icon = SystemIcons.Application,
                Text = "PC Dash 3DS",
                ContextMenuStrip = menu,
                Visible = true
            })
            {
                tray.ShowBalloonTip(5000, "PC Dash 3DS", "Enviando dados. IP do PC: " + LocalIp(), ToolTipIcon.Info);
                new Thread(StorageLoop) { IsBackground = true }.Start();
                new Thread(Loop) { IsBackground = true }.Start();
                Application.Run();
                tray.Visible = false;
            }
        }
    }

    static void Loop()
    {
        using (var udp = new UdpClient(AddressFamily.InterNetwork))
        {
            udp.EnableBroadcast = true;
            // Sem isto o Windows derruba o socket quando o 3DS fecha o app (ICMP "port unreachable").
            udp.Client.IOControl(SioUdpConnReset, new byte[4], null);
            udp.Client.Bind(new IPEndPoint(IPAddress.Any, 0));

            IPEndPoint console = null;
            DateTime lastAck = DateTime.MinValue;
            for (;;)
            {
                while (udp.Available > 0)
                {
                    var from = new IPEndPoint(IPAddress.Any, 0);
                    if (Encoding.ASCII.GetString(udp.Receive(ref from)) != Ack) continue;
                    console = from;
                    lastAck = DateTime.UtcNow;
                }
                bool direct = console != null && (DateTime.UtcNow - lastAck).TotalSeconds < AckTimeoutSeconds;
                status = direct ? "3DS conectado: " + console.Address : "Procurando o 3DS";

                byte[] data = Encoding.UTF8.GetBytes(BuildPacket());
                // Broadcast serve para o 3DS achar o PC; depois vai direto, porque so o envio
                // direto e confirmado e retransmitido pelo Wi-Fi.
                var targets = direct ? new List<IPAddress> { console.Address } : BroadcastAddresses();
                foreach (IPAddress target in targets)
                {
                    try { udp.Send(data, data.Length, new IPEndPoint(target, Port)); }
                    catch (SocketException) { } // rede caiu; tenta de novo no proximo segundo
                }
                Thread.Sleep(1000);
            }
        }
    }

    // Thread e Computer proprios: um leitor de cartao ou HD que nao responde trava a chamada
    // por tempo indefinido, e isso nao pode parar os outros sensores.
    static void StorageLoop()
    {
        var storage = new Computer { IsStorageEnabled = true };
        storage.Open();
        for (;;)
        {
            var lines = new Dictionary<string, string>();
            int n = 0;
            foreach (var d in storage.Hardware.Take(4))
            {
                d.Update();
                float? temp = Find(d, SensorType.Temperature, ""), used = Find(d, SensorType.Load, "Used Space");
                lines["disk" + n + ".name"] = d.Name;
                if (temp.HasValue) lines["disk" + n + ".temp"] = temp.Value.ToString("0", CultureInfo.InvariantCulture);
                if (used.HasValue) lines["disk" + n + ".used"] = used.Value.ToString("0.#", CultureInfo.InvariantCulture);
                n++;
            }
            disks = lines;
            Thread.Sleep(StorageEverySeconds * 1000);
        }
    }

    static IEnumerable<NetworkInterface> LanInterfaces()
    {
        return NetworkInterface.GetAllNetworkInterfaces().Where(n =>
            n.OperationalStatus == OperationalStatus.Up &&
            n.GetIPProperties().GatewayAddresses.Any(g =>
                g.Address.AddressFamily == AddressFamily.InterNetwork && !g.Address.Equals(IPAddress.Any)));
    }

    static string LocalIp()
    {
        var ip = LanInterfaces().SelectMany(n => n.GetIPProperties().UnicastAddresses)
            .FirstOrDefault(a => a.Address.AddressFamily == AddressFamily.InterNetwork);
        return ip == null ? "sem rede" : ip.Address.ToString();
    }

    static List<IPAddress> BroadcastAddresses()
    {
        var result = new List<IPAddress>();
        foreach (var n in LanInterfaces())
            foreach (var a in n.GetIPProperties().UnicastAddresses)
            {
                if (a.Address.AddressFamily != AddressFamily.InterNetwork) continue;
                byte[] ip = a.Address.GetAddressBytes(), mask = a.IPv4Mask.GetAddressBytes();
                for (int i = 0; i < 4; i++) ip[i] |= (byte)~mask[i];
                result.Add(new IPAddress(ip));
            }
        return result;
    }

    static string BuildPacket()
    {
        var all = pc.Hardware.ToList();
        foreach (var h in all)
        {
            h.Update();
            foreach (var sub in h.SubHardware) sub.Update();
        }

        var sb = new StringBuilder("PCDASH1\n");
        Put(sb, "time", DateTime.Now.ToString("HH:mm"));
        Put(sb, "host", Environment.MachineName);
        Put(sb, "uptime", (float)(Uptime().TotalMinutes));

        var cpu = all.FirstOrDefault(h => h.HardwareType == HardwareType.Cpu);
        if (cpu != null)
        {
            Put(sb, "cpu.name", cpu.Name);
            Put(sb, "cpu.load", Find(cpu, SensorType.Load, "CPU Total"));
            Put(sb, "cpu.temp", Find(cpu, SensorType.Temperature, "Tctl", "Package", "Core"));
            Put(sb, "cpu.power", Find(cpu, SensorType.Power, "Package"));
            var clocks = cpu.Sensors.Where(s => s.SensorType == SensorType.Clock &&
                Regex.IsMatch(s.Name, @"Core #\d+$") && s.Value > 0).Select(s => s.Value.Value).ToList();
            if (clocks.Count > 0) Put(sb, "cpu.clock", clocks.Max());

            // A carga vem por thread e o clock por nucleo; mostra a media das threads de cada nucleo.
            var loads = cpu.Sensors.Where(s => s.SensorType == SensorType.Load && s.Value.HasValue)
                .Select(s => new { M = Regex.Match(s.Name, @"^CPU Core #(\d+)$"), V = s.Value.Value })
                .Where(x => x.M.Success).OrderBy(x => int.Parse(x.M.Groups[1].Value)).Select(x => x.V).ToList();
            int physical = cpu.Sensors.Count(s => s.SensorType == SensorType.Clock && Regex.IsMatch(s.Name, @"Core #\d+$"));
            int threads = physical > 0 && loads.Count % physical == 0 ? Math.Max(1, loads.Count / physical) : 1;
            int cores = Math.Min(16, loads.Count / threads);
            Put(sb, "cores", cores);
            for (int i = 0; i < cores; i++) Put(sb, "core" + i, loads.Skip(i * threads).Take(threads).Average());
        }

        var gpu = all.FirstOrDefault(h => h.HardwareType == HardwareType.GpuNvidia)
               ?? all.FirstOrDefault(h => h.HardwareType == HardwareType.GpuAmd)
               ?? all.FirstOrDefault(h => h.HardwareType == HardwareType.GpuIntel);
        if (gpu != null)
        {
            Put(sb, "gpu.name", gpu.Name);
            Put(sb, "gpu.load", Find(gpu, SensorType.Load, "GPU Core"));
            Put(sb, "gpu.temp", Find(gpu, SensorType.Temperature, "GPU Core"));
            Put(sb, "gpu.memtemp", Find(gpu, SensorType.Temperature, "Memory"));
            Put(sb, "gpu.power", Find(gpu, SensorType.Power, "Package", "GPU"));
            Put(sb, "gpu.clock", Find(gpu, SensorType.Clock, "GPU Core"));
            Put(sb, "gpu.memclock", Find(gpu, SensorType.Clock, "GPU Memory"));
            Put(sb, "gpu.fan", Find(gpu, SensorType.Fan, "GPU"));
            Put(sb, "vram.used", Find(gpu, SensorType.SmallData, "GPU Memory Used") / 1024);
            Put(sb, "vram.total", Find(gpu, SensorType.SmallData, "GPU Memory Total") / 1024);
        }

        var mem = all.Where(h => h.HardwareType == HardwareType.Memory).ToList();
        var ram = mem.FirstOrDefault(h => !h.Name.Contains("Virtual") && Find(h, SensorType.Data, "Memory Used").HasValue);
        if (ram != null)
        {
            float? used = Find(ram, SensorType.Data, "Memory Used");
            Put(sb, "ram.used", used);
            Put(sb, "ram.total", used + Find(ram, SensorType.Data, "Memory Available"));
        }


        PutNetwork(sb);

        var board = all.Where(h => h.HardwareType == HardwareType.Motherboard)
            .SelectMany(h => h.SubHardware).SelectMany(h => h.Sensors).ToList();
        int n = 0;
        foreach (var f in board.Where(s => s.SensorType == SensorType.Fan && s.Value > 0).Take(4))
        {
            Put(sb, "fan" + n + ".name", f.Name);
            Put(sb, "fan" + n++ + ".rpm", f.Value);
        }
        foreach (var t in board.Where(s => s.SensorType == SensorType.Temperature && s.Value > 0))
        {
            if (t.Name == "System") Put(sb, "board.temp", t.Value);
            if (t.Name.StartsWith("VRM")) Put(sb, "vrm.temp", t.Value);
        }

        foreach (var line in disks) Put(sb, line.Key, line.Value);
        return sb.ToString();
    }

    static void PutNetwork(StringBuilder sb)
    {
        var nic = LanInterfaces().FirstOrDefault();
        if (nic == null) return;
        var st = nic.GetIPv4Statistics();
        var now = DateTime.UtcNow;
        double secs = (now - lastNet).TotalSeconds;
        // Contador menor que o anterior = placa trocou ou reiniciou; pula essa amostra.
        if (lastNet != DateTime.MinValue && st.BytesReceived >= lastRx && st.BytesSent >= lastTx)
        {
            Put(sb, "net.down", (float)((st.BytesReceived - lastRx) / secs / 1024));
            Put(sb, "net.up", (float)((st.BytesSent - lastTx) / secs / 1024));
        }
        lastRx = st.BytesReceived;
        lastTx = st.BytesSent;
        lastNet = now;
    }

    [System.Runtime.InteropServices.DllImport("kernel32.dll")]
    static extern ulong GetTickCount64();

    static TimeSpan Uptime() { return TimeSpan.FromMilliseconds(GetTickCount64()); }

    // Primeiro sensor do tipo cujo nome contem um dos textos, na ordem de preferencia.
    static float? Find(IHardware h, SensorType type, params string[] names)
    {
        foreach (string name in names)
        {
            var s = h.Sensors.FirstOrDefault(x => x.SensorType == type && x.Value.HasValue && x.Name.Contains(name));
            if (s != null) return s.Value;
        }
        return null;
    }

    static void Put(StringBuilder sb, string key, float? value)
    {
        if (value.HasValue && !float.IsNaN(value.Value) && !float.IsInfinity(value.Value))
            Put(sb, key, value.Value.ToString("0.#", CultureInfo.InvariantCulture));
    }

    static void Put(StringBuilder sb, string key, string value)
    {
        string line = key + "=" + value.Trim() + "\n";
        if (Encoding.UTF8.GetByteCount(sb.ToString()) + Encoding.UTF8.GetByteCount(line) <= MaxPacket) sb.Append(line);
    }
}
