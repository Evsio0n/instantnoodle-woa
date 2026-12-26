// SPDX-License-Identifier: MIT
// Changed from WOA-Project/woadialer Dialer/Systems/CallSystem.cs (MIT, see licenses/woadialer.txt).
// Windows' phone lines (PhoneLine, CallManager) do not exist here, so the calls come from the modem driver.
using System;
using System.Collections.Generic;
using System.Threading;
using System.Threading.Tasks;
using System.Windows.Threading;

namespace Dialer.Systems {
    public enum CallState { Dialing = 1, Incoming = 2, ActiveTalking = 3, Connecting = 4, Alerting = 5, OnHold = 6, Waiting = 7, Disconnecting = 8, Disconnected = 9, Setup = 10 }

    public sealed class Call {
        public byte Id, Slot /* of the card, 0 unknown */; public CallState State; public bool Outgoing;
        public DateTime? TalkingSince; // null too when the talk had begun before this program looked
        public string Number; public bool Hidden; // the other party's: null not known, "" none given; Hidden: withheld by the caller
    }

    /// The driver's state as one unchanging picture. Error: the Win32 error when it could not be read.
    public sealed class PhoneState {
        public int Error; public uint Serial, Ims, Dial, DialError, Sound, SmsIn, SmsOut, SmsKept; public bool Speaker;
        public const int Bytes = 256; // (more than any driver so far gives)
        public List<Call> Calls = new List<Call>(); public Fluent.SimCards Cards;
        public static PhoneState Read(byte[] b, int error) {
            var s = new PhoneState { Error = error };
            if (error != 0) return s;
            Func<int, uint> u = at => BitConverter.ToUInt32(b, at);
            s.Serial = u(0);
            for (int i = 0; i < Math.Min(u(4), 4u); i++) {
                int at = 8 + 8 * i;
                s.Calls.Add(new Call { Id = b[at], State = (CallState)b[at + 1], Outgoing = b[at + 3] == 1, Slot = b[at + 5] });
            }
            s.Ims = u(40); s.Dial = u(44); s.DialError = u(48); s.Sound = u(52); s.Speaker = u(56) != 0;
            s.SmsIn = u(60); s.SmsOut = u(64); s.SmsKept = u(68);
            s.Cards = Fluent.SimCards.Read(b);
            return s;
        }
        public bool HandsFree { get { return Speaker || (Sound >> 16 & 0xff) == 2; } }
        /// struct mdm_parties of the driver : four times id, slot, how, length and 84 bytes of digits.
        public const int PartyBytes = 4 * 88;
        public string Who = ""; // to see a change
        public void Parties(byte[] b) {
            for (int at = 0; at + 88 <= b.Length; at += 88) {
                Call c = Calls.Find(x => x.Id == b[at] && x.Slot == b[at + 1]);
                if (b[at] == 0 || c == null) continue;
                c.Hidden = b[at + 2] == 1;
                c.Number = b[at + 2] == 0 ? System.Text.Encoding.ASCII.GetString(b, at + 4, Math.Min((int)b[at + 3], 81)) : "";
                Who += c.Id + "/" + c.Slot + "/" + c.Number + ";";
            }
        }
        public uint KeysTaken { get { return Sound >> 24 & 15; } } // counts, 4 bits
        public uint KeysRefused { get { return Sound >> 28; } }
        public bool Ringing { get { return Calls.Exists(c => c.State == CallState.Incoming); } }
        /// A second call beside the one talked on: waiting to be answered, or held.
        public Call OtherCall { get { return Calls.Find(c => c.State == CallState.Waiting) ?? (Calls.Count > 1 ? Calls.Find(c => c.State == CallState.OnHold) : null); } }
        /// The call a person means: the ringing one, then the one talked on.
        public Call ActiveCall { get {
            return Calls.Find(c => c.State == CallState.Incoming) ?? Calls.Find(c => c.State == CallState.ActiveTalking)
                ?? Calls.Find(c => c.State != CallState.Disconnected) ?? (Calls.Count > 0 ? Calls[0] : null);
        } }
    }

    public sealed class CallSystem : IDisposable {
        sealed class Order { public PhoneRequest What; public byte[] Input; public TaskCompletionSource<int> Done; }
        readonly IPhoneDevice device; readonly Dispatcher ui;
        readonly Queue<Order> orders = new Queue<Order>();
        readonly AutoResetEvent wake = new AutoResetEvent(false);
        volatile bool stop;

        public PhoneState State { get; private set; }
        public event Action<PhoneState> StateChanged; // on the window's thread

        public CallSystem(IPhoneDevice device, Dispatcher ui) { this.device = device; this.ui = ui; State = new PhoneState { Error = -1 }; }
        public void Start() { new Thread(Work) { IsBackground = true, Name = "Op8Phone" }.Start(); }
        public void Dispose() { stop = true; wake.Set(); }

        /// 0 or the Win32 error. The input is wiped once the driver has it.
        public Task<int> Ask(PhoneRequest what, byte[] input) {
            var o = new Order { What = what, Input = input, Done = new TaskCompletionSource<int>() };
            lock (orders) orders.Enqueue(o);
            wake.Set();
            return o.Done.Task;
        }

        void Work() {
            byte[] b = new byte[PhoneState.Bytes], who = new byte[PhoneState.PartyBytes];
            PhoneState last = null;
            while (!stop) {
                Order o = null;
                lock (orders) if (orders.Count > 0) o = orders.Dequeue();
                if (o != null) {
                    // 170: the driver has not taken the request before this one yet, so this one was not accepted. Keys are asked
                    // again by their sender, so that hanging up need not wait behind them.
                    int e = device.Ask(o.What, o.Input);
                    for (int i = 0; e == 170 && o.What != PhoneRequest.Keys && i < 50 && !stop; i++) { Thread.Sleep(100); e = device.Ask(o.What, o.Input); }
                    if (o.Input != null) Array.Clear(o.Input, 0, o.Input.Length);
                    o.Done.SetResult(e);
                }
                PhoneState now = PhoneState.Read(b, device.State(b));
                Times(last, now);
                if (now.Calls.Count > 0 && device.Parties(who) == 0) now.Parties(who); // (an older driver has none)
                Array.Clear(who, 0, who.Length);
                if (last == null || last.Error != now.Error || last.Serial != now.Serial || last.Sound != now.Sound || last.Who != now.Who) {
                    PhoneState tell = now;
                    ui.BeginInvoke(new Action(() => { State = tell; if (StateChanged != null) StateChanged(tell); }));
                }
                last = now;
                wake.WaitOne(now.Error != 0 ? 2000 : now.Calls.Count > 0 ? 300 : 700);
            }
        }
        /// The driver gives no times: the talk began when this program saw the call turn to talking.
        static void Times(PhoneState last, PhoneState now) {
            foreach (Call c in now.Calls) {
                if (c.State != CallState.ActiveTalking && c.State != CallState.OnHold) continue;
                Call before = last == null ? null : last.Calls.Find(x => x.Id == c.Id);
                if (before != null && before.TalkingSince.HasValue) c.TalkingSince = before.TalkingSince;
                else if (before != null && before.State != CallState.ActiveTalking && before.State != CallState.OnHold) c.TalkingSince = DateTime.UtcNow;
            }
        }
    }
}
