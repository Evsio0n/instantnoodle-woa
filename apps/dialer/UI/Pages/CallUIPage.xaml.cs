// SPDX-License-Identifier: MIT
// Changed from WOA-Project/woadialer Dialer/UI/Pages/CallUIPage.xaml.cs (MIT, see licenses/woadialer.txt).
using System;
using System.Linq;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Media;
using System.Windows.Media.Animation;
using System.Windows.Shapes;
using System.Windows.Threading;
using Dialer.Systems;
using Dialer.UI.Controls;

namespace Dialer.UI.Pages {
    public sealed class CallUIPage : Fluent.View {
        readonly TextBlock callerNameText, callTimerText, soundText, otherCalls, note, closeLabel, sensorText, keysText, fromText, numberText;
        readonly ToggleButton speakerOutputButton, KeypadToggleButton; readonly DialPad Keypad; readonly FrameworkElement info, picture, keypadPart; readonly ColumnDefinition padColumn;
        readonly byte[] waiting = new byte[64]; int waitingN; bool sendingKeys, following; uint takenBefore, refusedBefore, taken, refused;
         readonly Button closeCallButton, answerButton, swapButton, dropOtherButton; readonly StackPanel two; readonly StackPanel speaker, answer; readonly Ellipse pulse;
        readonly DispatcherTimer Timer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(1) };
        Call PresentedCall; bool pulsing, bothThere;

        public CallUIPage() : base("UI/Pages/CallUIPage.xaml") {
            callerNameText = Part<TextBlock>("callerNameText"); callTimerText = Part<TextBlock>("callTimerText"); soundText = Part<TextBlock>("soundText");
            otherCalls = Part<TextBlock>("otherCalls"); note = Part<TextBlock>("note"); closeLabel = Part<TextBlock>("closeLabel");
            speakerOutputButton = Part<ToggleButton>("speakerOutputButton"); closeCallButton = Part<Button>("closeCallButton"); answerButton = Part<Button>("answerButton");
            speaker = Part<StackPanel>("Speaker"); answer = Part<StackPanel>("Answer"); pulse = Part<Ellipse>("Pulse");
            fromText = Part<TextBlock>("fromText"); numberText = Part<TextBlock>("numberText");
            Timer.Tick += (s, e) => ShowTime();
            // With two calls only the one talked on is ended, and the other one is taken.
            closeCallButton.Click += (s, e) => { DropKeys(); if (App.Current.CallSystem.State.Ringing) App.Current.CallLog.Declining(); if (bothThere) Manage(2, closeCallButton); else Ask(PhoneRequest.End, null, closeCallButton); };
            two = Part<StackPanel>("Two"); swapButton = Part<Button>("swapButton"); dropOtherButton = Part<Button>("dropOtherButton");
            swapButton.Click += (s, e) => Manage(3, swapButton);
            dropOtherButton.Click += (s, e) => { App.Current.CallLog.Declining(); Manage(1, dropOtherButton); };
            answerButton.Click += (s, e) => Ask(PhoneRequest.Answer, null, answerButton);
            // (Checked and not Click: a screen reader's toggle makes no click)
            speakerOutputButton.Checked += (s, e) => { if (!following) Ask(PhoneRequest.Speaker, BitConverter.GetBytes(1u), speakerOutputButton); };
            speakerOutputButton.Unchecked += (s, e) => { if (!following) Ask(PhoneRequest.Speaker, BitConverter.GetBytes(0u), speakerOutputButton); };
            sensorText = Part<TextBlock>("sensorText"); keysText = Part<TextBlock>("keysText"); Keypad = Part<DialPad>("Keypad"); KeypadToggleButton = Part<ToggleButton>("KeypadToggleButton");
            info = Part<FrameworkElement>("Info"); picture = Part<FrameworkElement>("Picture"); keypadPart = Part<FrameworkElement>("KeypadPart"); padColumn = Part<ColumnDefinition>("PadColumn");
            Keypad.Plus = false;
            Keypad.DigitTapped += Key;
            KeypadToggleButton.Checked += (s, e) => Arrange(); KeypadToggleButton.Unchecked += (s, e) => Arrange();
            SizeChanged += (s, e) => Arrange();
            App.Current.DeviceSystem.Changed += ShowSensor;
            ShowSensor();
            App.Current.CallSystem.StateChanged += Show;
            Show(App.Current.CallSystem.State);
            if (Fluent.Demo.View == "keys") Loaded += async (s, e) => { await Task.Delay(1200); KeypadToggleButton.IsChecked = true; foreach (char k in "1234") Key(k); };
        }
        async void Ask(PhoneRequest what, byte[] input, ButtonBase button) {
            button.IsEnabled = false;
            int e = await App.Current.CallSystem.Ask(what, input);
            button.IsEnabled = true;
            note.Text = CallText.Error(e);
            if (e != 0) FollowSpeaker(App.Current.CallSystem.State.HandsFree); // as the driver has it
        }
        void Manage(uint how, ButtonBase button) { Ask(PhoneRequest.Manage, BitConverter.GetBytes(how), button); }
        void FollowSpeaker(bool on) { following = true; speakerOutputButton.IsChecked = on; following = false; }
        // (only when the screen will not go dark at the ear; how the sensor stands is on the settings page)
        void ShowSensor() { sensorText.Text = App.Current.DeviceSystem.Works ? "" : "距離感應器沒有作用，貼耳時螢幕不會關"; }

