// SPDX-License-Identifier: MIT
// Changed from WOA-Project/woadialer Dialer/UI/Pages/DialPage.xaml.cs (MIT, see licenses/woadialer.txt).
// A dialled number goes to the driver and to the user's list of calls (CallLog.cs); a code (USSD) is written nowhere.
using System;
using System.Text;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Shapes;
using System.Windows.Threading;
using Dialer.Systems;
using Dialer.UI.Controls;

namespace Dialer.UI.Pages {
    public sealed class DialPage : Fluent.View {
        readonly StringBuilder Number = new StringBuilder(64, 64);
        readonly TextBlock numberToDialBox, note, status, contact; readonly Ellipse dot; readonly FrameworkElement statusLine; readonly Button callButton, back;
        readonly Grid side; readonly DialPad pad; readonly RowDefinition padRow; readonly ColumnDefinition padColumn;
        readonly Fluent.SimPicker sim;
        string said; bool sending; uint dialBefore; DateTime? askedAt;

        public DialPage() : base("UI/Pages/DialPage.xaml") {
            numberToDialBox = Part<TextBlock>("numberToDialBox"); note = Part<TextBlock>("Note"); contact = Part<TextBlock>("ContactName"); statusLine = Part<FrameworkElement>("StatusLine"); status = Part<TextBlock>("StatusText");
            dot = Part<Ellipse>("StatusDot"); callButton = Part<Button>("callButton"); side = Part<Grid>("Side"); pad = Part<DialPad>("Pad");
            padRow = Part<RowDefinition>("PadRow"); padColumn = Part<ColumnDefinition>("PadColumn");
            pad.DigitTapped += c => { if (c == '+' && Number.Length > 0) Number.Length--; Type(c); }; // (0 held down: + in its place)
            back = Part<Button>("deleteLastNumberButton");
            var held = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(600) };
            bool all = false;
            held.Tick += (s, e) => { held.Stop(); if (back.IsPressed) { all = true; EraseLast(true); } };
            back.PreviewMouseLeftButtonDown += (s, e) => { all = false; held.Start(); };
            back.Click += (s, e) => { held.Stop(); if (!all) EraseLast(false); all = false; };
            callButton.Click += (s, e) => CallNow();
            sim = new Fluent.SimPicker(Part<ContentControl>("SimPlace"), "DialSim", UseCard);
            ContactSystem.Read += UpdateCurrentNumber;
            ContactSystem.Refresh();
            App.Current.CallLog.Changed += UpdateCurrentNumber;
            SizeChanged += (s, e) => Arrange(e.NewSize);
            App.Current.CallSystem.StateChanged += Show;
            Show(App.Current.CallSystem.State);
            if (Fluent.Demo.On && Fluent.Demo.View == "keypad") SetNumber("0000000001"); else UpdateCurrentNumber();
            if (Fluent.Demo.On && Fluent.Demo.View == "ussd") Loaded += async (s, e) => { SetNumber("*100#"); await Call(); };
        }
        /// The green button. With no number typed it brings the last one back, as telephones do; the next press calls it.
        public async void CallNow() {
            if (!callButton.IsEnabled) return;
            if (Number.Length == 0) SetNumber(App.Current.CallLog.LastDialled); else await Call();
        }
        async void UseCard(int slot) {
            int e = await App.Current.CallSystem.Ask(PhoneRequest.Line, BitConverter.GetBytes((uint)slot));
            if (e != 0) { said = "沒有換卡：" + CallText.Error(e); Show(App.Current.CallSystem.State); }
        }
        public void SetNumber(string number) {
            Wipe();
            foreach (char c in number) if (IsKey(c)) Type(c);
            UpdateCurrentNumber();
        }
        /// Typed on a keyboard while this page is shown; true: it was a key of a telephone.
        public bool Key(string text) {
            if (text.Length != 1 || !IsKey(text[0])) return false;
            App.Current.ToneSystem.Play(text[0]);
            Type(text[0]);
            return true;
        }
        void Type(char c) {
            said = null;
            if (Number.Length < 60) Number.Append(c); else said = "最多 60 個字";
            UpdateCurrentNumber();
        }
        public void EraseLast(bool all) {
            if (all) Wipe(); else if (Number.Length > 0) { Number[Number.Length - 1] = '0'; Number.Length--; }
            UpdateCurrentNumber();
        }
        void Wipe() { for (int i = 0; i < Number.Length; i++) Number[i] = '0'; Number.Length = 0; }
        static bool IsKey(char c) { return c >= '0' && c <= '9' || c == '+' || c == '*' || c == '#'; }

