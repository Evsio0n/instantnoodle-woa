// SPDX-License-Identifier: MIT
// Changed from WOA-Project/Chat Shell.xaml.cs (MIT, see licenses/Chat.txt).
using System;
using System.ComponentModel;
using System.Linq;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Data;
using System.Windows.Input;
using System.Windows.Threading;
using Chat.Common;
using Chat.Pages;
using Chat.ViewModels;
using Fluent;

namespace Chat {
    public sealed class Shell : FluentWindow {
        readonly ShellViewModel ViewModel = new ShellViewModel(App.Current.Store);
        readonly FrameworkElement main; readonly ListBox list; readonly TextBox search; readonly TextBlock empty, info; readonly Border infoBar, pagePane; readonly Grid listPane;
        readonly ColumnDefinition listColumn, pageColumn; readonly ContentControl MainFrame; readonly StackPanel nothing;
        ConversationPage conversationPage; ComposePage composePage; bool narrow, refreshing, once, ending;
        readonly DispatcherTimer look = new DispatcherTimer { Interval = TimeSpan.FromSeconds(5) };

        T Part<T>(string name) { return (T)main.FindName(name); }
        public Shell(bool tray) {
            ViewModel.TellUnread = tray;
            App.Current.SessionEnding += (s, e) => ending = true; // (signing out must not be held up)
            Title = Demo.On ? "訊息（示範，資料都是假的）" : "訊息";
            main = Xaml.Load("Shell.xaml");
            Body = main;
            list = Part<ListBox>("Conversations"); search = Part<TextBox>("Search"); empty = Part<TextBlock>("ListEmpty"); info = Part<TextBlock>("InfoText"); infoBar = Part<Border>("InfoBar");
            pagePane = Part<Border>("PagePane"); listPane = Part<Grid>("ListPane"); listColumn = Part<ColumnDefinition>("ListColumn"); pageColumn = Part<ColumnDefinition>("PageColumn");
            MainFrame = Part<ContentControl>("MainFrame"); nothing = Part<StackPanel>("Nothing");
            ICollectionView view = CollectionViewSource.GetDefaultView(ViewModel.ChatConversations);
            view.Filter = o => { var c = (ChatMenuItemViewModel)o; string t = search.Text.Trim(); return t == "" || Has(c.DisplayName, t) || Has(c.DisplayDescription, t); };
            list.ItemsSource = view;
            search.TextChanged += (s, e) => { view.Refresh(); Empty(); };
            list.SelectionChanged += async (s, e) => { var c = list.SelectedItem as ChatMenuItemViewModel; if (c != null) await Open(c); };
            Part<Button>("NewConvoButton").Click += (s, e) => Compose();
            Part<Button>("AboutButton").Click += async (s, e) => await Ask("關於", "訊息由 Windows 的簡訊服務收發，並存在 Windows 自己的訊息庫；這個程式不另外保存。\n\n改自 WOA-Project/Chat（MIT 授權，Copyright (c) 2018-2019 LumiaWOA）。", null, "關閉", false);
            SizeChanged += (s, e) => Arrange();
            ViewModel.NewMessage += Tell;
            App.Current.Store.Changed += () => Dispatcher.BeginInvoke(new Action(async () => await Refresh()));
            Activated += async (s, e) => await Refresh();
            look.Tick += async (s, e) => { look.Interval = TimeSpan.FromSeconds(IsVisible ? 5 : 20); await Refresh(); }; // (in case the store's event does not come)
            look.Start();
            Closed += (s, e) => look.Stop();
            Loaded += async (s, e) => { Arrange(); await Refresh(); if (Demo.On) await DemoView(); };
        }
        static bool Has(string s, string part) { return s != null && s.IndexOf(part, StringComparison.CurrentCultureIgnoreCase) >= 0; }