        /// A key for the other side. It may be part of a secret, so only how many went is shown; no key is kept.
        public void Key(char c) {
            if (!(c >= '0' && c <= '9' || c == '*' || c == '#') || waitingN == waiting.Length) return;
            waiting[waitingN++] = (byte)c;
            SendKeys();
        }
        public bool KeypadOpen { get { return KeypadToggleButton.IsChecked == true && keypadPart.IsVisible; } }
        void DropKeys() { Array.Clear(waiting, 0, waiting.Length); waitingN = 0; }
        async void SendKeys() {
            if (sendingKeys) return;
            sendingKeys = true;
            DateTime since = DateTime.UtcNow;
            while (waitingN > 0) {
                int n = Math.Min(4, waitingN); // (a few at a time: hanging up waits behind them)
                var some = new byte[n];
                Array.Copy(waiting, some, n);
                Array.Copy(waiting, n, waiting, 0, waitingN - n);
                Array.Clear(waiting, waitingN - n, n);
                waitingN -= n;
                int e;
                while (true) {
                    e = await App.Current.CallSystem.Ask(PhoneRequest.Keys, (byte[])some.Clone());
                    if (e != 170 || PresentedCall == null || DateTime.UtcNow - since > TimeSpan.FromSeconds(10)) break;
                    await Task.Delay(50);
                }
                Array.Clear(some, 0, n);
                since = DateTime.UtcNow;
                if (e != 0 && PresentedCall != null) { DropKeys(); note.Text = "按鍵沒有送出：" + CallText.Error(e); }
            }
            sendingKeys = false;
        }
        void ShowKeys(PhoneState s) {
            taken += (s.KeysTaken - takenBefore) & 15; refused += (s.KeysRefused - refusedBefore) & 15;
            takenBefore = s.KeysTaken; refusedBefore = s.KeysRefused;
            keysText.Text = taken + refused == 0 ? "" : "已送出 " + taken + " 個按鍵" + (refused == 0 ? "" : "，" + refused + " 個沒有送出");
        }
        /// The keys under the call's state, or beside it on a wide window.
        void Arrange() {
            bool open = KeypadOpen, wide = ActualWidth > ActualHeight * 1.2 && ActualWidth > 560;
            Keypad.Visibility = open ? Visibility.Visible : Visibility.Collapsed;
            padColumn.Width = open && wide ? new GridLength(1, GridUnitType.Star) : new GridLength(0);
            Grid.SetColumn(Keypad, wide ? 1 : 0); Grid.SetRowSpan(Keypad, wide ? 2 : 1);
            Keypad.VerticalAlignment = wide ? VerticalAlignment.Center : VerticalAlignment.Bottom;
            Keypad.Height = 4 * Math.Max(48, Math.Min(72, (ActualHeight - (wide ? 40 : 360)) / 4));
            picture.Visibility = open && !wide ? Visibility.Collapsed : Visibility.Visible;
            info.VerticalAlignment = open && !wide ? VerticalAlignment.Top : VerticalAlignment.Center;
        }
        void Show(PhoneState s) {
            if (s.Error != 0) { if (PresentedCall != null) note.Text = CallText.Error(s.Error); return; }
            Call c = s.ActiveCall;
            if (c == null) {
                if (PresentedCall != null) { callTimerText.Text = "通話已結束"; soundText.Text = otherCalls.Text = note.Text = ""; }
                PresentedCall = null; Timer.Stop(); Pulse(false);
                DropKeys(); keysText.Text = ""; KeypadToggleButton.IsChecked = false; keypadPart.Visibility = Visibility.Collapsed; Arrange();
                bothThere = false; two.Visibility = Visibility.Collapsed;
                closeCallButton.IsEnabled = false; speaker.Visibility = answer.Visibility = Visibility.Collapsed;
                return;
            }
            if (PresentedCall == null) { takenBefore = s.KeysTaken; refusedBefore = s.KeysRefused; taken = refused = 0; note.Text = ""; closeCallButton.IsEnabled = answerButton.IsEnabled = true; }
            PresentedCall = c;
            fromText.Text = (c.Outgoing ? "撥出" : "來電") + (c.Slot != 0 && s.Cards != null && s.Cards.Two ? "　" + Fluent.SimCards.Name(c.Slot) : "");
            callerNameText.Text = CallText.Who(c.Number, c.Hidden);
            numberText.Text = ContactSystem.NameOf(c.Number) == null ? "" : CallText.Number(c.Number);
            numberText.Visibility = numberText.Text.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
            bool ringing = s.Ringing;
            answer.Visibility = ringing ? Visibility.Visible : Visibility.Collapsed;
            speaker.Visibility = ringing ? Visibility.Collapsed : Visibility.Visible;
            Call other = s.OtherCall;
            bothThere = !ringing && other != null && s.Calls.Exists(x => x.State == CallState.ActiveTalking);
            two.Visibility = bothThere ? Visibility.Visible : Visibility.Collapsed;
            if (bothThere) {
                bool waits = other.State == CallState.Waiting;
                swapButton.Content = waits ? "保留並接聽插撥" : "切換通話";
                dropOtherButton.Content = waits ? "拒接插撥" : "掛斷保留的";
            }
            closeLabel.Text = ringing ? "拒接" : bothThere ? "掛斷這通" : "掛斷";
            AutomationProperties.SetName(closeCallButton, closeLabel.Text);
            keypadPart.Visibility = c.State == CallState.ActiveTalking ? Visibility.Visible : Visibility.Collapsed;
            if (speakerOutputButton.IsEnabled) FollowSpeaker(s.HandsFree); // (not while a change is on its way)
            ShowKeys(s);
            soundText.Text = (s.Sound & 1) != 0 && (s.Sound >> 8 & 0xff) != 2 ? "通話聲音：" + CallText.Sound(s.Sound) : ""; // (said until it stands)
            otherCalls.Text = s.Calls.Count < 2 ? "" : string.Join("\n", s.Calls.Select(x => CallText.Who(x.Number, x.Hidden) + "　" + CallText.State(x))) + (bothThere ? "" : "\n掛斷會結束全部通話");
            Pulse(ringing);
            Timer.Start();
            ShowTime();
        }
        void ShowTime() {
            if (PresentedCall == null) return;
            string t = CallText.State(PresentedCall);
            if (PresentedCall.State == CallState.Incoming) t = "正在響鈴";
            if (PresentedCall.State == CallState.ActiveTalking && PresentedCall.TalkingSince.HasValue) {
                TimeSpan d = DateTime.UtcNow - PresentedCall.TalkingSince.Value;
                t = d.TotalHours >= 1 ? d.ToString(@"h\:mm\:ss") : d.ToString(@"mm\:ss");
            }
            callTimerText.Text = t;
        }
        void Pulse(bool on) {
            if (on == pulsing) return;
            pulsing = on;
            var scale = (ScaleTransform)pulse.RenderTransform;
            if (!on) { pulse.BeginAnimation(OpacityProperty, null); scale.BeginAnimation(ScaleTransform.ScaleXProperty, null); scale.BeginAnimation(ScaleTransform.ScaleYProperty, null); return; }
            var time = new Duration(TimeSpan.FromSeconds(1.4));
            var grow = new DoubleAnimation(1, 1.6, time) { RepeatBehavior = RepeatBehavior.Forever };
            pulse.BeginAnimation(OpacityProperty, new DoubleAnimation(0.4, 0, time) { RepeatBehavior = RepeatBehavior.Forever });
            scale.BeginAnimation(ScaleTransform.ScaleXProperty, grow); scale.BeginAnimation(ScaleTransform.ScaleYProperty, grow);
        }
    }
}
