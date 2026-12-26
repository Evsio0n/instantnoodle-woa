// SPDX-License-Identifier: MIT
// Changed from WOA-Project/woadialer Dialer/UI/Pages/SettingsPage.xaml.cs (MIT, see licenses/woadialer.txt).
using System;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Threading;
using Dialer.Systems;

namespace Dialer.UI.Pages {
    public sealed class SettingsPage : Fluent.View {
        public SettingsPage() : base("UI/Pages/SettingsPage.xaml") {
            var background = Part<CheckBox>("Background");
            background.IsChecked = App.Current.BackgroundSystem.Enabled;
            background.Click += (s, e) => App.Current.BackgroundSystem.Enabled = background.IsChecked == true;
            var atSignIn = Part<CheckBox>("AtSignIn");
            atSignIn.IsChecked = App.Current.BackgroundSystem.AtSignIn;
            atSignIn.Click += (s, e) => { App.Current.BackgroundSystem.AtSignIn = atSignIn.IsChecked == true; if (atSignIn.IsChecked == true) background.IsChecked = App.Current.BackgroundSystem.Enabled = true; };
            App.Current.CallSystem.StateChanged += Show;
            Show(App.Current.CallSystem.State);
            App.Current.DeviceSystem.Changed += () => Part<TextBlock>("Sensor").Text = App.Current.DeviceSystem.SensorText;
            Loaded += (s, e) => App.Current.DeviceSystem.Look();
            // The options, one for each card, live in the
            // Op8WifiCalling service: asked every 2 s while this page shows.
            for (int i = 1; i <= 2; i++) {
                int slot = i;
                CheckBox on = Part<CheckBox>("WifiCalling" + i), first = Part<CheckBox>("WifiFirst" + i);
                on.IsEnabled = first.IsEnabled = false;
                // (switched on: Wi-Fi first, as before; a card with a network of its own can be set to that first)
                on.Click += (s, e) => Option(slot, on.IsChecked == true ? 2 : 0);
                first.Click += (s, e) => Option(slot, first.IsChecked == true ? 2 : 1);
            }
            look.Interval = TimeSpan.FromSeconds(2);
            look.Tick += (s, e) => Option(0, 0);
            Loaded += (s, e) => { Option(0, 0); look.Start(); };
            Unloaded += (s, e) => look.Stop();
        }
        readonly DispatcherTimer look = new DispatcherTimer();
        int asked; // (an answer to an older question does not move the switches back)
        /// slot 0: only asked
        async void Option(int slot, int mode) {
            int mine = ++asked;
            WifiCallingState now = await WifiCallingSystem.Ask(slot, mode);
            if (mine != asked) return;
            Fluent.SimCards cards = App.Current.CallSystem.State.Cards;
            Part<TextBlock>("WifiCallingNone").Visibility = now.Present ? Visibility.Collapsed : Visibility.Visible;
            Part<TextBlock>("WifiCallingNone").Text = "Wi-Fi 通話服務沒有回應。";
            for (int i = 1; i <= 2; i++) {
                bool there = now.Present && cards != null && cards.There(i), none = there && cards.NoWifiCalls(i);
                CheckBox on = Part<CheckBox>("WifiCalling" + i), first = Part<CheckBox>("WifiFirst" + i);
                Part<Border>("WifiCard" + i).Visibility = there ? Visibility.Visible : Visibility.Collapsed;
                if (!there) continue;
                on.IsEnabled = !none || now.Mode[i - 1] != 0;
                on.IsChecked = now.Mode[i - 1] != 0; first.IsChecked = now.Mode[i - 1] == 2; first.IsEnabled = true;
                Part<FrameworkElement>("WifiFirstRow" + i).Visibility = now.Mode[i - 1] != 0 ? Visibility.Visible : Visibility.Collapsed;
                Part<TextBlock>("WifiCallingState" + i).Text = none ? "這張卡的電信商設定沒有開放 Wi-Fi 通話" : now.Stage[i - 1] == 2 && cards.Up(i) ? "已開啟，目前用行動網路通話" : now.Text(i);
            }
        }
        void Show(PhoneState s) {
            Part<TextBlock>("Driver").Text = s.Error == 0 ? "已連接" : CallText.Error(s.Error);
            Part<TextBlock>("Ims").Text = s.Error == 0 ? CallText.Ims(s.Ims) : "—";
            for (int i = 1; i < 3; i++) Part<TextBlock>("Sim" + i).Text = s.Error != 0 || s.Cards == null || s.Cards.Data == 0 ? "—" : !s.Cards.There(i) ? "沒有卡" : s.Cards.Text(i) + (s.Cards.Data == i ? "（行動數據）" : "");
            Part<TextBlock>("Sound").Text = s.Error == 0 ? CallText.Sound(s.Sound) : "—";
            Part<TextBlock>("Sms").Text = s.Error == 0 ? "收 " + s.SmsIn + "　發 " + s.SmsOut + "　等 Windows 讀 " + s.SmsKept : "—";
        }
    }
}