        public async Task Refresh() {
            if (refreshing) { once = true; return; }
            refreshing = true;
            string problem = null;
            try {
                do {
                    once = false;
                    await ViewModel.Refresh();
                    if (conversationPage != null && MainFrame.Content == conversationPage) await conversationPage.Refresh();
                } while (once);
            } catch (Exception e) { problem = "讀不到 Windows 的訊息庫（0x" + e.HResult.ToString("X8") + "）"; }
            finally { refreshing = false; }
            Empty();
            if (problem != null && ViewModel.ChatConversations.Count == 0) empty.Text = problem;
            problem = problem ?? App.Current.Store.DeviceProblem();
            info.Text = problem ?? "";
            infoBar.Visibility = problem == null ? Visibility.Collapsed : Visibility.Visible;
        }
        void Empty() {
            empty.Text = ViewModel.ChatConversations.Count == 0 ? "還沒有訊息" : "沒有符合的對話";
            empty.Visibility = list.Items.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        }
        async Task Open(ChatMenuItemViewModel c) {
            if (conversationPage == null) { conversationPage = new ConversationPage(); conversationPage.BackRequested += Back; }
            Present(conversationPage);
            try { await conversationPage.Open(c); } catch (Exception e) { info.Text = "讀不到這個對話（0x" + e.HResult.ToString("X8") + "）"; infoBar.Visibility = Visibility.Visible; }
        }
        void Compose() {
            if (composePage == null) {
                composePage = new ComposePage();
                composePage.BackRequested += Back;
                composePage.Sent += async number => {
                    await ViewModel.Refresh();
                    ChatMenuItemViewModel c = ViewModel.ChatConversations.FirstOrDefault(x => x.Participants.Count == 1 && ContactUtils.ArePhoneNumbersMostLikelyTheSame(ContactUtils.Clean(x.Participants[0]), number));
                    if (c != null) { search.Clear(); list.SelectedItem = c; }
                };
            }
            list.SelectedItem = null;
            Present(composePage);
            composePage.Open();
        }
        void Present(UIElement page) {
            bool other = MainFrame.Content != page;
            MainFrame.Content = page;
            Arrange();
            if (other) Motion.Enter(page);
        }
        void Back() {
            list.SelectedItem = null;
            if (conversationPage != null) conversationPage.Close();
            MainFrame.Content = null;
            Arrange();
        }
        public async void ConversationGone() { Back(); await Refresh(); }
        /// Narrow (the phone upright): the list or the page. Wide: both.
        void Arrange() {
            narrow = ActualWidth < 720;
            bool page = MainFrame.Content != null;
            listPane.Visibility = narrow && page ? Visibility.Collapsed : Visibility.Visible;
            pagePane.Visibility = narrow && !page ? Visibility.Collapsed : Visibility.Visible;
            listColumn.Width = !narrow ? new GridLength(360) : page ? new GridLength(0) : new GridLength(1, GridUnitType.Star);
            pageColumn.Width = narrow && !page ? new GridLength(0) : new GridLength(1, GridUnitType.Star);
            nothing.Visibility = page ? Visibility.Collapsed : Visibility.Visible;
            if (conversationPage != null) conversationPage.CanGoBack = narrow;
        }
        /// A message came and this window is not in front: a notification, and the conversation when it is clicked.
        void Tell(ConversationInfo c, string name, int slot) {
            if (IsActive) return;
            if (IsVisible) Flash();
            App.Current.Background.Tell(name + (slot != 0 ? "　" + SimCards.Name(slot) : ""), c.LastBody, () => {
                search.Clear();
                list.SelectedItem = ViewModel.ChatConversations.FirstOrDefault(x => x.Id == c.Id);
            });
        }
        public void Prepare() { new System.Windows.Interop.WindowInteropHelper(this).EnsureHandle(); Dispatcher.BeginInvoke(new Action(async () => await Refresh())); }
        protected override void OnClosing(CancelEventArgs e) {
            if (App.Current.Background.Enabled && !ending) { e.Cancel = true; Hide(); }
            base.OnClosing(e);
        }
        public void BringUp() { if (!IsVisible) Show(); if (WindowState == WindowState.Minimized) SystemCommands.RestoreWindow(this); Activate(); }
        protected override void OnPreviewKeyDown(KeyEventArgs e) {
            if ((e.Key == Key.BrowserBack || e.SystemKey == Key.Left && Keyboard.Modifiers == ModifierKeys.Alt) && MainFrame.Content != null) { Back(); e.Handled = true; }
            base.OnPreviewKeyDown(e);
        }
        public void DemoTurn(int n) { list.SelectedIndex = n % list.Items.Count; }
        async Task DemoView() {
            if (Demo.View == "thread" || Demo.View == "dialog") list.SelectedItem = ViewModel.ChatConversations.First(c => c.DisplayName == "示範甲");
            if (Demo.View == "compose") Compose();
            if (Demo.View == "dialog") await Ask("刪除整個對話？", "這個對話的所有訊息都會從 Windows 的訊息庫刪除，無法復原。", "刪除", "取消", true);
        }
    }
}
