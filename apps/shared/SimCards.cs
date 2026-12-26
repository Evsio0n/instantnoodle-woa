// SPDX-License-Identifier: MIT
// The two card slots as the modem driver tells them (struct mdm_phone in drivers/modem/op8mdm/src/core/mdm.h, from byte 72 on), and the control that chooses one.
using System;
using System.Windows.Controls;

namespace Fluent {
    public sealed class SimCards {
        public int Line, Data; // the slot calls and messages go out by, 0 = as Data; the slot Windows uses
        readonly byte[] state = new byte[2], reg = new byte[2], radio = new byte[2], ims = new byte[2], sub = new byte[2], wifi = new byte[2];
        public static SimCards Read(byte[] b) {
            var s = new SimCards { Line = (int)BitConverter.ToUInt32(b, 72), Data = (int)BitConverter.ToUInt32(b, 76) };
            for (int i = 0; i < 2; i++) { s.state[i] = b[80 + 4 * i]; s.reg[i] = b[81 + 4 * i]; s.radio[i] = b[82 + 4 * i]; s.ims[i] = b[83 + 4 * i]; }
            for (int i = 0; i < 2 && b.Length >= 224; i++) { s.sub[i] = b[220 + 2 * i]; s.wifi[i] = b[221 + 2 * i]; }
            return s;
        }
        public bool There(int slot) { return state[slot - 1] >= 4; } // MBIM's slot states: 1 to 3 have no card
        public bool Two { get { return There(1) && There(2); } }
        public int Now { get { return Line != 0 ? Line : Data; } }
        public static string Name(int slot) { return "SIM " + slot; }
        public string Text(int slot) {
            int i = slot - 1;
            string net = radio[i] == 12 ? "5G" : radio[i] == 8 ? "LTE" : radio[i] == 5 ? "3G" : radio[i] == 4 ? "2G" : "有網路";
            string s = reg[i] == 1 ? net : ims[i] == 2 ? "Wi-Fi 通話" : reg[i] == 2 ? "找網路中" : reg[i] == 3 ? "網路拒絕" : "沒有服務";
            return s + (ims[i] == 2 ? "，可以通話" : "");
        }
        public bool Up(int slot) { return ims[slot - 1] == 2; }
        /// The operator's settings of this card have no calls over Wi-Fi.
        public bool NoWifiCalls(int slot) { return wifi[slot - 1] == 1; }
        public string Looks { get { return Line + "/" + Data + "/" + string.Join(",", state) + "/" + string.Join(",", reg) + "/" + string.Join(",", radio) + "/" + string.Join(",", ims); } }
    }

    /// The choice of a card, always in sight: SIM 1 | SIM 2, the one in use filled. Seen only with two cards in.
    /// (Names only: not whether it is Wi-Fi or 5G.)
    public sealed class SimPicker {
        readonly StackPanel host; readonly RadioButton[] one = new RadioButton[2]; bool following;
        public SimPicker(ContentControl place, string group, Action<int> choose) {
            host = new StackPanel { Orientation = Orientation.Horizontal };
            var frame = new Border { CornerRadius = new System.Windows.CornerRadius(8), Padding = new System.Windows.Thickness(3), BorderThickness = new System.Windows.Thickness(1), Child = host };
            frame.SetResourceReference(Border.BackgroundProperty, "ControlFill"); frame.SetResourceReference(Border.BorderBrushProperty, "ControlStroke");
            for (int i = 0; i < 2; i++) {
                int slot = i + 1;
                var b = one[i] = new RadioButton { Content = SimCards.Name(slot), GroupName = group };
                b.SetResourceReference(System.Windows.FrameworkElement.StyleProperty, "SimSegment");
                b.Checked += (s, e) => { if (!following) choose(slot); };
                host.Children.Add(b);
            }
            place.Content = frame;
            this.place = place;
            place.Visibility = System.Windows.Visibility.Collapsed;
        }
        readonly ContentControl place;
        public void Show(SimCards cards, int now) {
            place.Visibility = cards != null && cards.Two ? System.Windows.Visibility.Visible : System.Windows.Visibility.Collapsed;
            following = true;
            for (int i = 0; i < 2; i++) one[i].IsChecked = now == i + 1;
            following = false;
        }
    }
}
