// SPDX-License-Identifier: MIT
// Changed from WOA-Project/woadialer Dialer/UI/Pages/MainPage.xaml.cs and Dialer/MainWindow.xaml.cs (MIT, see licenses/woadialer.txt).
using System;
using System.ComponentModel;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Interop;
using System.Windows.Media.Imaging;
using Dialer.Systems;
using Dialer.UI.Pages;
using Fluent;

namespace Dialer {
    public sealed class MainWindow : FluentWindow {
        readonly ContentControl ContentFrame; readonly UniformGrid nav; readonly Border bar; readonly FrameworkElement main;
        string shown; bool hadCall, wasRinging, quit;

        public MainWindow() {
            Title = Demo.On ? "電話（示範，資料都是假的）" : "電話";
            main = Xaml.Load("UI/Pages/MainPage.xaml");
            Body = main;
            ContentFrame = (ContentControl)main.FindName("ContentFrame"); nav = (UniformGrid)main.FindName("nv_PagePresenter"); bar = (Border)main.FindName("Bar");
            SizeChanged += (s, e) => { // the pages' names at the bottom, or at the left of a wide window
                bool wide = e.NewSize.Width > e.NewSize.Height * 1.2 && e.NewSize.Width > 560;
                DockPanel.SetDock(bar, wide ? Dock.Left : Dock.Bottom);
                nav.Rows = wide ? 0 : 1; nav.Columns = wide ? 1 : 0; nav.VerticalAlignment = wide ? VerticalAlignment.Top : VerticalAlignment.Stretch;
                bar.BorderThickness = wide ? new Thickness(0, 0, 1, 0) : new Thickness(0, 1, 0, 0);
            };
            foreach (string name in new[] { UISystem.DIAL_PAGE, UISystem.HISTORY_PAGE, UISystem.CONTACTS_PAGE, UISystem.SETTINGS_PAGE }) {
                string page = name;
                ((RadioButton)main.FindName(name)).Checked += (s, e) => Navigate(page);
            }
            Navigate(Demo.View == "settings" ? UISystem.SETTINGS_PAGE : Demo.View == "contacts" ? UISystem.CONTACTS_PAGE : Demo.View == "history" ? UISystem.HISTORY_PAGE : UISystem.DIAL_PAGE);
            App.Current.CallSystem.StateChanged += Follow;
            App.Current.SessionEnding += (s, e) => quit = true; // (signing out must not be held up)
        }

        public void Navigate(string page) {
            if (page == shown) return;
            shown = page;
            bar.Visibility = page == UISystem.CALL_UI_PAGE ? Visibility.Collapsed : Visibility.Visible;
            var item = main.FindName(page) as RadioButton;
            if (item != null) item.IsChecked = true;
            ContentFrame.Content = App.Current.UISystem.Page(page);
            Motion.Enter((UIElement)ContentFrame.Content);
        }
        async void Follow(PhoneState s) {
            if (s.Error != 0) return;
            bool call = s.Calls.Count > 0, ringing = s.Ringing || s.OtherCall != null && s.OtherCall.State == CallState.Waiting;
            if (call) Navigate(UISystem.CALL_UI_PAGE);
            if (ringing && !wasRinging) BringUp(true);
            if (!ringing) Topmost = false;
            wasRinging = ringing;
            if (hadCall && !call) {
                hadCall = false;
                await Task.Delay(1500); // "the call has ended" stays readable
                if (App.Current.CallSystem.State.Calls.Count == 0) Navigate(UISystem.DIAL_PAGE);
            }
            hadCall = App.Current.CallSystem.State.Calls.Count > 0;
        }
        /// Makes the window's handle without showing it (-Tray).
        public void Prepare() { new WindowInteropHelper(this).EnsureHandle(); }
        public void BringUp(bool ringing) {
            if (!IsVisible) Show();
            if (WindowState == WindowState.Minimized) SystemCommands.RestoreWindow(this);
            Topmost = ringing; // Windows does not let a program in the background take the front; above the others it may be
            Activate();
            if (ringing) Flash();
        }
        protected override void OnClosing(CancelEventArgs e) {
            if (App.Current.BackgroundSystem.Enabled && !quit) { e.Cancel = true; Topmost = false; Hide(); }
            base.OnClosing(e);
        }
        protected override void OnPreviewTextInput(TextCompositionEventArgs e) {
            if (Asking) { base.OnPreviewTextInput(e); return; }
            if (shown == UISystem.DIAL_PAGE && ((DialPage)App.Current.UISystem.Page(shown)).Key(e.Text)) e.Handled = true;
            if (shown == UISystem.CALL_UI_PAGE && e.Text.Length == 1) {
                var page = (CallUIPage)App.Current.UISystem.Page(shown);
                if (page.KeypadOpen) { App.Current.ToneSystem.Play(e.Text[0]); page.Key(e.Text[0]); e.Handled = true; }
            }
            base.OnPreviewTextInput(e);
        }
        protected override void OnPreviewKeyDown(KeyEventArgs e) {
            if (!Asking && shown == UISystem.DIAL_PAGE && e.Key == Key.Back) { ((DialPage)App.Current.UISystem.Page(shown)).EraseLast(false); e.Handled = true; }
            base.OnPreviewKeyDown(e);
        }
    }
}
