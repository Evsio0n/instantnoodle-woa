// SPDX-License-Identifier: MIT
// Which card a message came or went by: Windows' store has no place for it. A line for each message, its time (UTC), i or o
// and the slot, in this user's own folder; no number and no text.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;

namespace Chat.Common {
    static class MessageCards {
        const string Form = "yyyyMMddHHmmss"; const int Most = 4000;
        static readonly string file = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "OP8Messages", "cards.txt");
        static readonly object gate = new object();
        static Dictionary<string, int> known; // the slot; -1: both cards had one in that second

        static void Load() {
            if (known != null) return;
            known = new Dictionary<string, int>();
            try {
                if (!File.Exists(file)) return;
                foreach (string l in File.ReadAllLines(file)) { string[] p = l.Split(' '); int s; if (p.Length == 2 && int.TryParse(p[1], out s)) known[p[0]] = s; }
            } catch (IOException) { } // (then the messages show no card)
        }
        static void Add(IEnumerable<KeyValuePair<string, int>> some) {
            lock (gate) {
                Load();
                bool news = false;
                foreach (KeyValuePair<string, int> x in some) {
                    int was;
                    if (known.TryGetValue(x.Key, out was) && (was == x.Value || was == -1)) continue;
                    known[x.Key] = was == 0 ? x.Value : -1;
                    news = true;
                }
                if (!news) return;
                if (known.Count > Most) foreach (string k in known.Keys.OrderBy(k => k.Substring(1)).Take(known.Count - Most).ToList()) known.Remove(k);
                try { Directory.CreateDirectory(Path.GetDirectoryName(file)); File.WriteAllLines(file, known.Select(x => x.Key + " " + x.Value)); }
                catch (IOException) { } catch (UnauthorizedAccessException) { } // (known until this program ends)
            }
        }
        public static void Arrived() { Add(PhoneService.Arrivals().Select(x => new KeyValuePair<string, int>("i" + x.Key.ToString(Form), x.Value)).ToList()); }
        public static void Sent(DateTimeOffset at, int slot) { if (slot != 0) Add(new[] { new KeyValuePair<string, int>("o" + at.UtcDateTime.ToString(Form), slot) }); }
        /// The slot, 0 when it is not known.
        public static int Of(bool incoming, DateTimeOffset at) {
            lock (gate) {
                Load();
                int s;
                return known.TryGetValue((incoming ? "i" : "o") + at.UtcDateTime.ToString(Form), out s) && s > 0 ? s : 0;
            }
        }
    }
}
