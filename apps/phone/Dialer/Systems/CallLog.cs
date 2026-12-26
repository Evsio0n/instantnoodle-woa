// SPDX-License-Identifier: MIT
// The list of calls: made, answered and missed, with number, card, time and length. It is the user's alone: one file in their
// profile, encrypted for their Windows account (DPAPI), on this phone only.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Security.Cryptography;
using System.Text;

namespace Dialer.Systems {
    public enum CallEnd { Answered = 0, Missed = 1, Declined = 2, NotReached = 3 }

    public sealed class CallEntry {
        public DateTime At; // UTC
        public bool Outgoing, Hidden; public int Slot, Seconds; public CallEnd End; public string Number = "";
    }

    public sealed class CallLog {
        sealed class Live { public CallEntry Entry; public DateTime? Talk; public bool Declined; }
        const int Most = 300;
        readonly string file = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "OP8Dialer", "calls.dat");
        readonly Dictionary<int, Live> live = new Dictionary<int, Live>();
        readonly List<CallEntry> entries = new List<CallEntry>(); // newest first
        string dialled = ""; DateTime dialledAt;

        public IList<CallEntry> Entries { get { return entries; } }
        public event Action Changed;
        public event Action<CallEntry> Missed;
        public string Problem { get; private set; } // null: the list was read and written

        public CallLog() { if (Fluent.Demo.On) Invent(); else Load(); }

        /// The number about to be dialled: the entry's when the modem does not say it itself.
        public void Dialling(string number) { dialled = number; dialledAt = DateTime.UtcNow; }
        /// The modem did not take the dial: no call was there, but the user wants to find the number again.
        public void Refused(int slot) {
            if (dialled.Length == 0) return;
            Add(new CallEntry { At = dialledAt, Outgoing = true, Slot = slot, End = CallEnd.NotReached, Number = dialled });
            dialled = "";
        }
        /// The user turns the ringing (or waiting) call away: then it was not missed.
        public void Declining() { foreach (Live l in live.Values) if (!l.Entry.Outgoing && !l.Talk.HasValue) l.Declined = true; }

        public void Follow(PhoneState s) {
            if (s.Error != 0) return;
            var there = new HashSet<int>();
            foreach (Call c in s.Calls) {
                if (c.State == CallState.Disconnected) continue;
                int key = c.Slot << 8 | c.Id;
                there.Add(key);
                Live l;
                if (!live.TryGetValue(key, out l)) {
                    l = live[key] = new Live { Entry = new CallEntry { At = DateTime.UtcNow, Outgoing = c.Outgoing, Slot = c.Slot } };
                    if (c.Outgoing && (DateTime.UtcNow - dialledAt).TotalSeconds < 60) { l.Entry.Number = dialled; dialled = ""; }
                }
                if (!string.IsNullOrEmpty(c.Number) && !(c.Outgoing && l.Entry.Number.Length > 0)) l.Entry.Number = c.Number;
                l.Entry.Hidden = c.Hidden;
                if (!l.Talk.HasValue && (c.State == CallState.ActiveTalking || c.State == CallState.OnHold)) l.Talk = c.TalkingSince ?? DateTime.UtcNow;
            }
            foreach (int key in new List<int>(live.Keys)) {
                if (there.Contains(key)) continue;
                Live l = live[key];
                live.Remove(key);
                l.Entry.Seconds = l.Talk.HasValue ? Math.Max(1, (int)(DateTime.UtcNow - l.Talk.Value).TotalSeconds) : 0;
                l.Entry.End = l.Talk.HasValue ? CallEnd.Answered : l.Entry.Outgoing ? CallEnd.NotReached : l.Declined ? CallEnd.Declined : CallEnd.Missed;
                Add(l.Entry);
                if (l.Entry.End == CallEnd.Missed && Missed != null) Missed(l.Entry);
            }
        }
        void Add(CallEntry e) {
            entries.Insert(0, e);
            if (entries.Count > Most) entries.RemoveRange(Most, entries.Count - Most);
            Save();
        }
        public void Remove(ICollection<CallEntry> which) { entries.RemoveAll(e => which.Contains(e)); Save(); }
        public void Clear() { entries.Clear(); Save(); }
        /// The last number called, "" when there is none.
        public string LastDialled { get { CallEntry e = entries.Find(x => x.Outgoing && x.Number.Length > 0); return e == null ? "" : e.Number; } }

