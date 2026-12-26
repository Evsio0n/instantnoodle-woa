// SPDX-License-Identifier: MIT
// Changed from WOA-Project/woadialer Dialer/UI/Pages/ContactsPage.xaml.cs (MIT, see licenses/woadialer.txt).
// A tap puts the number on the dial page; it does not call by itself.
using System;
using System.Collections.Generic;
using System.Windows;
using System.Windows.Controls;
using Dialer.Systems;

namespace Dialer.UI.Pages {
    public sealed class ContactsPage : Fluent.View {
        readonly ListBox list; readonly StackPanel empty; readonly TextBlock emptyText;
        public ContactsPage() : base("UI/Pages/ContactsPage.xaml") {
            list = Part<ListBox>("ContactsItemsControl"); empty = Part<StackPanel>("Empty"); emptyText = Part<TextBlock>("EmptyText");
            list.SelectionChanged += (s, e) => {
                var c = list.SelectedItem as ContactEntry;
                if (c == null) return;
                list.SelectedItem = null;
                App.Current.Window.Navigate(UISystem.DIAL_PAGE);
                ((DialPage)App.Current.UISystem.Page(UISystem.DIAL_PAGE)).SetNumber(c.Number);
            };
            Loaded += async (s, e) => {
                List<ContactEntry> all = null; int error = 0;
                try { all = await ContactSystem.Load(); } catch (Exception x) { error = x.HResult; }
                list.ItemsSource = all;
                empty.Visibility = all == null || all.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
                emptyText.Text = error != 0 ? "讀不到 Windows 聯絡人（0x" + error.ToString("X8") + "）" : "Windows 聯絡人裡沒有電話號碼";
            };
        }
    }
}
