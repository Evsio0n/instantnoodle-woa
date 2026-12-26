// SPDX-License-Identifier: MIT
// A call that comes in rings, with one of Windows' own ring sounds and at Windows' own volume. Silent while another call is talked on (its sound has the speaker), and in the demos.
using System;
using System.IO;
using System.Media;

namespace Dialer.Systems {
    public sealed class RingSystem {
        readonly SoundPlayer player;
        bool on;
        public RingSystem() {
            string file = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows), @"Media\Ring05.wav");
            if (!Fluent.Demo.On && File.Exists(file)) player = new SoundPlayer(file);
        }
        public void Follow(PhoneState s) {
            bool ring = s.Error == 0 && s.Ringing && !s.Calls.Exists(c => c.State == CallState.ActiveTalking || c.State == CallState.OnHold);
            if (ring == on || player == null) return;
            on = ring;
            try { if (ring) player.PlayLooping(); else player.Stop(); } catch (InvalidOperationException) { } // no sound device: the window still shows the call
        }
    }
}
