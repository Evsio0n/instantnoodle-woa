// SPDX-License-Identifier: MIT
// Windows' list of connections shows a connection's own name ("Cellular 18"). This gives the connection of a card without a
// cellular network the name of its card's operator, as Windows has it from the card, with " Wifi Call" behind it while the card's calls go over Wi-Fi. Nothing is
// logged. The registration Windows is told of is not touched.
using System;
using System.Management;
using System.Net.NetworkInformation;
using System.Runtime.InteropServices;

public static class Op8Names {
    [StructLayout(LayoutKind.Sequential)]
    struct Provider { [MarshalAs(UnmanagedType.BStr)] public string Id; public int State; [MarshalAs(UnmanagedType.BStr)] public string Name; public uint DataClass; }
    [ComImport, Guid("DCBBBAB6-2001-4BBB-AAEE-338E368AF6FA"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IMbnInterface {
        [return: MarshalAs(UnmanagedType.BStr)] string InterfaceID();
        void GetInterfaceCapability(IntPtr notUsed);
        void GetSubscriberInformation(IntPtr notUsed);
        void GetReadyState(IntPtr notUsed);
        void InEmergencyMode(IntPtr notUsed);
        void GetHomeProvider(out Provider p);
    }
    [ComImport, Guid("DCBBBAB6-201B-4BBB-AAEE-338E368AF6FA"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IMbnInterfaceManager {
        void GetInterface([MarshalAs(UnmanagedType.LPWStr)] string id, out IMbnInterface one);
    }
    static readonly Guid manager = new Guid("BDFEE05B-4418-11DD-90ED-001C257CCFF1");
    const string Second = "the other card", Words = " Wifi Call";

    // `phone`: the driver's state, as Op8Carry.Cards gives it. True: the names are as they should be.
    public static bool Set(byte[] phone) {
        int data = (int)BitConverter.ToUInt32(phone, 76);
        bool all = true;
        if (data != 1 && data != 2) return false;
        foreach (NetworkInterface n in NetworkInterface.GetAllNetworkInterfaces()) {
            if (n.Description.IndexOf("(op8mdm)", StringComparison.Ordinal) < 0) continue;
            bool second = n.Description.IndexOf(Second, StringComparison.Ordinal) >= 0;
            int slot = second ? 3 - data : data;
            bool cellular = phone[80 + 4 * (slot - 1) + 1] == 1, wifi = phone[225 + slot - 1] == 1;
            if (cellular && !second && !n.Name.EndsWith(Words)) continue; // (Windows shows the operator by itself)
            string name = Operator(n.Id);
            if (name == null) { all = false; continue; }
            if (wifi) name += Words;
            if (n.Name != name) all &= Rename(n.Id, name);
        }
        return all;
    }
    // The home operator's name Windows has for this interface, or null.
    static string Operator(string id) {
        object made = null; IMbnInterface one = null;
        try {
            made = Activator.CreateInstance(Type.GetTypeFromCLSID(manager, true));
            ((IMbnInterfaceManager)made).GetInterface(id, out one);
            Provider p;
            one.GetHomeProvider(out p);
            string s = (p.Name ?? "").Trim();
            if (s.EndsWith(Words)) s = s.Substring(0, s.Length - Words.Length); // (the driver says it too)
            foreach (char c in "\\/:*?\"<>|") s = s.Replace(c.ToString(), ""); // (not allowed in a connection's name)
            return s.Length == 0 ? null : s;
        } catch (COMException) { return null; } // (no card, or not read yet: asked again)
        catch (InvalidCastException) { return null; }
        finally { if (one != null) Marshal.ReleaseComObject(one); if (made != null) Marshal.ReleaseComObject(made); }
    }
    static bool Rename(string id, string name) {
        try {
            using (var s = new ManagementObjectSearcher(@"root\StandardCimv2", "SELECT * FROM MSFT_NetAdapter WHERE InterfaceGuid='" + id + "'"))
                foreach (ManagementObject o in s.Get())
                    using (o) {
                        ManagementBaseObject a = o.GetMethodParameters("Rename");
                        a["NewName"] = name;
                        o.InvokeMethod("Rename", a, null);
                        return true;
                    }
        } catch (ManagementException) { } // (another connection has this name)
        return false;
    }
}
