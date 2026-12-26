// SPDX-License-Identifier: MIT
// The two tones of each key, made at the start and played by Windows from memory.
using System;
using System.Collections.Generic;
using System.IO;
using System.Media;

namespace Dialer.Systems {
    public sealed class ToneSystem {
        const string Keys = "123456789*0#";
        static readonly int[] rows = { 697, 770, 852, 941 }, columns = { 1209, 1336, 1477 };
        readonly Dictionary<char, SoundPlayer> players = new Dictionary<char, SoundPlayer>();
        public ToneSystem() { for (int i = 0; i < 12; i++) { var p = new SoundPlayer(Wave(rows[i / 3], columns[i % 3])); p.Load(); players[Keys[i]] = p; } }
        public void Play(char key) {
            SoundPlayer p;
            if (!players.TryGetValue(key == '+' ? '0' : key, out p)) return;
            try { p.Play(); } catch (InvalidOperationException) { } // no sound device: the key still counts
        }
        static MemoryStream Wave(int low, int high) {
            const int rate = 48000, n = rate * 120 / 1000, edge = rate * 5 / 1000;
            var m = new MemoryStream(); var w = new BinaryWriter(m);
            w.Write("RIFF".ToCharArray()); w.Write(36 + 2 * n); w.Write("WAVEfmt ".ToCharArray()); w.Write(16);
            w.Write((short)1); w.Write((short)1); w.Write(rate); w.Write(2 * rate); w.Write((short)2); w.Write((short)16);
            w.Write("data".ToCharArray()); w.Write(2 * n);
            for (int i = 0; i < n; i++) {
                double t = 2 * Math.PI * i / rate, loud = 2600 * Math.Min(1.0, Math.Min(i, n - i) / (double)edge); // (8 % of full for each tone; soft edges, no click)
                w.Write((short)(loud * (Math.Sin(low * t) + Math.Sin(high * t))));
            }
            w.Flush(); m.Position = 0;
            return m;
        }
    }
}