        void UpdateCurrentNumber() {
            string typed = Number.ToString();
            numberToDialBox.Text = typed.Length == 0 ? "" : CallText.Number(typed);
            contact.Text = ContactSystem.NameOf(typed) ?? "";
            contact.Visibility = contact.Text.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
            PhoneState s = App.Current.CallSystem.State;
            callButton.IsEnabled = !sending && s.Calls.Count == 0 && (Number.Length > 0 || App.Current.CallLog.LastDialled.Length > 0); // (what may be dialled is the driver's to say)
            back.Visibility = Number.Length > 0 ? Visibility.Visible : Visibility.Hidden;
            note.Text = said ?? "";
            note.Visibility = note.Text.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
        }
        async Task Call() {
            if (Number.Length > 1 && Number[Number.Length - 1] == '#') { await Code(); return; }
            if (Number.Length > 20) { said = "電話號碼最多 20 位"; UpdateCurrentNumber(); return; }
            var digits = new byte[Number.Length];
            for (int i = 0; i < digits.Length; i++) digits[i] = (byte)Number[i];
            dialBefore = App.Current.CallSystem.State.Dial;
            App.Current.CallLog.Dialling(Number.ToString());
            Wipe();
            sending = true; said = "正在送出…";
            UpdateCurrentNumber();
            int e = await App.Current.CallSystem.Ask(PhoneRequest.Dial, digits);
            sending = false;
            said = e == 0 ? "正在撥出…" : "沒有撥出：" + CallText.Error(e);
            askedAt = e == 0 ? DateTime.UtcNow : (DateTime?)null;
            UpdateCurrentNumber();
            if (e == 0) await SameResult(askedAt.Value);
        }
        /// Ends with #: a code to the network (USSD), and its answer in a dialog; a question can be answered there.
        async Task Code() {
            if (Number.ToString() == "*#06#") { said = "*#06# 是手機內部的代碼，不會送給電信商"; UpdateCurrentNumber(); return; }
            UssdSystem ussd = App.Current.UssdSystem;
            var code = new byte[Number.Length];
            for (int i = 0; i < code.Length; i++) code[i] = (byte)Number[i];
            Wipe();
            sending = true; said = "代碼已送出，等電信商回應…";
            UpdateCurrentNumber();
            UssdState s = await ussd.Start(code);
            while (s.Error == 0 && (s.Step == UssdStep.Asked || s.Step == UssdStep.Told)) {
                string text = s.Text.Length > 0 ? s.Text : "（有回應，但內容的格式讀不出來）", reply = null;
                said = "";
                UpdateCurrentNumber();
                if (s.Step == UssdStep.Told) { await App.Current.Window.Ask("電信商的回覆", text, null, "關閉", false); break; }
                if (!await App.Current.Window.Ask("電信商的回覆", text, "送出", "結束", false, "輸入回覆，例如 1", t => { reply = t.Trim(); return UssdSystem.CanReply(reply); })) break;
                said = "回覆已送出，等電信商回應…";
                UpdateCurrentNumber();
                s = await ussd.Reply(reply);
            }
            string why = CallText.Ussd(s);
            await ussd.End();
            sending = false; said = why;
            UpdateCurrentNumber();
        }
        /// The driver counts changes only, so the same answer twice does not show: said as it stands after its longest wait.
        async Task SameResult(DateTime mine) {
            await Task.Delay(12000);
            if (askedAt != mine) return;
            askedAt = null;
            PhoneState s = App.Current.CallSystem.State;
            said = s.Error != 0 ? CallText.Error(s.Error) : s.Dial > 1 ? CallText.Dial(s) : "沒有看到通話開始";
            UpdateCurrentNumber();
        }
        void Show(PhoneState s) {
            if (askedAt.HasValue && s.Error == 0) {
                if (s.Calls.Count > 0) { askedAt = null; said = null; }
                else if (s.Dial != dialBefore && s.Dial != 0) {
                    said = s.Dial == 1 ? "正在撥出…" : CallText.Dial(s);
                    if (s.Dial != 1) { askedAt = null; if (s.Dial == 2 || s.Dial == 5) App.Current.CallLog.Refused(s.Cards == null ? 0 : s.Cards.Now); }
                }
            }
            // Only when calls cannot be made: why. (How each card is connected stands on the settings page.)
            bool two = s.Error == 0 && s.Cards != null && s.Cards.Two; int now = two ? s.Cards.Now : 0;
            sim.Show(s.Cards, now);
            bool up = s.Error == 0 && (now != 0 ? s.Cards.Up(now) : s.Ims == 2);
            status.Text = s.Error != 0 ? CallText.Error(s.Error) : (now != 0 ? Fluent.SimCards.Name(now) + " " : "") + "還沒連上電話服務，暫時不能通話";
            statusLine.Visibility = up ? Visibility.Collapsed : Visibility.Visible;
            dot.SetResourceReference(Shape.FillProperty, s.Error != 0 ? "CriticalText" : "CautionText");
            UpdateCurrentNumber();
        }
        /// Wide: number and call button on the left, the keys on the right.
        void Arrange(Size size) {
            bool wide = size.Width > size.Height * 1.2 && size.Width > 560;
            padRow.Height = wide ? new GridLength(0) : GridLength.Auto;
            padColumn.Width = wide ? new GridLength(1, GridUnitType.Star) : new GridLength(0);
            Grid.SetColumn(pad, wide ? 1 : 0); Grid.SetRow(pad, wide ? 0 : 1); Grid.SetRowSpan(pad, wide ? 3 : 1);
            double key = Math.Max(48, Math.Min(76, (size.Height - (wide ? 24 : 288)) / 4));
            pad.Height = key * 4;
            pad.VerticalAlignment = VerticalAlignment.Center;
        }
    }
}
