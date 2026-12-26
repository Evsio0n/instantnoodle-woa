// SPDX-License-Identifier: MIT
// Changed from WOA-Project/Chat Pages/ComposePage.xaml.cs (MIT, see licenses/Chat.txt).
using System;
using System.Collections.Generic;
using System.Linq;
using System.Windows.Controls;
using Chat.Common;
using Chat.Controls;

namespace Chat.Pages {
    public sealed class ComposePage : Fluent.View {
        readonly TextBox ContactPickerBox; readonly ListBox suggestions; readonly ComposePanel compose = new ComposePanel();
        public event Action BackRequested;
        public event Action<string> Sent;
        public ComposePage() : base("Pages/ComposePage.xaml") {
            ContactPickerBox = Part<TextBox>("ContactPickerBox"); suggestions = Part<ListBox>("Suggestions");
            Part<ContentControl>("ComposeHost").Content = compose;
            Part<Button>("Back").Click += (s, e) => { if (BackRequested != null) BackRequested(); };
            compose.Recipients = Recipients;
            compose.Sent += n => { if (Sent != null) Sent(n); };
            ContactPickerBox.TextChanged += async (s, e) => {
                string typed = Last(ContactPickerBox.Text);
                List<ContactEntry> all = await ContactUtils.Contacts();
                if (typed != Last(ContactPickerBox.Text)) return;
                suggestions.ItemsSource = typed == "" ? null : all.Where(c => c.Name.IndexOf(typed, StringComparison.CurrentCultureIgnoreCase) >= 0 || c.Number.Contains(typed)).Take(20).ToList();
            };
            suggestions.SelectionChanged += (s, e) => {
                var c = suggestions.SelectedItem as ContactEntry;
                if (c == null) return;
                string t = ContactPickerBox.Text;
                ContactPickerBox.Text = t.Substring(0, t.LastIndexOf(';') + 1) + c.Number;
                ContactPickerBox.CaretIndex = ContactPickerBox.Text.Length;
                suggestions.ItemsSource = null;
            };
        }
        static string Last(string t) { return t.Substring(t.LastIndexOf(';') + 1).Trim(); }
        public void Open() {
            ContactPickerBox.Clear(); compose.Clear(); ContactPickerBox.Focus();
            if (Fluent.Demo.On) { ContactPickerBox.Text = "0000000004"; compose.Fill("示範：還沒送出的訊息。"); }
        }
        List<string> Recipients() {
            var to = new List<string>();
            foreach (string part in ContactPickerBox.Text.Split(new[] { ';', '；' }, StringSplitOptions.RemoveEmptyEntries)) {
                string n = ContactUtils.Clean(part);
                if (n != "" && !to.Contains(n)) to.Add(n);
            }
            if (to.Count > 0) return to;
            compose.Say("請先輸入收件人", true);
            return null;
        }
    }
}
