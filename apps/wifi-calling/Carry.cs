// SPDX-License-Identifier: MIT
// What carries the modem's Wi-Fi calling packets: the Wi-Fi link as the driver is told it, the pipe of op8mdm's Wi-Fi device
// (records: drivers/modem/op8mdm/src/core/mdm.h, MDM_PIPE_*), and the tunnel to the operator over Wi-Fi.
using System;
using System.Security.Cryptography;
using System.Collections.Generic;
using System.Net;
using System.Threading;
using System.Net.NetworkInformation;
using System.Net.Sockets;
using System.Runtime.InteropServices;
public static class Op8WifiLink {
    [DllImport("wlanapi.dll")] static extern uint WlanOpenHandle(uint version, IntPtr reserved, out uint negotiated, out IntPtr handle);
    [DllImport("wlanapi.dll")] static extern uint WlanCloseHandle(IntPtr handle, IntPtr reserved);
    [DllImport("wlanapi.dll")] static extern uint WlanEnumInterfaces(IntPtr handle, IntPtr reserved, out IntPtr list);
    [DllImport("wlanapi.dll")] static extern uint WlanQueryInterface(IntPtr handle, ref Guid guid, int opcode, IntPtr reserved, out uint size, out IntPtr data, IntPtr type);
    [DllImport("wlanapi.dll")] static extern void WlanFreeMemory(IntPtr memory);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern IntPtr CreateFileW(string name, uint access, uint share, IntPtr security, uint disposition, uint flags, IntPtr template);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool DeviceIoControl(IntPtr handle, uint code, byte[] input, uint inputSize, IntPtr output, uint outputSize, out uint returned, IntPtr overlapped);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
    [DllImport("kernel32.dll", EntryPoint = "DeviceIoControl", SetLastError = true)] static extern bool DeviceIoControlOut(IntPtr handle, uint code, byte[] input, uint inputSize, byte[] output, uint outputSize, out uint returned, IntPtr overlapped);
    // The debug reader. what 1, 2, 3: handed to the driver; error = 0 or the Windows error. what 0: the kept messages, one line each
    // ("ms number size count kKIND numbers...", hex from the number on), after a first line "lost N". Kind 1: a message not
    // on the list, its number only; kind 2: one with its own text, only its file's hash, line and subsystem.
    public static string[] Diag(uint what, out int error) {
        uint returned = 0;
        byte[] input = BitConverter.GetBytes(what);
        byte[] output = new byte[8 + 8192 * 44];
        error = 0;
        IntPtr h = CreateFileW("\\\\.\\Op8Wifi", 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero);
        if (h == new IntPtr(-1)) { error = Marshal.GetLastWin32Error(); if (error == 0) error = -1; return new string[0]; }
        bool ok = what == 0 ? DeviceIoControlOut(h, 0x22A048, input, 4, output, (uint)output.Length, out returned, IntPtr.Zero)
                            : DeviceIoControl(h, 0x22A048, input, 4, IntPtr.Zero, 0, out returned, IntPtr.Zero);
        if (!ok) error = Marshal.GetLastWin32Error();
        CloseHandle(h);
        if (!ok || what != 0 || returned < 8) return new string[0];
        int count = BitConverter.ToInt32(output, 0);
        if (count < 0 || 8 + 44 * count > returned) { error = -4; return new string[0]; }
        string[] lines = new string[count + 1];
        lines[0] = "lost " + BitConverter.ToUInt32(output, 4);
        for (int i = 0; i < count; i++) {
            int at = 8 + 44 * i, n = Math.Min((int)output[at + 8], 8);
            string l = BitConverter.ToUInt32(output, at) + " " + BitConverter.ToUInt32(output, at + 4).ToString("x") + " " + output[at + 9] + " " + n + " k" + BitConverter.ToUInt16(output, at + 10);
            for (int k = 0; k < n; k++) l += " " + BitConverter.ToUInt32(output, at + 12 + 4 * k).ToString("x");
            lines[i + 1] = l;
        }
        return lines;
    }

