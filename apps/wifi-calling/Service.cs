// SPDX-License-Identifier: MIT
// Wi-Fi calling as a Windows service: while Wi-Fi is connected and the option is on it holds the driver's pipe, tells the
// modem of the link and carries its packets (Op8Carry); a changed link or option ends that session and starts another.
// Each card has its own option (the modem keeps its Wi-Fi settings for each subscription): 0 off,
// 1 cellular first, 2 Wi-Fi first. Asked and set over the pipe Op8WifiCalling (one byte in: 0xFF asks, else the slot in the upper
// four bits and the option; four out: option and stage of slot 1, then of slot 2) and kept in HKLM\SOFTWARE\Op8\WifiCalling,
// values Mode1 (missing: the older Mode) and Mode2 (missing: 0). Which card is which subscription is asked from the driver.
using System;
using System.IO;
using System.IO.Pipes;
using System.Net.NetworkInformation;
using System.Security.AccessControl;
using System.Security.Principal;
using System.ServiceProcess;
using System.Threading;
using Microsoft.Win32;

public sealed class Op8WifiCalling : ServiceBase {
    readonly AutoResetEvent wake = new AutoResetEvent(false);
    volatile bool stop;
    readonly int[] stage = new int[2]; // each slot's: 0 off, 1 no usable Wi-Fi, 2 waiting for the modem, 3 its tunnel stands
    readonly byte[] phone = new byte[256]; bool known; // the driver's phone state (of the working thread)
    Thread work;

    static void Main() { Run(new Op8WifiCalling { ServiceName = "Op8WifiCalling" }); }

    protected override void OnStart(string[] args) {
        NetworkChange.NetworkAddressChanged += (s, e) => wake.Set();
        work = new Thread(Work) { IsBackground = true, Name = "Op8WifiCalling" };
        work.Start();
        new Thread(Ask) { IsBackground = true, Name = "Op8WifiCalling option" }.Start();
        new Thread(Names) { IsBackground = true, Name = "Op8WifiCalling names" }.Start();
    }
    protected override void OnStop() {
        stop = true;
        wake.Set();
        RequestAdditionalTime(15000); // (Wi-Fi is told gone and the modem's closing requests are answered)
        work.Join(14000);
        Op8Second.Close();
    }

    static int Mode(int slot) {
        using (RegistryKey k = Registry.LocalMachine.OpenSubKey(@"SOFTWARE\Op8\WifiCalling")) {
            object v = k == null ? null : k.GetValue("Mode" + slot) ?? (slot == 1 ? k.GetValue("Mode") : null);
            return v is int && (int)v >= 0 && (int)v <= 2 ? (int)v : 0;
        }
    }
    static void Keep(int slot, int mode) {
        using (RegistryKey k = Registry.LocalMachine.CreateSubKey(@"SOFTWARE\Op8\WifiCalling")) k.SetValue("Mode" + slot, mode, RegistryValueKind.DWord);
    }
    // The option of the card that is the modem's subscription 1 or 2; 0 while the driver does not say which that is.
    int Wish(int sub) {
        for (int i = 0; known && i < 2; i++) if (phone[220 + 2 * i] == sub) return Mode(i + 1);
        return 0;
    }
    // A tunnel does not say whose it is: it counts for a card with phone service that is alone in having the option on, or that has
    // no cellular network of its own, or when there are two.
    void Look(bool session) {
        byte[] now = new byte[phone.Length];
        if (Op8Carry.Cards(now)) { now.CopyTo(phone, 0); known = true; } // (else as last seen: a busy driver must not end a card's service)
        int stands = session ? Op8Carry.Stands() : 0;
        for (int i = 0; i < 2; i++) {
            bool alone = Mode(2 - i) == 0, service = known && phone[83 + 4 * i] == 2, cellular = phone[81 + 4 * i] == 1;
            stage[i] = Mode(i + 1) == 0 ? 0 : !session ? 1 : service && (stands >= 2 || stands == 1 && (alone || !cellular)) ? 3 : 2;
        }
    }

