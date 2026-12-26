// SPDX-License-Identifier: MIT
// What the modem driver's phone device tells (struct mdm_phone in drivers/modem/op8mdm/src/core/mdm.h): whether the phone service (IMS) is up
// (byte 40: 2 registered), the two cards, and by which card the last messages came. It is opened for the question only.
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using Fluent;
using Microsoft.Win32.SafeHandles;

namespace Chat.Common {
    static class PhoneService {
        [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
        static extern SafeFileHandle CreateFile(string name, uint access, uint share, IntPtr security, uint create, uint flags, IntPtr template);
        [DllImport("kernel32.dll", SetLastError = true)]
        static extern bool DeviceIoControl(SafeFileHandle h, uint code, byte[] i, int il, byte[] o, int ol, out int got, IntPtr overlapped);

        /// The driver's state, 0 where it has nothing; null: no driver.
        static byte[] State() {
            var o = new byte[256];
            int got;
            using (SafeFileHandle h = CreateFile(@"\\.\Op8Phone", 0x80000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero))
                return !h.IsInvalid && DeviceIoControl(h, 0x00220000u | 1u << 14 | 0x800u << 2, null, 0, o, o.Length, out got, IntPtr.Zero) && got >= 72 ? o : null;
        }
        public static bool Up() { byte[] o = State(); return o != null && BitConverter.ToUInt32(o, 40) == 2; }
        public static SimCards Cards() { byte[] o = State(); return o == null ? null : SimCards.Read(o); }

        /// The card messages (and calls) go out by from now on; true once the driver has it so. 0: the one Windows uses.
        public static async Task<bool> Line(int slot) {
            for (int i = 0; i < 40; i++) {
                SimCards c = Cards();
                if (c == null || c.Data == 0) return false;
                if (c.Line == slot) return true;
                if (i % 10 == 0) {
                    int got;
                    using (SafeFileHandle h = CreateFile(@"\\.\Op8Phone", 0xC0000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero))
                        if (!h.IsInvalid) DeviceIoControl(h, 0x00220000u | 2u << 14 | 0x809u << 2, BitConverter.GetBytes((uint)slot), 4, null, 0, out got, IntPtr.Zero);
                }
                await Task.Delay(50);
            }
            return false;
        }
        /// The last messages the modem took, by the network's own time (UTC), and the slot of the card each came by.
        public static List<KeyValuePair<DateTime, int>> Arrivals() {
            var list = new List<KeyValuePair<DateTime, int>>();
            byte[] o = State();
            for (int i = 0; o != null && i < 16; i++) {
                DateTime at;
                if (o[92 + 8 * i] != 0 && Stamp(o, 93 + 8 * i, out at)) list.Add(new KeyValuePair<DateTime, int>(at, o[92 + 8 * i]));
            }
            return list;
        }
        /// 3GPP TS 23.040, 9.2.3.11: year to second and the zone in quarters of an hour, each two digits, the low one first.
        static bool Stamp(byte[] o, int at, out DateTime utc) {
            var v = new int[7];
            for (int i = 0; i < 7; i++) v[i] = (o[at + i] & (i == 6 ? 7 : 15)) * 10 + (o[at + i] >> 4);
            utc = DateTime.MinValue;
            if (v[1] < 1 || v[1] > 12 || v[2] < 1 || v[2] > DateTime.DaysInMonth(2000 + v[0] % 100, v[1]) || v[3] > 23 || v[4] > 59 || v[5] > 59 || v[6] > 56) return false;
            utc = new DateTime(2000 + v[0], v[1], v[2], v[3], v[4], v[5], DateTimeKind.Utc).AddMinutes((o[at + 6] & 8) != 0 ? 15 * v[6] : -15 * v[6]);
            return true;
        }
    }
}
