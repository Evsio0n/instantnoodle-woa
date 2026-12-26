// SPDX-License-Identifier: MIT
// The call side of op8mdm, \\.\Op8Phone (struct mdm_phone in drivers/modem/op8mdm/src/core/mdm.h). It is opened for each request and closed
// again, so that this program never holds the driver.
using System;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;

namespace Dialer.Systems {
    public enum PhoneRequest { Dial = 1, Answer = 2, End = 3, Speaker = 4, Keys = 5, Manage = 6 /* 1 the other call ended, 2 this one ended and the other taken, 3 swapped */, Line = 9 /* the card: 0 as the data, 1, 2 */ }

    public interface IPhoneDevice {
        /// 0 or the Win32 error; state: PhoneState.Bytes, 0 where the driver has nothing.
        int State(byte[] state);
        int Parties(byte[] who); // PhoneState.PartyBytes
        int Ask(PhoneRequest what, byte[] input);
        /// USSD: what (1 a code, 2 an answer, 3 the end) and its text; state: UssdSystem.StateBytes.
        int Ussd(byte[] what);
        int UssdState(byte[] state);
    }

    public sealed class Op8PhoneDevice : IPhoneDevice {
        [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
        static extern SafeFileHandle CreateFile(string name, uint access, uint share, IntPtr security, uint create, uint flags, IntPtr template);
        [DllImport("kernel32.dll", SetLastError = true)]
        static extern bool DeviceIoControl(SafeFileHandle h, uint code, byte[] i, int il, byte[] o, int ol, out int got, IntPtr overlapped);

        static int Io(uint function, byte[] i, byte[] o, out int got) {
            got = 0;
            using (SafeFileHandle h = CreateFile(@"\\.\Op8Phone", 0xC0000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
                if (h.IsInvalid) return Marshal.GetLastWin32Error();
                // CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800 + function, METHOD_BUFFERED, read for the state, write for the rest)
                uint code = 0x00220000u | (function == 0 || function == 8 || function == 10 ? 1u : 2u) << 14 | (0x800u + function) << 2;
                return DeviceIoControl(h, code, i, i == null ? 0 : i.Length, o, o == null ? 0 : o.Length, out got, IntPtr.Zero) ? 0 : Marshal.GetLastWin32Error();
            }
        }
        public int State(byte[] state) {
            Array.Clear(state, 0, state.Length);
            int got, e = Io(0, null, state, out got);
            return e != 0 ? e : got < 72 ? 24 /* ERROR_BAD_LENGTH */ : 0;
        }
        public int Parties(byte[] who) { int got, e = Io(10, null, who, out got); return e != 0 ? e : got < who.Length ? 24 : 0; }
        public int Ask(PhoneRequest what, byte[] input) { int got; return Io((uint)what, input, null, out got); }
        public int Ussd(byte[] what) { int got; return Io(7, what, null, out got); }
        public int UssdState(byte[] state) { int got, e = Io(8, null, state, out got); return e != 0 ? e : got < state.Length ? 24 : 0; }
    }
}
