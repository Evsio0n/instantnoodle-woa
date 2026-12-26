// SPDX-License-Identifier: MIT
// -Demo: a phone that is not there. Same bytes as the driver's; no request leaves this program.
using System;

namespace Dialer.Systems {
    public sealed class DemoPhone : IPhoneDevice {
        readonly object gate = new object();
        uint serial = 1, dial, keys, line; byte state, direction, second; bool speaker; DateTime since = DateTime.UtcNow;
        public DemoPhone(string view) {
            if (view == "incoming") Call(2, 2);
            if (view == "dialing") Call(5, 1);
            if (view == "call" || view == "ear" || view == "keys") Call(2, 2);
            if (view == "waiting") { Call(3, 2); second = 7; }
            answerSoon = view == "call" || view == "ear" || view == "keys";
        }
        readonly bool answerSoon;
        void Call(byte s, byte d) { state = s; direction = d; since = DateTime.UtcNow; serial++; }
        public int State(byte[] o) {
            lock (gate) {
                double t = (DateTime.UtcNow - since).TotalSeconds;
                if (answerSoon && state == 2 && t > 0.6) Call(3, 2);
                if (direction == 1 && state == 1 && t > 1.5) Call(5, 1);
                if (direction == 1 && state == 5 && t > 4 && dial == 1) Call(3, 1);
                Array.Clear(o, 0, o.Length);
                Put(o, 0, serial); Put(o, 4, state == 0 ? 0u : second == 0 ? 1u : 2u);
                if (second != 0) { o[16] = 2; o[17] = second; o[19] = 2; }
                if (state != 0) { o[8] = 1; o[9] = state; o[11] = direction; }
                Put(o, 40, 2); Put(o, 44, dial);
                Put(o, 72, line); Put(o, 76, 2); // two cards: the first by Wi-Fi only, the second on 5G
                new byte[] { 5, 3, 0, 2, 5, 1, 12, 2 }.CopyTo(o, 80);
                o[13] = o[21] = 1;
                new byte[] { 1, 2, 2, 1 }.CopyTo(o, 220); // (the second card's operator has no calls over Wi-Fi)
                bool sound = state == 3 || state == 5;
                Put(o, 52, sound ? 1u | 2u << 8 | (speaker ? 2u : 1u) << 16 | (keys & 15) << 24 : 0u); Put(o, 56, speaker ? 1u : 0u);
                return 0;
            }
        }
        public int Parties(byte[] o) {
            lock (gate) {
                Array.Clear(o, 0, o.Length);
                for (int i = 0; i < (state == 0 ? 0 : second == 0 ? 1 : 2); i++) {
                    o[88 * i] = (byte)(i + 1); o[88 * i + 1] = 1; o[88 * i + 3] = 10;
                    System.Text.Encoding.ASCII.GetBytes(i == 0 ? "0000000001" : "0000000003").CopyTo(o, 88 * i + 4);
                }
                return 0;
            }
        }
        public int Ask(PhoneRequest what, byte[] input) {
            lock (gate) {
                if (what == PhoneRequest.Dial) { dial = 1; Call(1, 1); }
                if (what == PhoneRequest.Answer && state == 2) Call(3, 2);
                if (what == PhoneRequest.End) { state = second = 0; speaker = false; serial++; }
                if (what == PhoneRequest.Manage) { second = (byte)(input[0] == 3 ? 6 : 0); serial++; }
                if (what == PhoneRequest.Speaker) { speaker = BitConverter.ToUInt32(input, 0) == 1; serial++; }
                if (what == PhoneRequest.Line) { line = BitConverter.ToUInt32(input, 0); serial++; }
                if (what == PhoneRequest.Keys) { keys += (uint)input.Length; serial++; }
                return 0;
            }
        }
        uint ussdSerial, ussdStep;
        public int Ussd(byte[] what) { lock (gate) { ussdSerial++; ussdStep = what[0] == 1 ? 3u : what[0] == 2 ? 2u : 0u; return 0; } }
        public int UssdState(byte[] o) {
            lock (gate) {
                string s = ussdStep == 3 ? "示範的電信商選單\n1. 查詢餘額\n2. 查詢數據用量\n3. 客戶服務" : ussdStep == 2 ? "示範的回覆：沒有任何東西送給電信商。" : "";
                Array.Clear(o, 0, o.Length);
                Put(o, 0, ussdSerial); Put(o, 4, ussdStep); Put(o, 16, (uint)s.Length);
                System.Text.Encoding.Unicode.GetBytes(s).CopyTo(o, 20);
                return 0;
            }
        }
        static void Put(byte[] o, int at, uint v) { BitConverter.GetBytes(v).CopyTo(o, at); }
    }
}