        void Load() {
            try {
                if (!File.Exists(file)) return;
                foreach (string line in Encoding.UTF8.GetString(ProtectedData.Unprotect(File.ReadAllBytes(file), null, DataProtectionScope.CurrentUser)).Split('\n')) {
                    string[] p = line.Split('|');
                    long ticks; int slot, seconds, end;
                    if (p.Length != 7 || !long.TryParse(p[0], out ticks) || !int.TryParse(p[2], out slot) || !int.TryParse(p[3], out seconds) || !int.TryParse(p[4], out end)) continue;
                    entries.Add(new CallEntry { At = new DateTime(ticks, DateTimeKind.Utc), Outgoing = p[1] == "1", Slot = slot, Seconds = seconds, End = (CallEnd)end, Hidden = p[5] == "1", Number = p[6] });
                }
            }
            catch (CryptographicException) { Problem = "舊的通話記錄讀不出來，已另外保留"; Aside(); }
            catch (IOException e) { Problem = "讀不到通話記錄（0x" + e.HResult.ToString("X8") + "）"; }
            catch (UnauthorizedAccessException) { Problem = "沒有權限讀通話記錄"; }
        }
        // (not thrown away: the account's key may come back)
        void Aside() { try { File.Move(file, file + "." + DateTime.UtcNow.ToString("yyyyMMddHHmmss", CultureInfo.InvariantCulture)); } catch (IOException) { } }
        void Save() {
            if (!Fluent.Demo.On) {
                var t = new StringBuilder();
                foreach (CallEntry e in entries)
                    t.Append(e.At.Ticks).Append('|').Append(e.Outgoing ? '1' : '0').Append('|').Append(e.Slot).Append('|').Append(e.Seconds).Append('|').Append((int)e.End).Append('|').Append(e.Hidden ? '1' : '0').Append('|').Append(e.Number).Append('\n');
                try {
                    Directory.CreateDirectory(Path.GetDirectoryName(file));
                    File.WriteAllBytes(file + ".new", ProtectedData.Protect(Encoding.UTF8.GetBytes(t.ToString()), null, DataProtectionScope.CurrentUser));
                    if (File.Exists(file)) File.Replace(file + ".new", file, null); else File.Move(file + ".new", file);
                    Problem = null;
                }
                catch (IOException e) { Problem = "通話記錄存不下來（0x" + e.HResult.ToString("X8") + "）"; }
                catch (UnauthorizedAccessException) { Problem = "沒有權限存通話記錄"; }
            }
            if (Changed != null) Changed();
        }
        void Invent() {
            DateTime now = DateTime.UtcNow;
            Action<double, bool, int, int, CallEnd, string> say = (hours, outgoing, slot, seconds, end, number) =>
                entries.Add(new CallEntry { At = now.AddHours(-hours), Outgoing = outgoing, Slot = slot, Seconds = seconds, End = end, Number = number, Hidden = number.Length == 0 });
            say(0.2, false, 1, 0, CallEnd.Missed, "0000000001"); say(0.3, false, 1, 0, CallEnd.Missed, "0000000001"); say(1.1, true, 2, 194, CallEnd.Answered, "0000000002");
            say(2.6, false, 2, 47, CallEnd.Answered, "0000000003"); say(3.0, true, 1, 0, CallEnd.NotReached, "0000000003"); say(26, false, 1, 0, CallEnd.Declined, "");
            say(27, false, 2, 3725, CallEnd.Answered, "0000000002"); say(75, true, 1, 12, CallEnd.Answered, "0000000004"); say(200, false, 1, 0, CallEnd.Missed, "0000000005");
        }
    }
}