    public static IPAddress Local; // the Wi-Fi link's own IPv4 address, for the carrying program's sockets (never shown)
    static uint Value(byte[] a) { return (uint)a[0] << 24 | (uint)a[1] << 16 | (uint)a[2] << 8 | a[3]; }
    static int Kind(uint a) {
        if (a == 0) return 0;
        if (a >> 24 == 10 || a >> 20 == (172u << 4 | 1) || a >> 16 == (192u << 8 | 168)) return 1;
        if (a >> 22 == (100u << 2 | 1)) return 2;
        return 4;
    }
    // The driver's telling for the connected Wi-Fi link (state 1), or null: 56 bytes and the adapter's GUID, whose access point the
    // driver asks the adapter for: no program sees that address, and the network's name is not told at all. windows
    // (trials, older drivers): 56 bytes with the access point as the WLAN API gives it (needs the location switch on). about:
    // connected, access point known or left to the driver, the address's kind (0 none, 1 private, 2 carrier-shared, 4 other), name
    // servers, 0, the signal on Windows' scale (0 is -100 dBm or less, 100 is -50 dBm or more).
    public static byte[] Link(int[] about, bool windows) {
        byte[] w = new byte[windows ? 56 : 72];
        IntPtr handle, list, data;
        uint negotiated, size;
        Guid found = Guid.Empty;
        if (WlanOpenHandle(2, IntPtr.Zero, out negotiated, out handle) != 0) return null;
        try {
            if (WlanEnumInterfaces(handle, IntPtr.Zero, out list) != 0) return null;
            int count = Marshal.ReadInt32(list);
            for (int i = 0; i < count && found == Guid.Empty; i++) {
                IntPtr at = IntPtr.Add(list, 8 + i * 532);
                Guid guid = (Guid)Marshal.PtrToStructure(at, typeof(Guid));
                if (Marshal.ReadInt32(at, 16 + 512) != 1) continue; // not connected
                if (windows) {
                    if (WlanQueryInterface(handle, ref guid, 7, IntPtr.Zero, out size, out data, IntPtr.Zero) != 0) continue;
                    if (size >= 566) Marshal.Copy(IntPtr.Add(data, 560), w, 4, 6);
                    WlanFreeMemory(data);
                }
                if (WlanQueryInterface(handle, ref guid, 0x10000102, IntPtr.Zero, out size, out data, IntPtr.Zero) == 0) { // its strength in dBm
                    if (size >= 4) about[5] = Math.Max(0, Math.Min(100, 2 * (Marshal.ReadInt32(data) + 100)));
                    WlanFreeMemory(data);
                }
                found = guid;
            }
            WlanFreeMemory(list);
        } finally { WlanCloseHandle(handle, IntPtr.Zero); }
        if (found == Guid.Empty) return null;
        about[0] = 1;
        about[1] = !windows || (w[4] | w[5] | w[6] | w[7] | w[8] | w[9]) != 0 ? 1 : 0;
        if (!windows) found.ToByteArray().CopyTo(w, 56);
        foreach (NetworkInterface ni in NetworkInterface.GetAllNetworkInterfaces()) {
            if (!string.Equals(ni.Id, found.ToString("B"), StringComparison.OrdinalIgnoreCase)) continue;
            IPInterfaceProperties ip = ni.GetIPProperties();
            foreach (UnicastIPAddressInformation u in ip.UnicastAddresses)
                if (u.Address.AddressFamily == AddressFamily.InterNetwork && about[2] == 0) {
                    uint a = Value(u.Address.GetAddressBytes());
                    BitConverter.GetBytes(a).CopyTo(w, 12);
                    about[2] = Kind(a);
                    Local = u.Address;
                }
            foreach (System.Net.IPAddress d in ip.DnsAddresses)
                if (d.AddressFamily == AddressFamily.InterNetwork && about[3] < 2) {
                    BitConverter.GetBytes(Value(d.GetAddressBytes())).CopyTo(w, 16 + 4 * about[3]);
                    about[3]++;
                }
        }
        w[0] = 1;
        return w;
    }
    // Whether the driver's Wi-Fi device opens: 0 or the Windows error. Nothing is sent.
    public static int Open() {
        IntPtr h = CreateFileW("\\\\.\\Op8Wifi", 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero);
        if (h == new IntPtr(-1)) { int error = Marshal.GetLastWin32Error(); return error == 0 ? -1 : error; }
        CloseHandle(h);
        return 0;
    }
    // The telling to the driver's Wi-Fi device; 0 or the Windows error. The array is wiped.
    public static int Try(byte[] t) {
        uint returned;
        int error = 0;
        IntPtr h = CreateFileW("\\\\.\\Op8Wifi", 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero);
        if (h == new IntPtr(-1)) { error = Marshal.GetLastWin32Error(); return error == 0 ? -1 : error; }
        if (!DeviceIoControl(h, 0x22A044, t, (uint)t.Length, IntPtr.Zero, 0, out returned, IntPtr.Zero)) error = Marshal.GetLastWin32Error();
        CloseHandle(h);
        return error;
    }
    public static int Tell(byte[] w) {
        uint returned;
        int error = 0;
        IntPtr h = CreateFileW("\\\\.\\Op8Wifi", 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero);
        if (h == new IntPtr(-1)) { error = Marshal.GetLastWin32Error(); Array.Clear(w, 0, w.Length); return error == 0 ? -1 : error; }
        if (!DeviceIoControl(h, 0x22A040, w, (uint)w.Length, IntPtr.Zero, 0, out returned, IntPtr.Zero)) error = Marshal.GetLastWin32Error();
        CloseHandle(h);
        Array.Clear(w, 0, w.Length);
        return error;
    }
}
// The carrying program. Records of the pipe: kind (0 a packet, 1 what the modem said to a reverse client, 2 an answer),
// link (the mux 18..21, or the client 0..7), length (2 bytes), bytes. What it says: counts, ports, sizes, message types.
public static class Op8Carry {
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern IntPtr CreateFileW(string name, uint access, uint share, IntPtr security, uint disposition, uint flags, IntPtr template);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool DeviceIoControl(IntPtr handle, uint code, byte[] input, uint inputSize, byte[] output, uint outputSize, out uint returned, IntPtr overlapped);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool CancelIoEx(IntPtr handle, IntPtr overlapped);
    const uint TELL = 0x22A040, TRY = 0x22A044, READ = 0x22604C, WRITE = 0x22A050;
    const int HEAD = 4, LONGEST = 4104, PIECE = 1256;
    class Flow { public Socket s; public byte mux; public byte[] modem; public int port, to; public bool exact; public int outN, inN; public long outB, inB; public IPEndPoint far; public DateTime last; }
    class Part { public byte[] d = new byte[65536]; public int have, total = -1; }
    static readonly object gate = new object();
    static Dictionary<int, Flow> flows;
    static Dictionary<string, Part> parts;
    static List<string> said;
    static IntPtr hw;
    static volatile bool stop;
    static IPAddress local;
    static DateTime t0;
    static int reads, readErrors, lastReadError, records, packets, six, odd, other, pieces, writes, busy, writeErrors, lastWriteError, asks, answered, back, backLost, unsaid;
    static ushort ident;

