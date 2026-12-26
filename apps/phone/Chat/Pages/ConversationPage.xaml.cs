// SPDX-License-Identifier: MIT
// Changed from WOA-Project/Chat Pages/ConversationPage.xaml.cs and Controls/ChatMessageViewControl.xaml.cs (MIT, see licenses/Chat.txt).
// The upstream menu's "Forward" and "See details" did nothing and are not here.
using System;
using System.Collections.Generic;
using System.Linq;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using Chat.Common;
using Chat.Controls;
using Chat.ViewModels;

namespace Chat.Pages {
    public sealed class ConversationPage : Fluent.View {
        readonly ConversationViewModel ViewModel = new ConversationViewModel(App.Current.Store);
        readonly TextBlock title; readonly ScrollViewer scroll; readonly Button earlier, back; readonly ItemsControl list;
        readonly ComposePanel compose = new ComposePanel();
        public ChatMenuItemViewModel Conversation { get; private set; }
        public event Action BackRequested;

        public ConversationPage() : base("Pages/ConversationPage.xaml") {
            title = Part<TextBlock>("ConvoTitle"); scroll = Part<ScrollViewer>("Scroll"); earlier = Part<Button>("Earlier"); back = Part<Button>("Back"); list = Part<ItemsControl>("MessageListView");
            Part<ContentControl>("ComposeHost").Content = compose;
            list.ItemsSource = ViewModel.ChatMessages;
            compose.Recipients = Recipients;
            compose.Sent += async n => { await Refresh(); scroll.ScrollToEnd(); };
            back.Click += (s, e) => { if (BackRequested != null) BackRequested(); };
            earlier.Click += async (s, e) => { double old = scroll.ExtentHeight; ViewModel.Earlier(); await Refresh(); scroll.UpdateLayout(); scroll.ScrollToVerticalOffset(scroll.ExtentHeight - old); };
            Part<Button>("DeleteConvoButton").Click += async (s, e) => await DeleteConversation();
            list.PreviewMouseRightButtonUp += Menu;
            scroll.SizeChanged += (s, e) => { if (atEnd) scroll.ScrollToEnd(); };
            scroll.ScrollChanged += (s, e) => { if (e.ExtentHeightChange == 0 && e.ViewportHeightChange == 0) atEnd = scroll.VerticalOffset >= scroll.ScrollableHeight - 8; };
        }
        bool atEnd = true;
        public bool CanGoBack { set { back.Visibility = value ? Visibility.Visible : Visibility.Collapsed; } }

        public async Task Open(ChatMenuItemViewModel c) {
            if (Conversation != c) { compose.Clear(); ViewModel.Open(); }
            Conversation = c;
            atEnd = true;
            await Refresh();
            scroll.UpdateLayout(); scroll.ScrollToEnd();
        }
        public void Close() { Conversation = null; ViewModel.Open(); compose.Clear(); }
        /// Reads the conversation again; what is seen in the front window counts as read.
        public async Task Refresh() {
            ChatMenuItemViewModel c = Conversation;
            if (c == null) return;
            title.Text = c.DisplayName;
            bool changed = await ViewModel.Refresh(c.Id);
            if (Conversation != c) return;
            compose.Conversation(ViewModel.LastSlot);
            earlier.Visibility = ViewModel.More ? Visibility.Visible : Visibility.Collapsed;
            if (changed && atEnd) { scroll.UpdateLayout(); scroll.ScrollToEnd(); }
            if (c.Unread && App.Current.Shell.IsActive) await App.Current.Store.MarkRead(c.Id);
        }
        List<string> Recipients() {
            // (several people: a text message to each)
            List<string> to = Conversation == null ? new List<string>() : Conversation.Participants.Select(ContactUtils.Clean).Where(x => x != "").ToList();
            if (to.Count > 0) return to;
            compose.Say("這個對話沒有號碼可以回覆", true);
            return null;
        }
        void Menu(object sender, MouseButtonEventArgs e) {
            var from = e.OriginalSource as FrameworkElement;
            var m = from == null ? null : from.DataContext as ChatMessageViewModel;
            if (m == null) return;
            var copy = new MenuItem { Header = "複製", Tag = "\uE8C8" }; var delete = new MenuItem { Header = "刪除", Tag = "\uE74D" };
            copy.Click += (s, a) => {
                try { Clipboard.SetText(m.MessageBody); } catch (COMException x) { compose.Say("無法複製（0x" + x.HResult.ToString("X8") + "）", true); }
            };
            delete.Click += async (s, a) => {
                if (!await App.Current.Shell.Ask("刪除這則訊息？", "訊息會從 Windows 的訊息庫刪除，無法復原。", "刪除", "取消", true)) return;
                await Try(() => App.Current.Store.DeleteMessage(m.Id), "刪除");
                await Refresh();
            };
            new ContextMenu { PlacementTarget = from, Items = { copy, delete } }.IsOpen = true;
            e.Handled = true;
        }
        async Task DeleteConversation() {
            ChatMenuItemViewModel c = Conversation;
            if (c == null || !await App.Current.Shell.Ask("刪除整個對話？", "這個對話的所有訊息都會從 Windows 的訊息庫刪除，無法復原。", "刪除", "取消", true)) return;
            if (await Try(() => App.Current.Store.DeleteConversation(c.Id), "刪除")) App.Current.Shell.ConversationGone();
        }
        async Task<bool> Try(Func<Task> what, string name) {
            try { await what(); return true; } catch (Exception e) { compose.Say("沒有" + name + "（0x" + e.HResult.ToString("X8") + "）", true); return false; }
        }
    }
}
