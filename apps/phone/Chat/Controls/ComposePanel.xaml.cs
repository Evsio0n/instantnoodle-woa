// SPDX-License-Identifier: MIT
// Changed from WOA-Project/Chat Pages/ConversationPage.xaml.cs and Pages/ComposePage.xaml.cs (MIT, see licenses/Chat.txt).
using System;
using System.Collections.Generic;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Threading;
using Chat.Common;
using Fluent;

namespace Chat.Controls {
    public sealed class ComposePanel : Fluent.View {
        readonly TextBox ComposeTextBox; readonly Button SendButton; readonly TextBlock note; bool sending;
        readonly SimPicker sim; SimCards cards; int chosen, last;
        readonly DispatcherTimer look = new DispatcherTimer { Interval = TimeSpan.FromSeconds(3) };
        /// The numbers to send to, or null after saying why not.
        public Func<List<string>> Recipients;
        public event Action<string> Sent; // the first number
        public ComposePanel() : base("Controls/ComposePanel.xaml") {
            ComposeTextBox = Part<TextBox>("ComposeTextBox"); SendButton = Part<Button>("SendButton"); note = Part<TextBlock>("Note");
            ComposeTextBox.TextChanged += (s, e) => Count();
            ComposeTextBox.PreviewKeyDown += async (s, e) => {
                if (e.Key == Key.Enter && Keyboard.Modifiers == ModifierKeys.Control) { e.Handled = true; await Send(); }
            };
            SendButton.Click += async (s, e) => await Send();
            Count();
            // Until the user takes one: the card the conversation's last message came by; without one, the one calls go out by.
            sim = new SimPicker(Part<ContentControl>("SimPlace"), "SendSim" + GetHashCode(), slot => { chosen = slot; ShowCard(); });
            look.Tick += (s, e) => ShowCard();
            Loaded += (s, e) => { ShowCard(); look.Start(); };
            Unloaded += (s, e) => look.Stop();
        }
        int Slot { get { return cards == null || !cards.Two ? 0 : chosen != 0 ? chosen : last != 0 ? last : 0; } }
        void ShowCard() {
            cards = App.Current.Store.Cards();
            sim.Show(cards, Slot != 0 ? Slot : cards == null ? 0 : cards.Now);
            Part<StackPanel>("SimRow").Visibility = cards != null && cards.Two ? Visibility.Visible : Visibility.Collapsed;
        }
        /// The card the conversation's last message came by, 0 when it is not known.
        public void Conversation(int slot) { last = slot; ShowCard(); }
        public void Clear() { ComposeTextBox.Clear(); Say(null, false); chosen = last = 0; }
        public void Fill(string text) { ComposeTextBox.Text = text; }
        public void Say(string text, bool bad) {
            note.Text = text ?? "";
            note.Visibility = string.IsNullOrEmpty(text) ? Visibility.Collapsed : Visibility.Visible;
            note.SetResourceReference(TextBlock.ForegroundProperty, bad ? "CriticalText" : "TextSecondary");
        }
        void Count() {
            SendButton.IsEnabled = !sending && !string.IsNullOrWhiteSpace(ComposeTextBox.Text);
            if (sending) return;
            int left, n = SmsUtils.Segments(ComposeTextBox.Text, out left);
            Say(n > 1 ? "會分成 " + n + " 則簡訊傳送" : n == 1 && left <= 10 ? "這一則還可以輸入 " + left + " 字" : null, false);
        }
        async Task Send() {
            if (sending || string.IsNullOrWhiteSpace(ComposeTextBox.Text)) return;
            List<string> to = Recipients();
            if (to == null) return;
            ShowCard();
            int card = Slot;
            string body = ComposeTextBox.Text; var bad = new List<string>(); int sent = 0;
            sending = true; ComposeTextBox.IsEnabled = false; SendButton.IsEnabled = false;
            Say("正在傳送…", false);
            foreach (string number in to) {
                SendResult r = null; string failed = null;
                try { r = await App.Current.Store.Send(number, body, card); } catch (Exception e) { failed = "0x" + e.HResult.ToString("X8"); }
                if (r != null && r.Sent) sent++;
                if (r == null) bad.Add("沒有送出（" + failed + "）"); else if (r.Error != "") bad.Add((r.Sent ? "已送出，但" : "") + r.Error);
            }
            sending = false; ComposeTextBox.IsEnabled = true;
            // The text stays when nobody got it; sent to some only, it goes, so that they do not get it twice.
            if (sent > 0) ComposeTextBox.Clear();
            Count();
            if (bad.Count > 0) Say((to.Count > 1 ? "共 " + to.Count + " 位，送出 " + sent + " 位。" : "") + string.Join("；", bad), true);
            ComposeTextBox.Focus();
            if (Sent != null) Sent(to[0]);
        }
    }
}