    // one request to the modem's data-system service through the driver's door (one at a time: it is busy for a moment); 0 or the Windows error
    static int Send(byte message, params byte[] tlvs) {
        uint returned;
        int e = 0;
        byte[] t = new byte[256];
        t[0] = 0x2a; t[2] = message; t[4] = (byte)tlvs.Length;
        tlvs.CopyTo(t, 8);
        for (int i = 0; i < 20; i++) {
            if (DeviceIoControl(hw, TRY, t, 256, null, 0, out returned, IntPtr.Zero)) return 0;
            e = Marshal.GetLastWin32Error();
            Thread.Sleep(100);
        }
        return e;
    }
    // the IMS access point's own system: 2 the tunnel over Wi-Fi, 0 cellular
    static int Name(byte system) { return Send(0x29, 0x01, 0x08, 0x00, 0x03, 0x69, 0x6d, 0x73, system, 0, 0, 0); }
    // the modem's system preference (kept in its memory only): 1 cellular only (its start value: Wi-Fi blocked for every access point), 3 cellular first, 4 Wi-Fi first
    static int Preferred(byte value) { return Send(0x34, 0x12, 0x04, 0x00, value, 0, 0, 0); }
    // both of them are kept by the modem for each subscription (measured in): this says which one the next requests are about
    static int About(int sub) { return Send(0x27, 0x01, 0x04, 0x00, (byte)sub, 0, 0, 0); }
    static readonly int[] now = new int[2]; // what each subscription was told: 0 nothing (cellular only), 1 cellular first, 2 Wi-Fi first
    static void Tell(int sub, int mode) {
        int was = now[sub - 1];
        if (sub != 1) Note("subscription " + sub + " next: " + About(sub));
        if (was == 2) { Note("the IMS access point's own system named as cellular again: " + Name(0)); Thread.Sleep(1500); }
        Note("subscription " + sub + ": the system preference set to " + (mode == 0 ? 1 : mode + 2) + ": " + Preferred((byte)(mode == 0 ? 1 : mode + 2)));
        Thread.Sleep(1000);
        if (mode == 2) Note("the IMS access point's own system named as the tunnel over Wi-Fi: " + Name(2));
        if (sub != 1) Note("subscription 1 again: " + About(1));
        now[sub - 1] = mode;
    }
    /// How the driver has the two cards (its phone state): false when it does not say.
    public static bool Cards(byte[] o) {
        uint got;
        IntPtr h = CreateFileW("\\\\.\\Op8Phone", 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero);
        if (h == new IntPtr(-1)) return false;
        bool ok = DeviceIoControl(h, 0x226000, null, 0, o, (uint)o.Length, out got, IntPtr.Zero) && got >= 88;
        CloseHandle(h);
        // (when the subscriptions are not said: two cards are 1 and 2 in the slots' order, one card is 1)
        if (ok && got < 224) { o[220] = (byte)(o[80] == 5 ? 1 : 0); o[222] = (byte)(o[84] == 5 ? 1 + o[220] : 0); }
        return ok;
    }
    static void Note(string text) {
        lock (gate) { if (said.Count < 170) said.Add("+" + (int)(DateTime.UtcNow - t0).TotalMilliseconds + " " + text); else unsaid++; }
    }
    static bool Write(byte[] r) {
        uint returned;
        for (int i = 0; i < 40; i++) {
            if (DeviceIoControl(hw, WRITE, r, (uint)r.Length, null, 0, out returned, IntPtr.Zero)) { Interlocked.Increment(ref writes); return true; }
            int e = Marshal.GetLastWin32Error();
            if (e != 170) { writeErrors++; lastWriteError = e; return false; } // (170: the driver's ring is full for now)
            busy++;
            Thread.Sleep(5);
        }
        writeErrors++; lastWriteError = 170;
        return false;
    }
    static uint Sum(byte[] b, int at, int n, uint sum) {
        for (int i = 0; i + 1 < n; i += 2) sum += (uint)(b[at + i] << 8 | b[at + i + 1]);
        if ((n & 1) != 0) sum += (uint)(b[at + n - 1] << 8);
        return sum;
    }
    static ushort Fold(uint sum) { while (sum >> 16 != 0) sum = (sum & 0xffff) + (sum >> 16); return (ushort)sum; }
    // what a datagram is, by its type only
    static string What(int port, byte[] d, int at, int n) {
        if (port == 53 && n >= 12) {
            int flags = d[at + 2] << 8 | d[at + 3], qd = d[at + 4] << 8 | d[at + 5], an = d[at + 6] << 8 | d[at + 7], type = -1, o = at + 12;
            while (qd > 0 && o < at + n && d[o] != 0 && (d[o] & 0xc0) == 0) o += 1 + d[o];
            if (qd > 0 && o + 3 <= at + n && d[o] == 0) type = d[o + 1] << 8 | d[o + 2];
            return "name server " + ((flags & 0x8000) != 0 ? "answer, code " + (flags & 15) + ", " + an + " records" : "question") + ", type " + type;
        }
        if (port != 500 && port != 4500) return "other";
        int k = at;
        if (port == 4500) {
            if (n == 1 && d[at] == 0xff) return "keep-alive";
            if (n < 4 || (d[at] | d[at + 1] | d[at + 2] | d[at + 3]) != 0) return "tunnel packet (ESP)";
            k += 4;
        }
        if (at + n - k < 28) return "key exchange, short";
        int next = d[k + 16], exchange = d[k + 18], flag = d[k + 19];
        uint number = (uint)d[k + 20] << 24 | (uint)d[k + 21] << 16 | (uint)d[k + 22] << 8 | d[k + 23];
        string w = "key exchange " + (exchange == 34 ? "start" : exchange == 35 ? "auth" : exchange == 36 ? "child" : exchange == 37 ? "info" : exchange.ToString())
                   + ((flag & 0x20) != 0 ? " answer" : " request") + " " + number;
        if (exchange == 34) { // (not encrypted: which payloads, and the status types of its notifications)
            string kinds = "", notes = "";
            for (int o = k + 28, guard = 0; next != 0 && o + 4 <= at + n && guard < 24; guard++) {
                int size = d[o + 2] << 8 | d[o + 3];
                if (size < 4 || o + size > at + n) break;
                kinds += " " + next;
                if (next == 41 && size >= 8) notes += " " + (d[o + 6] << 8 | d[o + 7]);
                next = d[o];
                o += size;
            }
            w += "; payloads" + kinds + (notes.Length > 0 ? "; notifications" + notes : "");
        } else {
            w += "; first payload " + next;
        }
        return w;
    }
    static void Close(byte mux) {
        List<int> gone = new List<int>();
        lock (gate) {
            foreach (KeyValuePair<int, Flow> f in flows) if (f.Value.mux == mux) gone.Add(f.Key);
            foreach (int key in gone) { Flow f = flows[key]; Sum(f); try { f.s.Close(); } catch (Exception) { } flows.Remove(key); }
        }
    }
    static void Sum(Flow f) { // (gate held)
        said.Add("flow: mux " + f.mux + ", the modem's port " + f.port + " to port " + f.to + (f.exact ? "" : " (from another port here)") + ": out " + f.outN + " (" + f.outB + " bytes), in " + f.inN + " (" + f.inB + " bytes)");
    }
    // ---- the tunnel over Wi-Fi (technology 0x8021): the modem does the key exchange, this side the packets.
    // What each field of the keys' answer (WDS 0x8f) means is read from this phone's own Android (netmgrd). The keys stay
    // in memory, are never said, and are wiped at the end.
    class Way { public uint spi; public byte[] key, sign; public uint number; public ulong window; }
    class Tunnel {
        public byte mux; public int cipher, hash, tag, block, natPort; public bool nat; public byte[] peer, mine;
        public Way outWay = new Way(), inWay = new Way(); public int outN, inN, bad, old; public string why;
    }
    static Dictionary<int, Tunnel> tunnels = new Dictionary<int, Tunnel>(); // by reverse link (mux)
    static Dictionary<int, uint> waiting = new Dictionary<int, uint>();     // a client whose request waits for the keys: its number
    static readonly RandomNumberGenerator dice = RandomNumberGenerator.Create();
    static int noTunnel, kept;