    // The other card's interface (Second.cs) and the names of the cards' connections (Names.cs), on a thread of its own: the working
    // one carries packets. The names at a change of a card's state
    // and every 30 s (an interface that came later, another card); every 5 s while one could not be named.
    void Names() {
        byte[] now = new byte[256];
        string named = null;
        DateTime at = DateTime.MinValue;
        while (!stop) {
            if (Op8Carry.Cards(now)) {
                Op8Second.Look(now);
                string state = now[76] + " " + now[81] + " " + now[85] + " " + now[225] + " " + now[226];
                if (state != named || (DateTime.UtcNow - at).TotalSeconds >= 30) {
                    at = DateTime.UtcNow;
                    try { named = Op8Names.Set(now) ? state : null; }
                    catch (Exception) { named = null; } // (a name must not end the service: asked again in 5 s)
                }
            }
            Thread.Sleep(5000);
        }
    }

    // Who may ask and set: the person at the phone; nobody over the network.
    static PipeSecurity Who() {
        PipeSecurity who = new PipeSecurity();
        who.AddAccessRule(new PipeAccessRule(new SecurityIdentifier(WellKnownSidType.NetworkSid, null), PipeAccessRights.FullControl, AccessControlType.Deny));
        who.AddAccessRule(new PipeAccessRule(new SecurityIdentifier(WellKnownSidType.InteractiveSid, null), PipeAccessRights.ReadWrite, AccessControlType.Allow));
        who.AddAccessRule(new PipeAccessRule(new SecurityIdentifier(WellKnownSidType.LocalSystemSid, null), PipeAccessRights.FullControl, AccessControlType.Allow));
        return who;
    }
    void Ask() {
        while (!stop) {
            try {
                using (NamedPipeServerStream pipe = new NamedPipeServerStream("Op8WifiCalling", PipeDirection.InOut, 1, PipeTransmissionMode.Byte, PipeOptions.None, 16, 16, Who())) {
                    pipe.WaitForConnection();
                    int asked = pipe.ReadByte();
                    int slot = asked >> 4, mode = asked & 15;
                    if ((slot == 1 || slot == 2) && mode <= 2 && mode != Mode(slot)) { Keep(slot, mode); stage[slot - 1] = mode == 0 ? 0 : 2; wake.Set(); }
                    pipe.Write(new byte[] { (byte)Mode(1), (byte)stage[0], (byte)Mode(2), (byte)stage[1] }, 0, 4);
                    pipe.WaitForPipeDrain();
                }
            } catch (IOException) { Thread.Sleep(200); } // (the asker went away)
        }
    }

    // The link as told to the driver, or null; `about` as in Op8WifiLink.Link. The access point is left to the driver, which asks
    // the adapter: no program sees it, and the location switch does not matter.
    static byte[] Link(int[] about) {
        byte[] w = Op8WifiLink.Link(about, false);
        return w != null && about[1] != 0 && about[2] != 0 && Op8WifiLink.Local != null ? w : null;
    }
    static bool Same(byte[] told) {
        int[] about = new int[6];
        byte[] now = Link(about);
        bool same = now != null;
        for (int i = 4; same && i < told.Length; i++) if (i != 11 && now[i] != told[i]) same = false; // (11: this side's own bits)
        if (now != null) Array.Clear(now, 0, now.Length);
        return same;
    }

    void Work() {
        while (!stop) {
            int[] about = new int[6];
            byte[] w = Mode(1) == 0 && Mode(2) == 0 ? null : Link(about);
            Look(w != null);
            if (w == null) { wake.WaitOne(30000); continue; } // (Windows tells of a changed address: OnStart)
            byte[] told = (byte[])w.Clone();
            DateTime looked = DateTime.UtcNow, compared = looked;
            w[11] = (byte)(about[5] >= 50 ? 63 : 61); // (the quality is "good" only for a link Windows measures at 50 or more)
            int up, gone;
            Op8Carry.Session(w, Op8WifiLink.Local, Wish, () => {
                if (stop || !Op8Carry.Alive()) return false; // (the driver was restarted: begin anew)
                bool changed = wake.WaitOne(0);
                if (!changed && (DateTime.UtcNow - looked).TotalSeconds < 2) return true;
                looked = DateTime.UtcNow;
                Look(true);
                if (Mode(1) == 0 && Mode(2) == 0) return false;
                // (reading the link lists every network interface, 110-200 ms of processor time: so only when Windows tells of a change, and every 30 s.)
                if (!changed && (looked - compared).TotalSeconds < 30) return true;
                compared = looked;
                return Same(told);
            }, out up, out gone);
            Array.Clear(told, 0, told.Length);
            if (up != 0) wake.WaitOne(10000); // the driver is not there, or another program holds the pipe
        }
    }
}
