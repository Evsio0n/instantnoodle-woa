// SPDX-License-Identifier: MIT
// A code to the network (USSD) and its answer (struct mdm_ussd in drivers/modem/op8mdm/src/core/mdm.h). The network's text is shown and kept
// nowhere; the driver wipes its copy when this program is done with it (End).
using System;
using System.Text;
using System.Threading.Tasks;

namespace Dialer.Systems {
    public enum UssdStep { None = 0, Waiting = 1, Told = 2, Asked = 3, Failed = 4, Bad = 5, Ended = 6 }

    public sealed class UssdState {
        public int Error; public uint Serial, Code, Cause; public UssdStep Step; public string Text = "";
        public static UssdState Read(byte[] b, int error) {
            var s = new UssdState { Error = error };
            if (error != 0) return s;
            s.Serial = BitConverter.ToUInt32(b, 0); s.Step = (UssdStep)BitConverter.ToUInt32(b, 4);
            s.Code = BitConverter.ToUInt32(b, 8); s.Cause = BitConverter.ToUInt32(b, 12);
            s.Text = Encoding.Unicode.GetString(b, 20, 2 * (int)Math.Min(BitConverter.ToUInt32(b, 16), 256u)).TrimEnd('\0', '\r', '\n', ' ');
            return s;
        }
    }

    public sealed class UssdSystem {
        public const int StateBytes = 20 + 2 * 256;
        const byte Send = 1, Answer = 2, Cancel = 3;
        readonly IPhoneDevice device;
        /// A text may still be in the driver.
        public bool Open { get; private set; }
        public UssdSystem(IPhoneDevice device) { this.device = device; }

        public Task<UssdState> Start(byte[] code) { return Task.Run(() => Say(Send, code)); }
        public Task<UssdState> Reply(string text) { return Task.Run(() => Say(Answer, Encoding.ASCII.GetBytes(text))); }
        /// The exchange ended, and the text wiped in the driver.
        public Task End() { return Task.Run(() => { if (device.Ussd(new[] { Cancel }) == 0) Open = false; }); }
        /// What the network's question may be answered with here.
        public static bool CanReply(string text) {
            foreach (char c in text) if (c < ' ' || c > '~') return false;
            return text.Length > 0 && text.Length <= 182;
        }

        UssdState Now() { var b = new byte[StateBytes]; UssdState s = UssdState.Read(b, device.UssdState(b)); Array.Clear(b, 0, b.Length); return s; }
        /// Sent, then waited for: the network has a minute.
        UssdState Say(byte what, byte[] text) {
            UssdState before = Now();
            if (before.Error != 0) return before;
            var all = new byte[1 + text.Length];
            all[0] = what; text.CopyTo(all, 1);
            int e = device.Ussd(all);
            for (int i = 0; e == 170 && i < 30; i++) { System.Threading.Thread.Sleep(100); e = device.Ussd(all); }
            Array.Clear(all, 0, all.Length); Array.Clear(text, 0, text.Length);
            if (e != 0) return new UssdState { Error = e };
            Open = true;
            DateTime until = DateTime.UtcNow.AddSeconds(60);
            while (DateTime.UtcNow < until) {
                System.Threading.Thread.Sleep(250);
                UssdState s = Now();
                if (s.Error != 0 || s.Serial != before.Serial && s.Step != UssdStep.Waiting) return s;
            }
            return new UssdState { Step = UssdStep.Waiting };
        }
    }
}