    static byte[] Bytes(byte[] b, int at, int l, int wide) { // a counted array: `wide` bytes of count
        int n = wide == 2 ? b[at] | b[at + 1] << 8 : b[at];
        if (l < wide || n > l - wide) return null;
        byte[] r = new byte[n];
        Buffer.BlockCopy(b, at + wide, r, 0, n);
        return r;
    }
    static byte[] First(byte[] a, byte[] b, byte[] c) { return a != null && a.Length > 0 ? a : b != null && b.Length > 0 ? b : c; }
    static HMAC Signer(int hash, byte[] key) {
        switch (hash) {
        case 5: return new HMACSHA1(key, true);
        case 6: return new HMACSHA256(key);
        case 7: return new HMACMD5(key);
        case 20: return new HMACSHA384(key);
        case 21: return new HMACSHA512(key);
        }
        return null;
    }
    static SymmetricAlgorithm Cipher(int cipher, byte[] key) {
        SymmetricAlgorithm c = cipher == 10 ? (SymmetricAlgorithm)new TripleDESCryptoServiceProvider() : new AesCryptoServiceProvider();
        c.Mode = CipherMode.CBC; c.Padding = PaddingMode.None; c.Key = key;
        return c;
    }
    // The keys' answer (b from at, n bytes of TLVs) as a tunnel for this reverse link; `why` says what is missing.
    static Tunnel Parse(byte mux, byte[] b, int at, int n) {
        Tunnel t = new Tunnel();
        byte[] i17 = null, i18 = null, i38 = null, i39 = null, i3b = null, i3c = null;
        int protocol = 0, mode = -1, kind = 0;
        t.mux = mux;
        for (int o = at; o + 3 <= at + n; ) {
            int id = b[o], l = b[o + 1] | b[o + 2] << 8, v = o + 3;
            if (v + l > at + n) break;
            uint four = l == 4 ? BitConverter.ToUInt32(b, v) : 0;
            switch (id) {
            case 0x10: t.inWay.spi = four; break;
            case 0x11: t.outWay.spi = four; break;
            case 0x12: protocol = (int)four; break;
            case 0x13: mode = (int)four; break;
            case 0x14: if (l >= 5 && BitConverter.ToUInt32(b, v) == 4) t.mine = Bytes(b, v + 4, l - 4, 1); break;
            case 0x15: if (l >= 5 && BitConverter.ToUInt32(b, v) == 4) t.peer = Bytes(b, v + 4, l - 4, 1); break;
            case 0x16: t.hash = (int)four; break;
            case 0x17: i17 = Bytes(b, v, l, 1); break;
            case 0x18: i18 = Bytes(b, v, l, 1); break;
            case 0x19: t.cipher = (int)four; break;
            case 0x1a: t.inWay.key = Bytes(b, v, l, 1); break;
            case 0x1b: t.outWay.key = Bytes(b, v, l, 1); break;
            case 0x1d: t.nat = l == 1 && b[v] == 1; break;
            case 0x37: kind = (int)four; break;
            case 0x38: i38 = Bytes(b, v, l, 1); break;
            case 0x39: i39 = Bytes(b, v, l, 1); break;
            case 0x3a: t.natPort = l == 2 ? b[v] | b[v + 1] << 8 : 0; break;
            case 0x3b: i3b = Bytes(b, v, l, 2); break;
            case 0x3c: i3c = Bytes(b, v, l, 2); break;
            }
            o = v + l;
        }
        t.inWay.sign = First(i3b, i38, i17);
        t.outWay.sign = First(i3c, i39, i18);
        t.block = t.cipher == 10 ? 8 : 16;
        t.tag = t.hash == 6 ? 16 : t.hash == 20 ? 24 : t.hash == 21 ? 32 : 12;
        string about = "protocol " + protocol + ", mode " + mode + ", cipher " + t.cipher + (kind != 0 ? "/" + kind : "") + ", hash " + t.hash + ", behind a translator " + (t.nat ? 1 : 0)
                       + ", key bytes " + (t.outWay.key == null ? 0 : t.outWay.key.Length) + "/" + (t.inWay.key == null ? 0 : t.inWay.key.Length)
                       + " and " + (t.outWay.sign == null ? 0 : t.outWay.sign.Length) + "/" + (t.inWay.sign == null ? 0 : t.inWay.sign.Length);
        string no = protocol != 3 ? "not ESP" : t.peer == null || t.peer.Length != 4 ? "no IPv4 gateway" : !t.nat ? "not in UDP" :
                    t.cipher != 10 && t.cipher != 12 && t.cipher != 19 || t.cipher == 19 && kind == 2 ? "a cipher that is not carried" :
                    t.hash != 5 && t.hash != 6 && t.hash != 7 && t.hash != 20 && t.hash != 21 ? "a hash that is not carried" :
                    t.outWay.key == null || t.inWay.key == null || t.outWay.sign == null || t.inWay.sign == null || t.outWay.key.Length == 0 || t.outWay.sign.Length == 0 ? "a key is missing" :
                    t.inWay.spi == 0 || t.outWay.spi == 0 ? "a number is missing" : null;
        t.why = about + (no != null ? "; not carried: " + no : "");
        if (no != null) t.peer = null;
        return t;
    }
    // One packet of the modem's as the tunnel's packet: number, count, start value, the packet padded and encrypted, its signature.
    static byte[] Wrap(Tunnel t, byte[] b, int at, int n, byte[] start) {
        int pad = t.block - (n + 2) % t.block;
        if (pad == t.block) pad = 0;
        int body = n + pad + 2;
        byte[] plain = new byte[body], r = new byte[8 + t.block + body + t.tag];
        Buffer.BlockCopy(b, at, plain, 0, n);
        for (int i = 0; i < pad; i++) plain[n + i] = (byte)(i + 1);
        plain[body - 2] = (byte)pad;
        plain[body - 1] = (byte)(b[at] >> 4 == 6 ? 41 : 4);
        uint number = ++t.outWay.number, spi = t.outWay.spi;
        r[0] = (byte)(spi >> 24); r[1] = (byte)(spi >> 16); r[2] = (byte)(spi >> 8); r[3] = (byte)spi;
        r[4] = (byte)(number >> 24); r[5] = (byte)(number >> 16); r[6] = (byte)(number >> 8); r[7] = (byte)number;
        Buffer.BlockCopy(start, 0, r, 8, t.block);
        using (SymmetricAlgorithm c = Cipher(t.cipher, t.outWay.key)) using (ICryptoTransform x = c.CreateEncryptor(c.Key, start)) x.TransformBlock(plain, 0, body, r, 8 + t.block);
        using (HMAC h = Signer(t.hash, t.outWay.sign)) Buffer.BlockCopy(h.ComputeHash(r, 0, 8 + t.block + body), 0, r, 8 + t.block + body, t.tag);
        Array.Clear(plain, 0, body);
        return r;
    }
    // One of the tunnel's packets back to the packet in it; null: not ours, changed on the way, or seen before.
    static byte[] Unwrap(Tunnel t, byte[] b, int n) {
        int body = n - 8 - t.block - t.tag;
        if (body < t.block || body % t.block != 0) { t.bad++; return null; }
        uint number = (uint)b[4] << 24 | (uint)b[5] << 16 | (uint)b[6] << 8 | b[7];
        int wrong = 0;
        using (HMAC h = Signer(t.hash, t.inWay.sign)) { byte[] s = h.ComputeHash(b, 0, n - t.tag); for (int i = 0; i < t.tag; i++) wrong |= s[i] ^ b[n - t.tag + i]; }
        if (wrong != 0) { t.bad++; return null; }
        Way w = t.inWay;
        if (number > w.number) { uint step = number - w.number; w.window = step >= 64 ? 1 : w.window << (int)step | 1; w.number = number; }
        else { uint back = w.number - number; if (number == 0 || back >= 64 || (w.window >> (int)back & 1) != 0) { t.old++; return null; } w.window |= 1UL << (int)back; }
        byte[] start = new byte[t.block], plain = new byte[body];
        Buffer.BlockCopy(b, 8, start, 0, t.block);
        using (SymmetricAlgorithm c = Cipher(t.cipher, t.inWay.key)) using (ICryptoTransform x = c.CreateDecryptor(c.Key, start)) x.TransformBlock(b, 8 + t.block, body, plain, 0);
        int pad = plain[body - 2], next = plain[body - 1], size = body - 2 - pad;
        if (size < 20 || next != 4 && next != 41) { Array.Clear(plain, 0, body); if (next != 59) t.bad++; return null; }
        byte[] r = new byte[size];
        Buffer.BlockCopy(plain, 0, r, 0, size);
        Array.Clear(plain, 0, body);
        return r;
    }
    static void Forget(Tunnel t) {
        foreach (Way w in new Way[] { t.outWay, t.inWay }) { if (w.key != null) Array.Clear(w.key, 0, w.key.Length); if (w.sign != null) Array.Clear(w.sign, 0, w.sign.Length); }
    }
    static string Hex(byte[] b) { return BitConverter.ToString(b).Replace("-", "").ToLowerInvariant(); }
    static byte[] Series(int from, int n) { byte[] r = new byte[n]; for (int i = 0; i < n; i++) r[i] = (byte)(from + i); return r; }
    // Made-up keys only: each cipher and hash there and back, and what must be refused. The packets, for a comparison elsewhere.
    public static string[] Check() {
        List<string> r = new List<string>();
        int[][] sets = { new int[] { 12, 5, 16, 20 }, new int[] { 12, 6, 32, 32 }, new int[] { 19, 6, 16, 32 }, new int[] { 10, 5, 24, 20 }, new int[] { 12, 7, 16, 16 }, new int[] { 12, 20, 32, 48 }, new int[] { 12, 21, 32, 64 } };
        foreach (int[] s in sets) {
            List<byte> a = new List<byte>();
            Action<int, byte[]> add = delegate(int id, byte[] v) { a.Add((byte)id); a.Add((byte)v.Length); a.Add((byte)(v.Length >> 8)); a.AddRange(v); };
            Func<int, byte[]> four = delegate(int v) { return BitConverter.GetBytes(v); };
            Func<byte[], int, byte[]> counted = delegate(byte[] v, int wide) { byte[] x = new byte[v.Length + wide]; x[0] = (byte)v.Length; v.CopyTo(x, wide); return x; };
            add(0x10, four(0x11223344)); add(0x11, four(0x11223344)); add(0x12, four(3)); add(0x13, four(1));
            add(0x15, new byte[] { 4, 0, 0, 0, 4, 192, 0, 2, 1 }); add(0x16, four(s[1])); add(0x19, four(s[0]));
            add(0x1a, counted(Series(1, s[2]), 1)); add(0x1b, counted(Series(1, s[2]), 1)); add(0x1d, new byte[] { 1 });
            byte[] sign = Series(101, s[3]);
            if (s[3] <= 20) { add(0x17, counted(sign, 1)); add(0x18, counted(sign, 1)); }
            else if (s[3] <= 32) { add(0x38, counted(sign, 1)); add(0x39, counted(sign, 1)); }
            else { add(0x3b, counted(sign, 2)); add(0x3c, counted(sign, 2)); }
            byte[] all = a.ToArray();
            Tunnel t = Parse(19, all, 0, all.Length);
            if (t.peer == null) { r.Add("no " + s[0] + "/" + s[1] + ": " + t.why); continue; }
            bool ok = true;
            string shown = "";
            for (int size = 20; size < 60; size++) {
                byte[] p = Series(0x45, size), w = Wrap(t, p, 0, size, Series(201, t.block)), u;
                p[0] = 0x45;
                w = Wrap(t, p, 0, size, Series(201, t.block));
                if (size == 45) shown = Hex(w);
                byte[] torn = (byte[])w.Clone();
                torn[w.Length / 2] ^= 1;
                ok = ok && Unwrap(t, torn, torn.Length) == null;
                u = Unwrap(t, w, w.Length);
                ok = ok && u != null && Hex(u) == Hex(p) && Unwrap(t, w, w.Length) == null;
            }
            ok = ok && t.bad == 40 && t.old == 40 && t.outWay.number == 80;
            r.Add((ok ? "ok " : "FAILED ") + s[0] + "/" + s[1] + "/" + s[2] + " " + shown);
        }
        return r.ToArray();
    }
    static Flow Outside(Tunnel t) { // the socket the modem's key exchange with the gateway uses: the translator knows its port
        lock (gate) {
            foreach (Flow f in flows.Values) if (f.to == 4500 && f.port == t.natPort) return f;
            foreach (Flow f in flows.Values) if (f.to == 4500) return f;
        }
        return null;
    }
    static string Inner(byte[] b, int at, int n) { // an inner packet by kind and size only
        bool six = b[at] >> 4 == 6;
        int p = six ? b[at + 6] : b[at + 9], o = at + (six ? 40 : (b[at] & 15) * 4);
        string w = (six ? "IPv6 " : "IPv4 ") + (p == 6 ? "TCP" : p == 17 ? "UDP" : p == 50 ? "ESP" : p == 58 || p == 1 ? "ICMP" : "protocol " + p);
        if ((p == 6 || p == 17) && o + 4 <= at + n) w += " port " + (b[o] << 8 | b[o + 1]) + " to " + (b[o + 2] << 8 | b[o + 3]);
        return w + ", " + n + " bytes";
    }
    static void ThroughTunnel(Tunnel t, byte[] b, int at, int n) {
        Flow f = Outside(t);
        if (f == null || n < 20) { noTunnel++; return; }
        byte[] start = new byte[t.block], r;
        dice.GetBytes(start);
        lock (t) { r = Wrap(t, b, at, n, start); t.outN++; }
        f.last = DateTime.UtcNow;
        f.s.SendTo(r, 0, r.Length, SocketFlags.None, new IPEndPoint(new IPAddress(t.peer), 4500));
        if (t.outN <= 40) Note("into the tunnel: " + Inner(b, at, n));
    }
    // RFC 3948: one byte 0xff now and then keeps the translator's mapping of the tunnel's port open.
    static void KeepOpen() {
        lock (gate) {
            if (tunnels.Count == 0) return;
            foreach (Flow f in flows.Values)
                if (f.to == 4500 && f.far != null && (DateTime.UtcNow - f.last).TotalSeconds >= 20) {
                    f.last = DateTime.UtcNow; kept++;
                    try { f.s.SendTo(new byte[] { 0xFF }, f.far); } catch (SocketException) { }
                }
        }
    }
    static bool FromTunnel(byte[] b, int n) { // true: it was one of the tunnel's packets, dealt with
        if (n < 9 || (b[0] | b[1] | b[2] | b[3]) == 0) return false;
        uint spi = (uint)b[0] << 24 | (uint)b[1] << 16 | (uint)b[2] << 8 | b[3];
        Tunnel t = null;
        lock (gate) { foreach (Tunnel x in tunnels.Values) if (x.inWay.spi == spi) t = x; }
        if (t == null) { noTunnel++; return true; }
        byte[] p;
        lock (t) { p = Unwrap(t, b, n); if (p != null) t.inN++; }
        if (p == null) return true;
        byte[] r = new byte[HEAD + p.Length];
        r[0] = 0; r[1] = t.mux; r[2] = (byte)p.Length; r[3] = (byte)(p.Length >> 8);
        Buffer.BlockCopy(p, 0, r, HEAD, p.Length);
        if (Write(r)) back++; else backLost++;
        if (t.inN <= 40) Note("out of the tunnel: " + Inner(p, 0, p.Length));
        Array.Clear(r, 0, r.Length); Array.Clear(p, 0, p.Length);
        return true;
    }
    // The keys' answer for a client whose request waits: the tunnel is set up, then the request is answered.
    static string Which(byte[] a, byte[] far) { // which address one is, never which value it has
        if (a == null || a.Length != 4) return "none";
        byte[] turned = (byte[])a.Clone(), own = local.GetAddressBytes();
        Array.Reverse(turned);
        string w = Hex(a) == Hex(far) ? "the gateway" : Hex(turned) == Hex(far) ? "the gateway turned round" : Hex(a) == Hex(own) ? "this phone" : Hex(turned) == Hex(own) ? "this phone turned round" : "another";
        Array.Clear(turned, 0, 4);
        return w;
    }
    static void Keys(int link, byte[] b, int at, int n) {
        uint number;
        byte mux = (byte)(18 + link / 2);
        if (!waiting.TryGetValue(link, out number)) return;
        waiting.Remove(link);
        Tunnel t = Parse(mux, b, at, n), was;
        Flow way = t.peer == null ? null : Outside(t);
        string order = "";
        if (way != null && way.far != null) {
            // The tunnel's packets go where the key exchange goes: the same gateway, the same ports (RFC 3948, RFC 7296 2.23). The
            // answer's own two addresses are not used (sent to them nothing left the phone); only said is what they are.
            byte[] far = way.far.Address.GetAddressBytes();
            order = "; its addresses: " + Which(t.mine, far) + " and " + Which(t.peer, far) + "; sent to the key exchange's gateway";
            t.peer = far;
        } else way = null;
        bool works = way != null;
        lock (gate) {
            if (works) {
                if (tunnels.TryGetValue(mux, out was) && was.inWay.spi == t.inWay.spi && was.outWay.spi == t.outWay.spi) Forget(t); // (the same keys, asked by the link's other client)
                else { if (was != null) Forget(was); tunnels[mux] = t; }
            } else Forget(t);
        }
        bool sent = Answer(link, number, works);
        if (sent) answered++;
        Note("client " + link + ": the tunnel's keys came: " + t.why + order + "; the link answered " + (works ? 1 : 0) + (works || t.peer == null ? "" : ": no key exchange socket on port 4500") + (sent ? "" : "; not taken"));
    }
    static bool Ready() {
        try { using (Socket s = new Socket(AddressFamily.InterNetwork, SocketType.Dgram, ProtocolType.Udp)) { s.Bind(new IPEndPoint(local, 0)); } return true; }
        catch (SocketException) { return false; }
    }
    static bool Answer(int client, uint number, bool works) {
        byte[] r = new byte[HEAD + 13];
        r[0] = 1; r[1] = (byte)client; r[2] = 13;
        r[4] = 0x90;
        r[6] = 0x01; r[7] = 1; r[9] = (byte)(works ? 1 : 0);
        r[10] = 0x02; r[11] = 4;
        BitConverter.GetBytes(number).CopyTo(r, 13);
        return Write(r);
    }
    static void Datagram(byte mux, int protocol, byte[] source, byte[] target, byte[] b, int at, int n) {
        if (protocol != 17 || n < 8) {
            if (other++ < 4) Note("mux " + mux + ": a packet of protocol " + protocol + ", " + n + " bytes: not carried");
            return;
        }
        int from = b[at] << 8 | b[at + 1], to = b[at + 2] << 8 | b[at + 3], size = b[at + 4] << 8 | b[at + 5];
        if (size < 8 || size > n) { odd++; return; }
        Flow f;
        bool fresh = false;
        int key = mux << 16 | from;
        lock (gate) {
            if (!flows.TryGetValue(key, out f)) {
                if (flows.Count >= 48) { other++; return; }
                f = new Flow(); f.mux = mux; f.port = from; f.to = to; f.modem = source;
                f.s = new Socket(AddressFamily.InterNetwork, SocketType.Dgram, ProtocolType.Udp);
                try { f.s.IOControl(unchecked((int)0x9800000C), new byte[] { 0, 0, 0, 0 }, null); } catch (SocketException) { }
                try { f.s.Bind(new IPEndPoint(local, from)); f.exact = true; }
                catch (SocketException) { f.s.Bind(new IPEndPoint(local, 0)); }
                flows[key] = f;
                fresh = true;
            }
        }
        if (fresh) Note("mux " + mux + ": new flow, the modem's port " + from + " to port " + to + (f.exact ? "" : " (that port is taken here: another one is used)"));
        f.modem = source; f.to = to; // (the key exchange starts on 500 and goes on, from the same port, on 4500)
        f.far = new IPEndPoint(new IPAddress(target), to); f.last = DateTime.UtcNow;
        f.s.SendTo(b, at + 8, size - 8, SocketFlags.None, f.far);
        f.outN++; f.outB += size - 8;
        Note("out, port " + to + ", " + (size - 8) + " bytes: " + What(to, b, at + 8, size - 8));
    }
    static void FromModem(byte mux, byte[] b, int at, int n) {
        packets++;
        Tunnel tunnel;
        lock (gate) { tunnels.TryGetValue(mux, out tunnel); }
        if (tunnel != null) { ThroughTunnel(tunnel, b, at, n); return; }
        if (n < 20 || b[at] >> 4 != 4) { if (n >= 1 && b[at] >> 4 == 6) six++; else odd++; return; }
        int head = (b[at] & 15) * 4, total = b[at + 2] << 8 | b[at + 3], split = b[at + 6] << 8 | b[at + 7], protocol = b[at + 9];
        if (head < 20 || total < head || total > n) { odd++; return; }
        byte[] source = new byte[4], target = new byte[4];
        Buffer.BlockCopy(b, at + 12, source, 0, 4);
        Buffer.BlockCopy(b, at + 16, target, 0, 4);
        int offset = (split & 0x1fff) * 8, size = total - head;
        bool more = (split & 0x2000) != 0;
        if (!more && offset == 0) { Datagram(mux, protocol, source, target, b, at + head, size); return; }
        // a piece of a longer datagram: kept until all of it is here
        string key = mux + ":" + protocol + ":" + (b[at + 4] << 8 | b[at + 5]) + ":" + BitConverter.ToUInt32(source, 0) + ":" + BitConverter.ToUInt32(target, 0);
        Part p;
        if (offset + size > 65535) { odd++; return; }
        if (!parts.TryGetValue(key, out p)) { if (parts.Count >= 16) parts.Clear(); p = new Part(); parts[key] = p; }
        Buffer.BlockCopy(b, at + head, p.d, offset, size);
        p.have += size;
        if (!more) p.total = offset + size;
        pieces++;
        if (p.total >= 0 && p.have >= p.total) {
            parts.Remove(key);
            Datagram(mux, protocol, source, target, p.d, 0, p.total);
            Array.Clear(p.d, 0, p.total);
        }
    }
    // an answer from the Wi-Fi side, to the modem as IPv4 packets (in pieces when it is long)
    static void ToModem(Flow f, byte[] from, int port, byte[] d, int n) {
        int size = 8 + n;
        byte[] u = new byte[size];
        u[0] = (byte)(port >> 8); u[1] = (byte)port; u[2] = (byte)(f.port >> 8); u[3] = (byte)f.port; u[4] = (byte)(size >> 8); u[5] = (byte)size;
        Buffer.BlockCopy(d, 0, u, 8, n);
        uint sum = 17 + (uint)size + (uint)(from[0] << 8 | from[1]) + (uint)(from[2] << 8 | from[3]) + (uint)(f.modem[0] << 8 | f.modem[1]) + (uint)(f.modem[2] << 8 | f.modem[3]);
        ushort check = (ushort)~Fold(Sum(u, 0, size, sum));
        if (check == 0) check = 0xffff;
        u[6] = (byte)(check >> 8); u[7] = (byte)check;
        ushort id = ++ident;
        for (int offset = 0; offset < size; offset += PIECE) {
            int piece = Math.Min(PIECE, size - offset), total = 20 + piece, h = HEAD, split = (offset + piece < size ? 0x2000 : 0) | offset / 8;
            byte[] r = new byte[HEAD + total];
            r[0] = 0; r[1] = f.mux; r[2] = (byte)total; r[3] = (byte)(total >> 8);
            r[h] = 0x45; r[h + 2] = (byte)(total >> 8); r[h + 3] = (byte)total; r[h + 4] = (byte)(id >> 8); r[h + 5] = (byte)id;
            r[h + 6] = (byte)(split >> 8); r[h + 7] = (byte)split; r[h + 8] = 64; r[h + 9] = 17;
            Buffer.BlockCopy(from, 0, r, h + 12, 4);
            Buffer.BlockCopy(f.modem, 0, r, h + 16, 4);
            ushort hc = (ushort)~Fold(Sum(r, h, 20, 0));
            r[h + 10] = (byte)(hc >> 8); r[h + 11] = (byte)hc;
            Buffer.BlockCopy(u, offset, r, h + 20, piece);
            if (Write(r)) back++; else backLost++;
            Array.Clear(r, 0, r.Length);
        }
        Array.Clear(u, 0, u.Length);
    }
    static void Record(int kind, int link, byte[] b, int at, int n) {
        if (kind == 0) { FromModem((byte)link, b, at, n); return; }
        if (n < 2) return;
        int message = b[at] | b[at + 1] << 8;
        if (kind == 2) {
            int outcome = n >= 4 ? b[at + 2] | b[at + 3] << 8 : -1, result = -1, error = -1;
            if (message == 0x008F && outcome == 0) Keys(link, b, at + 4, n - 4);
            for (int o = at + 4; o + 3 <= at + n; ) {
                int t = b[o], l = b[o + 1] | b[o + 2] << 8;
                if (o + 3 + l > at + n) break;
                if (t == 2 && l == 4) { result = b[o + 3] | b[o + 4] << 8; error = b[o + 5] | b[o + 6] << 8; }
                o += 3 + l;
            }
            Note("client " + link + ": the modem's answer to 0x" + message.ToString("x4") + ": " + (outcome == 0 ? "result " + result + " error " + error : "none came"));
            return;
        }
        if (message != 0x008E) { Note("client " + link + ": the modem said 0x" + message.ToString("x4") + ", " + (n - 2) + " bytes"); return; }
        uint state = 0xffffffff, number = 0;
        int technology = 0;
        bool numbered = false, four = false, sixth = false;
        for (int o = at + 2; o + 3 <= at + n; ) {
            int t = b[o], l = b[o + 1] | b[o + 2] << 8;
            if (o + 3 + l > at + n) break;
            if (t == 1 && l == 4) state = BitConverter.ToUInt32(b, o + 3);
            if (t == 2 && l == 4) { number = BitConverter.ToUInt32(b, o + 3); numbered = true; }
            if (t == 0x10 && l == 2) technology = b[o + 3] | b[o + 4] << 8;
            if (t == 0x12) four = true;
            if (t == 0x14) sixth = true;
            o += 3 + l;
        }
        asks++;
        byte mux = (byte)(18 + link / 2);
        string about = "client " + link + " (mux " + mux + ", IPv" + ((link & 1) != 0 ? 6 : 4) + "): link request, state " + state + ", technology 0x" + technology.ToString("x4")
                       + (four ? ", IPv4 given" : "") + (sixth ? ", IPv6 given" : "");
        if (!numbered) { Note(about + ": no number in it, not answered"); return; }
        bool works;
        string why;
        if (state == 1 && technology == 0x8021) {
            byte[] ask = new byte[HEAD + 2];
            ask[0] = 1; ask[1] = (byte)link; ask[2] = 2; ask[4] = 0x8F;
            waiting[link] = number;
            if (Write(ask)) { Note(about + ": the tunnel's keys asked for"); return; }
            waiting.Remove(link);
        }
        if (state == 0) {
            Tunnel t;
            lock (gate) { if (tunnels.TryGetValue(mux, out t)) { tunnels.Remove(mux); said.Add("tunnel on mux " + mux + ": " + t.outN + " packets in, " + t.inN + " out, " + t.bad + " refused, " + t.old + " seen before"); Forget(t); } }
            Close(mux); works = true; why = "the link's sockets are closed"; }
        else if (state == 1 && technology == 0x8020 && (link & 1) == 0) { works = Ready(); why = works ? "sockets open on the Wi-Fi address" : "no socket on the Wi-Fi address"; }
        else { works = false; why = technology == 0x8021 ? "the driver did not take the question for the keys" : "not carried here"; }
        bool sent = Answer(link, number, works);
        if (sent) answered++;
        Note(about + ": answered " + (works ? 1 : 0) + " (" + why + ")" + (sent ? "" : "; the driver did not take the answer, error " + lastWriteError));
    }
    static volatile int badReads; // in a row: the driver was restarted or has no modem
    public static bool Alive() { return badReads < 50; }
    static void Reader(object o) {
        IntPtr hr = (IntPtr)o;
        byte[] wait = BitConverter.GetBytes((uint)1), buf = new byte[(HEAD + LONGEST) * 4];
        while (!stop) {
            uint got;
            if (!DeviceIoControl(hr, READ, wait, 4, buf, (uint)buf.Length, out got, IntPtr.Zero)) {
                int e = Marshal.GetLastWin32Error();
                if (stop) break;
                readErrors++; lastReadError = e; badReads++;
                Thread.Sleep(100);
                continue;
            }
            reads++; badReads = 0;
            for (int at = 0; at + HEAD <= got; ) {
                int kind = buf[at], link = buf[at + 1], n = buf[at + 2] | buf[at + 3] << 8;
                if (at + HEAD + n > got) break;
                records++;
                try { Record(kind, link, buf, at + HEAD, n); }
                catch (SocketException x) { Note("record of kind " + kind + ": socket error " + x.SocketErrorCode); }
                catch (Exception x) { Note("record of kind " + kind + ": " + x.GetType().Name); }
                at += HEAD + n;
            }
            Array.Clear(buf, 0, (int)got);
        }
    }
    static void Receiver() {
        byte[] buf = new byte[65536];
        List<Socket> ready = new List<Socket>();
        Dictionary<Socket, Flow> by = new Dictionary<Socket, Flow>();
        while (!stop) {
            ready.Clear(); by.Clear();
            lock (gate) { foreach (Flow f in flows.Values) { ready.Add(f.s); by[f.s] = f; } }
            if (ready.Count == 0) { Thread.Sleep(20); continue; }
            try { Socket.Select(ready, null, null, 50000); }
            catch (SocketException) { Thread.Sleep(20); continue; }
            catch (ObjectDisposedException) { continue; }
            foreach (Socket s in ready) {
                Flow f = by[s];
                EndPoint ep = new IPEndPoint(IPAddress.Any, 0);
                int n;
                try { n = s.ReceiveFrom(buf, ref ep); }
                catch (SocketException x) { Note("mux " + f.mux + ", the modem's port " + f.port + ": receive error " + x.SocketErrorCode); continue; }
                catch (ObjectDisposedException) { continue; }
                IPEndPoint r = (IPEndPoint)ep;
                f.inN++; f.inB += n;
                Note("in, port " + r.Port + ", " + n + " bytes: " + What(r.Port, buf, 0, n));
                try { if (r.Port != 4500 || !FromTunnel(buf, n)) ToModem(f, r.Address.GetAddressBytes(), r.Port, buf, n); }
                catch (Exception x) { Note("to the modem: " + x.GetType().Name); }
                Array.Clear(buf, 0, n);
            }
        }
    }
    public static int Stands() { lock (gate) { return tunnels.Count; } }
    // Holds the pipe while go() says so: tells Wi-Fi up (w, 56 bytes, wiped), carries, tells Wi-Fi gone. wish: what each of the
    // two subscriptions shall have (0 off, 1 cellular first, 2 Wi-Fi first), looked at all the time. told/gone: 0 or the Windows error.
    public static string[] Session(byte[] w, IPAddress address, Func<int, int> wish, Func<bool> go, out int told, out int gone) {
        uint returned;
        tunnels.Clear(); waiting.Clear(); noTunnel = kept = 0;
        flows = new Dictionary<int, Flow>(); parts = new Dictionary<string, Part>(); said = new List<string>();
        stop = false; badReads = 0; local = address; t0 = DateTime.UtcNow; told = -1; gone = -1;
        now[0] = now[1] = 0;
        reads = readErrors = lastReadError = records = packets = six = odd = other = pieces = writes = busy = writeErrors = lastWriteError = asks = answered = back = backLost = unsaid = 0;
        IntPtr hr = CreateFileW("\\\\.\\Op8Wifi", 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero);
        if (hr == new IntPtr(-1)) { told = Marshal.GetLastWin32Error(); Array.Clear(w, 0, w.Length); return new string[0]; }
        hw = CreateFileW("\\\\.\\Op8Wifi", 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero);
        if (hw == new IntPtr(-1)) { told = Marshal.GetLastWin32Error(); CloseHandle(hr); Array.Clear(w, 0, w.Length); return new string[0]; }
        Thread reader = new Thread(Reader), receiver = new Thread(Receiver);
        reader.IsBackground = true; receiver.IsBackground = true;
        reader.Start(hr); receiver.Start();
        Thread.Sleep(600); // (the first read waits in the driver: the pipe is held)
        told = DeviceIoControl(hw, TELL, w, (uint)w.Length, null, 0, out returned, IntPtr.Zero) ? 0 : Marshal.GetLastWin32Error();
        Array.Clear(w, 0, w.Length);
        Note("Wi-Fi told up: " + told + "; reads so far " + reads + ", read errors " + readErrors + " (last " + lastReadError + ")");
        while (told == 0 && go()) {
            Thread.Sleep(200);
            KeepOpen();
            if ((DateTime.UtcNow - t0).TotalSeconds < 5) continue;
            for (int sub = 1; sub <= 2; sub++) { int mode = wish(sub); if (mode != now[sub - 1]) Tell(sub, mode); }
        }
        for (int sub = 2; sub >= 1; sub--) if (now[sub - 1] != 0) Tell(sub, 0);
        byte[] g = new byte[56];
        g[0] = 2;
        gone = DeviceIoControl(hw, TELL, g, (uint)g.Length, null, 0, out returned, IntPtr.Zero) ? 0 : Marshal.GetLastWin32Error();
        Note("Wi-Fi told gone: " + gone);
        Thread.Sleep(told == 0 ? 5000 : 500); // (the modem's closing requests are answered)
        stop = true;
        CancelIoEx(hr, IntPtr.Zero);
        bool ended = reader.Join(3000);
        receiver.Join(1500);
        lock (gate) {
            foreach (Flow f in flows.Values) { Sum(f); try { f.s.Close(); } catch (Exception) { } }
            flows.Clear(); parts.Clear();
            foreach (Tunnel t in tunnels.Values) { said.Add("tunnel on mux " + t.mux + ": " + t.outN + " packets in, " + t.inN + " out, " + t.bad + " refused, " + t.old + " seen before"); Forget(t); }
            if (noTunnel != 0) said.Add("the tunnel's packets without a tunnel or a socket: " + noTunnel);
            if (kept != 0) said.Add("the translator's mapping kept open: " + kept + " times");
            tunnels.Clear(); waiting.Clear();
            said.Add("pipe: " + reads + " reads, " + readErrors + " read errors (last " + lastReadError + "), " + records + " records; the reader " + (ended ? "ended" : "did not end in 3 s"));
            said.Add("from the modem: " + packets + " packets (" + six + " IPv6, " + odd + " odd, " + other + " not UDP or over the limit, " + pieces + " pieces); link requests " + asks + ", answered " + answered);
            said.Add("to the modem: " + back + " packets written, " + backLost + " not taken; writes " + writes + ", ring full " + busy + " times, write errors " + writeErrors + " (last " + lastWriteError + "); " + unsaid + " lines not kept");
        }
        CloseHandle(hr); CloseHandle(hw);
        return said.ToArray();
    }
}
