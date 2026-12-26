// SPDX-License-Identifier: MIT
// Changed from WOA-Project/woadialer Dialer/UI/Controls/DialPad.xaml.cs (MIT, see licenses/woadialer.txt).
using System;
using System.Windows.Controls;
using System.Windows.Threading;

namespace Dialer.UI.Controls {
    public sealed class DialPad : Fluent.View {
        public event Action<char> DigitTapped; // '+': 0 was held down, after its '0'
        public DialPad() : base("UI/Controls/DialPad.xaml") {
            foreach (object o in ((Panel)Content).Children) {
                var b = (DigitButton)o;
                b.Click += (s, e) => { App.Current.ToneSystem.Play(b.Digit[0]); if (DigitTapped != null) DigitTapped(b.Digit[0]); };
            }
            var zero = Part<DigitButton>("NumPad_0");
            var held = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(550) };
            held.Tick += (s, e) => { held.Stop(); if (zero.IsPressed && DigitTapped != null) DigitTapped('+'); };
            zero.PreviewMouseLeftButtonDown += (s, e) => held.Start();
            zero.PreviewMouseLeftButtonUp += (s, e) => held.Stop();
        }
        /// In a call there is no "+".
        public bool Plus { set { Part<DigitButton>("NumPad_0").Chars = value ? "+" : " "; } }
    }
}
