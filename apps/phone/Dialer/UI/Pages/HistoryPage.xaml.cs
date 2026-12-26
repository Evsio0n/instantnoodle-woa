// SPDX-License-Identifier: MIT
// The list of calls. The handset beside a row calls at once, by the card chosen on the dial page; the row itself puts the number
// there. Calls of one number after another are one row with their count. Held down (or a right click): copy, delete.
using System;
using System.Collections.Generic;
using System.Linq;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Threading;
using Dialer.Systems;

namespace Dialer.UI.Pages {
    public sealed class CallRow {
        public List<CallEntry> Entries = new List<CallEntry>();
        CallEntry E { get { return Entries[0]; } }
        public bool Outgoing { get { return E.Outgoing; } }
        public bool Missed { get { return E.End == CallEnd.Missed; } }
        public bool CanCall { get { return E.Number.Length > 0; } }
        public string Number { get { return E.Number; } }
        public string Who { get { return CallText.Who(E.Number, E.Hidden) + (Entries.Count > 1 ? "（" + Entries.Count + "）" : ""); } }
        public string When { get { return CallText.When(E.At); } }
        public string About { get {
            string how = E.End == CallEnd.Missed ? "未接來電" : E.End == CallEnd.Declined ? "已拒接" : E.End == CallEnd.NotReached ? "撥出，沒有接通" : (E.Outgoing ? "撥出　" : "來電　") + CallText.Length(E.Seconds);
            return (E.Slot != 0 ? Fluent.SimCards.Name(E.Slot) + "　" : "") + how;
        } }
        public string Spoken { get { return Who + "，" + About + "，" + When; } }
        public string SpokenCall { get { return "撥打 " + Who; } }
        public bool Same(CallEntry x) { return x.Number == E.Number && x.Hidden == E.Hidden && x.Outgoing == E.Outgoing && (x.End == CallEnd.Missed) == Missed && x.At.ToLocalTime().Date == E.At.ToLocalTime().Date; }
    }

    public sealed class HistoryPage : Fluent.View {
        readonly ItemsControl list; readonly RadioButton onlyMissed; readonly Button clear; readonly StackPanel empty; readonly TextBlock emptyText;
        readonly CallLog log = App.Current.CallLog;
        CallRow held;

        public HistoryPage() : base("UI/Pages/HistoryPage.xaml") {
            list = Part<ItemsControl>("Calls"); onlyMissed = Part<RadioButton>("OnlyMissed"); clear = Part<Button>("Clear");
            empty = Part<StackPanel>("Empty"); emptyText = Part<TextBlock>("EmptyText");
            onlyMissed.Checked += (s, e) => Show(); onlyMissed.Unchecked += (s, e) => Show();
            clear.Click += async (s, e) => { if (await App.Current.Window.Ask("清除通話記錄", "全部 " + log.Entries.Count + " 筆都會刪除，不能復原。", "清除", "取消", true)) log.Clear(); };
            list.AddHandler(Button.ClickEvent, new RoutedEventHandler((s, e) => {
                var b = e.OriginalSource as Button; var row = b == null ? null : b.DataContext as CallRow;
                if (row == null || !row.CanCall) return;
                App.Current.Window.Navigate(UISystem.DIAL_PAGE);
                var dial = (DialPage)App.Current.UISystem.Page(UISystem.DIAL_PAGE);
                dial.SetNumber(row.Number);
                if ((string)b.Tag == "call") dial.CallNow();
            }));
            var menu = new ContextMenu();
            var copy = new MenuItem { Header = "複製號碼", Tag = "\uE8C8" };
            copy.Click += (s, e) => { try { Clipboard.SetText(held.Number); } catch (System.Runtime.InteropServices.COMException) { } }; // (another program holds the clipboard)
            var drop = new MenuItem { Header = "刪除", Tag = "\uE74D" };
            drop.Click += (s, e) => log.Remove(held.Entries);
            menu.Items.Add(copy); menu.Items.Add(drop);
            list.ContextMenu = menu;
            list.ContextMenuOpening += (s, e) => {
                var at = e.OriginalSource as FrameworkElement;
                held = at == null ? null : at.DataContext as CallRow;
                if (held == null) e.Handled = true; else copy.IsEnabled = held.CanCall;
            };
            log.Changed += Show;
            ContactSystem.Read += Show;
            // ("today" goes on while the page stays open)
            var minute = new DispatcherTimer { Interval = TimeSpan.FromMinutes(1) };
            minute.Tick += (s, e) => Show();
            Loaded += (s, e) => { ContactSystem.Refresh(); Show(); minute.Start(); };
            Unloaded += (s, e) => minute.Stop();
            Show();
        }
        void Show() {
            var rows = new List<CallRow>();
            foreach (CallEntry e in log.Entries) {
                if (onlyMissed.IsChecked == true && e.End != CallEnd.Missed) continue;
                if (rows.Count == 0 || !rows[rows.Count - 1].Same(e)) rows.Add(new CallRow());
                rows[rows.Count - 1].Entries.Add(e);
            }
            list.ItemsSource = rows;
            clear.Visibility = log.Entries.Count > 0 ? Visibility.Visible : Visibility.Hidden;
            empty.Visibility = rows.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
            emptyText.Text = log.Problem ?? (onlyMissed.IsChecked == true ? "沒有未接來電" : "還沒有通話記錄");
        }
    }
}
