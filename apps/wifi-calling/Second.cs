// SPDX-License-Identifier: MIT
// The device of Windows' second cellular interface (drivers/modem/op8mdm/src/windows/other.c says why it is not the modem's child): a software
// device below the root, for which Windows loads op8mdm. It is there while this service runs. Made when the driver says that the
// other card is ready, and only with HKLM\SOFTWARE\Op8\WifiCalling, Second = 1 (always) or 2 (this once: 0 is on the disk before
// the device is made, so that a start after a crash is without it). SecondResult: 0 the device works, else Windows' error, or
// 0x10000 + the problem code Device Manager shows for it. SecondStarts counts the starts in which it did not stand for a minute:
// after two of them in a row it is not made any more, so that a crash cannot repeat at every start.
using System;
using System.Runtime.InteropServices;
using System.Threading;
using Microsoft.Win32;

public static class Op8Second {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct Info {
        public int Size;
        public string InstanceId; public IntPtr HardwareIds, CompatibleIds, ContainerId;
        public int Capabilities;
        public string Description, Location; public IntPtr Security;
    }
    [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode)]
    static extern int SwDeviceCreate(string enumerator, string parent, ref Info info, int properties, IntPtr list, IntPtr done, IntPtr context, out IntPtr device);
    [DllImport("cfgmgr32.dll")] static extern void SwDeviceClose(IntPtr device);
    [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode)] static extern int CM_Locate_DevNodeW(out int node, string id, int flags);
    [DllImport("cfgmgr32.dll")] static extern int CM_Get_DevNode_Status(out int status, out int problem, int node, int flags);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern IntPtr GetModuleHandle(string name);
    [DllImport("kernel32.dll", CharSet = CharSet.Ansi)] static extern IntPtr GetProcAddress(IntPtr module, string name);
    const string Key = @"SOFTWARE\Op8\WifiCalling";
    const int SilentInstall = 2, DriverRequired = 8;
    const int Started = 8; // DN_STARTED
    static IntPtr device; static bool asked, stands, named; static DateTime made, seen, other;

    static bool Wanted() {
        using (RegistryKey k = Registry.LocalMachine.OpenSubKey(Key, true)) {
            object v = k == null ? null : k.GetValue("Second");
            if (!(v is int) || (int)v != 1 && (int)v != 2) return false;
            object n = k.GetValue("SecondStarts");
            int starts = n is int ? (int)n : 0;
            if (starts >= 2) return false;
            if ((int)v == 2) k.SetValue("Second", 0, RegistryValueKind.DWord);
            k.SetValue("SecondStarts", starts + 1, RegistryValueKind.DWord);
            k.Flush();
            return true;
        }
    }
    // Asked every few seconds with the driver's state (Op8Carry.Cards gives it). Windows asks for the operator's name only
    // when an interface comes, and the name says whether the calls go over Wi-Fi: so it comes when that is known (or after a minute),
    // and comes anew when it has been otherwise for half a minute, but not during a call.
    public static void Look(byte[] phone) {
        DateTime now = DateTime.UtcNow;
        int data = BitConverter.ToInt32(phone, 76), slot = 3 - data;
        if (phone[224] != 1 || data != 1 && data != 2) return;
        bool cellular = phone[80 + 4 * (slot - 1) + 1] == 1, wifi = phone[225 + slot - 1] == 1, name = wifi && !cellular;
        if (seen == DateTime.MinValue) seen = now;
        if (!asked) {
            if (!cellular && !wifi && (now - seen).TotalSeconds < 60) return;
            if (!Wanted()) return;
            asked = true;
            made = now;
            Make(); named = name;
            return;
        }
        if (device == IntPtr.Zero) return;
        if (!stands && (now - made).TotalSeconds >= 60) {
            stands = true;
            using (RegistryKey k = Registry.LocalMachine.CreateSubKey(Key)) k.SetValue("SecondStarts", 0, RegistryValueKind.DWord);
        }
        if (name == named) { other = DateTime.MinValue; return; }
        if (other == DateTime.MinValue) other = now;
        if ((now - other).TotalSeconds < 30 || BitConverter.ToInt32(phone, 4) != 0) return;
        other = DateTime.MinValue;
        Close();
        Thread.Sleep(2000);
        Make(); named = name;
    }
    static void Make() {
        IntPtr ids = Marshal.StringToHGlobalUni("OP8MDM\\CELL2\0"); // (a list: a second zero follows)
        var info = new Info { InstanceId = "CELL2", HardwareIds = ids, Capabilities = SilentInstall | DriverRequired,
            Description = "OnePlus 8 SDX55 modem, the other card (op8mdm)", Location = "OnePlus 8 modem" };
        info.Size = Marshal.SizeOf(typeof(Info));
        // Windows wants the callback to lie in a loaded module, which a .NET delegate does not (it refuses with
        // 0x8007007E). So it gets a function of its own that takes nothing and does nothing, and the device is asked for its state instead.
        IntPtr nothing = GetProcAddress(GetModuleHandle("kernel32.dll"), "GetCurrentProcessId");
        int result = SwDeviceCreate("OP8MDM", "HTREE\\ROOT\\0", ref info, 0, IntPtr.Zero, nothing, IntPtr.Zero, out device);
        if (result < 0) device = IntPtr.Zero;
        else {
            int node, status = 0, problem = 0;
            for (int i = 0; i < 100; i++) { // 20 s: the first time Windows looks for the driver
                if (CM_Locate_DevNodeW(out node, "SWD\\OP8MDM\\CELL2", 0) == 0 && CM_Get_DevNode_Status(out status, out problem, node, 0) == 0
                    && (status & Started) != 0 && problem == 0) break;
                Thread.Sleep(200);
            }
            result = (status & Started) != 0 && problem == 0 ? 0 : 0x10000 + problem;
        }
        Marshal.FreeHGlobal(ids);
        using (RegistryKey k = Registry.LocalMachine.CreateSubKey(Key)) k.SetValue("SecondResult", result, RegistryValueKind.DWord);
    }
    public static void Close() {
        IntPtr d = Interlocked.Exchange(ref device, IntPtr.Zero);
        if (d != IntPtr.Zero) SwDeviceClose(d);
    }
}
