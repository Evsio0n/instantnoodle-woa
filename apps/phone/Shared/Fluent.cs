// SPDX-License-Identifier: MIT
// What both apps share: XAML from the program's resources, the Windows 11 colours, the Mica window, a dialog, the touch
// keyboard's place, one instance per app, and the picture of a demo window.
using System;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Interop;
using System.Windows.Markup;
using System.Windows.Media;
using System.Windows.Media.Animation;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using Microsoft.Win32;

[assembly: System.Runtime.Versioning.TargetFramework(".NETFramework,Version=v4.8")]

namespace Fluent {
    public static class Xaml {
        public static FrameworkElement Load(string name) {
            using (Stream s = Assembly.GetExecutingAssembly().GetManifestResourceStream(name)) {
                if (s == null) throw new FileNotFoundException(name);
                return (FrameworkElement)XamlReader.Load(s);
            }
        }
        public static ResourceDictionary Dictionary(string name) {
            using (Stream s = Assembly.GetExecutingAssembly().GetManifestResourceStream(name)) return (ResourceDictionary)XamlReader.Load(s);
        }
    }

    /// A page or control whose looks are in a .xaml resource and whose code finds its parts by name.
    public class View : UserControl {
        readonly FrameworkElement root;
        public View(string xaml) { root = Xaml.Load(xaml); Content = root; Focusable = false; }
        protected T Part<T>(string name) where T : class {
            T t = root.FindName(name) as T;
            if (t == null) throw new InvalidOperationException("no part " + name);
            return t;
        }
    }

    public static class Theme {
        public static bool? Forced; // the demo's -Theme
        public static bool Dark { get; private set; }
        public static event Action Changed;
        const string Personalize = @"Software\Microsoft\Windows\CurrentVersion\Themes\Personalize", AccentKey = @"Software\Microsoft\Windows\CurrentVersion\Explorer\Accent";

        public static void Start(Application app) {
            app.Resources.MergedDictionaries.Add(new ResourceDictionary());
            Apply(app);
            app.Resources.MergedDictionaries.Add(Xaml.Dictionary("Shared/Fluent.xaml"));
            SystemEvents.UserPreferenceChanged += (s, e) => {
                if (e.Category == UserPreferenceCategory.General || e.Category == UserPreferenceCategory.Color) app.Dispatcher.BeginInvoke(new Action(() => Apply(app)));
            };
        }
        static object Read(string key, string name) { using (RegistryKey k = Registry.CurrentUser.OpenSubKey(key)) return k == null ? null : k.GetValue(name); }
        static void Apply(Application app) {
            object light = Read(Personalize, "AppsUseLightTheme");
            Dark = Forced.HasValue ? Forced.Value : light is int && (int)light == 0;
            // AccentPalette: light 3, 2, 1, the accent, dark 1, 2, 3; four bytes each (R G B x). Buttons use dark 1 on light, light 2 on dark.
            byte[] p = Read(AccentKey, "AccentPalette") as byte[];
            Color accent = Dark ? Color.FromRgb(0x4C, 0xC2, 0xFF) : Color.FromRgb(0x00, 0x5F, 0xB8);
            int at = Dark ? 4 : 16;
            if (p != null && p.Length >= 28) accent = Color.FromRgb(p[at], p[at + 1], p[at + 2]);
            var d = new ResourceDictionary();
            d["AccentFill"] = Brush(accent);
            d["TextOnAccent"] = Brush(Dark ? Colors.Black : Colors.White);
            Put(d, "TextPrimary", "#E4000000", "#FFFFFFFF"); Put(d, "TextSecondary", "#9E000000", "#C5FFFFFF");
            Put(d, "TextTertiary", "#72000000", "#87FFFFFF"); Put(d, "TextDisabled", "#5C000000", "#5DFFFFFF");
            Put(d, "ControlFill", "#B3FFFFFF", "#0FFFFFFF"); Put(d, "ControlStroke", "#1A000000", "#18FFFFFF"); Put(d, "InputActive", "#FFFFFFFF", "#B31E1E1E");
            Put(d, "CardFill", "#B3FFFFFF", "#0DFFFFFF"); Put(d, "CardStroke", "#0F000000", "#19000000"); Put(d, "LayerFill", "#80FFFFFF", "#4C3A3A3A");
            Put(d, "SubtleHover", "#0C000000", "#0FFFFFFF"); Put(d, "SubtlePressed", "#14000000", "#1AFFFFFF"); Put(d, "Divider", "#0F000000", "#15FFFFFF");
            Put(d, "FlyoutFill", "#FFFCFCFC", "#FF2C2C2C"); Put(d, "SolidBase", "#FFF3F3F3", "#FF202020");
            Put(d, "CallFill", "#FF148A42", "#FF23A455"); Put(d, "CriticalFill", "#FFC42B1C", "#FFC42B1C");
            Put(d, "CriticalText", "#FFC42B1C", "#FFFF99A4"); Put(d, "SuccessText", "#FF0F7B0F", "#FF6CCB5F"); Put(d, "CautionText", "#FF9D5D00", "#FFFCE100");
            Put(d, "CautionBack", "#FFFFF4CE", "#FF433519");
            app.Resources.MergedDictionaries[0] = d;
            if (Changed != null) Changed();
        }
        static SolidColorBrush Brush(Color c) { var b = new SolidColorBrush(c); b.Freeze(); return b; }
        static void Put(ResourceDictionary d, string name, string light, string dark) { d[name] = Brush((Color)ColorConverter.ConvertFromString(Dark ? dark : light)); }
    }

    public class FluentWindow : Window {
        [StructLayout(LayoutKind.Sequential)] struct Margins { public int Left, Right, Top, Bottom; }
        [StructLayout(LayoutKind.Sequential)] struct FlashInfo { public uint Size; public IntPtr Window; public uint Flags, Count, Timeout; }
        [DllImport("dwmapi.dll")] static extern int DwmExtendFrameIntoClientArea(IntPtr h, ref Margins m);
        [DllImport("dwmapi.dll")] static extern int DwmSetWindowAttribute(IntPtr h, int what, ref int value, int size);
        [DllImport("user32.dll")] static extern bool FlashWindowEx(ref FlashInfo f);
        [DllImport("user32.dll")] static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);

        readonly Grid layers = new Grid();
        readonly ContentControl body = new ContentControl { Focusable = false };
        protected IntPtr Handle { get; private set; }

        public FluentWindow() {
            layers.Children.Add(body);
            Content = layers;
            UseLayoutRounding = true;
            SnapsToDevicePixels = true;
            Language = XmlLanguage.GetLanguage("zh-TW");
            TextOptions.SetTextFormattingMode(this, TextFormattingMode.Ideal);
            // (WPF moves the whole window when a list is dragged past its end)
            ManipulationBoundaryFeedback += (s, e) => e.Handled = true;
            Rect work = SystemParameters.WorkArea;
            if (Demo.Size.HasValue) { Width = Demo.Size.Value.Width; Height = Demo.Size.Value.Height; Left = Top = 0; }
            else {
                Width = Math.Min(980, work.Width); Height = Math.Min(860, work.Height);
                WindowStartupLocation = WindowStartupLocation.CenterScreen;
                if (Math.Min(work.Width, work.Height) < 700) WindowState = WindowState.Maximized; // a phone's screen
            }
            Theme.Changed += Dress;
        }
        public UIElement Body { get { return (UIElement)body.Content; } set { body.Content = value; } }

        protected override void OnSourceInitialized(EventArgs e) {
            base.OnSourceInitialized(e);
            Handle = new WindowInteropHelper(this).Handle;
            if (Demo.Size.HasValue) HwndSource.FromHwnd(Handle).AddHook(Demo.LargerThanTheScreen);
            Dress();
            KeyboardPlace.Watch(Handle, bottom => {
                double covered = 0;
                if (bottom.HasValue && WindowState != WindowState.Minimized) {
                    Matrix scale = PresentationSource.FromVisual(this).CompositionTarget.TransformFromDevice;
                    covered = Math.Max(0, (layers.PointToScreen(new Point(0, layers.ActualHeight)).Y - bottom.Value) * scale.M22);
                }
                foreach (FrameworkElement layer in layers.Children) layer.Margin = new Thickness(0, 0, 0, covered);
            });
        }
        protected override void OnClosed(EventArgs e) {
            Theme.Changed -= Dress;
            base.OnClosed(e);
        }
        /// Mica when Windows takes it, a plain Windows 11 colour when it does not.
        void Dress() {
            if (Handle == IntPtr.Zero) return;
            int dark = Theme.Dark ? 1 : 0, mica = 2;
            DwmSetWindowAttribute(Handle, 20, ref dark, 4);
            var all = new Margins { Left = -1, Right = -1, Top = -1, Bottom = -1 };
            bool ok = !SystemParameters.HighContrast && DwmSetWindowAttribute(Handle, 38, ref mica, 4) == 0 && DwmExtendFrameIntoClientArea(Handle, ref all) == 0;
            HwndSource.FromHwnd(Handle).CompositionTarget.BackgroundColor = ok ? Colors.Transparent : ((SolidColorBrush)Application.Current.Resources["SolidBase"]).Color;
            if (ok) Background = Brushes.Transparent; else SetResourceReference(BackgroundProperty, "SolidBase");
        }
        public void Flash() {
            var f = new FlashInfo { Window = Handle, Flags = 15 /* caption and taskbar, until it is in front */, Size = (uint)Marshal.SizeOf(typeof(FlashInfo)) };
            FlashWindowEx(ref f);
        }

        /// A dialog is open: keys are for it, not for the page behind.
        public bool Asking { get { return !body.IsEnabled; } }
        /// true: the first button. Without a first button there is only the closing one.
        public Task<bool> Ask(string heading, string text, string primary, string close, bool danger) { return Ask(heading, text, primary, close, danger, null, null); }
        /// With `hint`: a line to type in; `good` says when the first button may be pressed, and is given the text again when it was.
        public Task<bool> Ask(string heading, string text, string primary, string close, bool danger, string hint, Func<string, bool> good) {
            var done = new TaskCompletionSource<bool>();
            FrameworkElement box = Xaml.Load("Shared/Dialog.xaml");
            ((TextBlock)box.FindName("Heading")).Text = heading;
            ((TextBlock)box.FindName("Text")).Text = text;
            Button yes = (Button)box.FindName("Primary"), no = (Button)box.FindName("Close");
            no.Content = close; no.IsCancel = true;
            if (primary == null) yes.Visibility = Visibility.Collapsed;
            else { yes.Content = primary; yes.Style = (Style)FindResource(danger ? "Danger" : "Accent"); }
            var line = (TextBox)box.FindName("Answer");
            box.Margin = body.Margin; // (the touch keyboard is there already)
            if (hint != null) {
                line.Visibility = Visibility.Visible; line.Tag = hint; yes.IsEnabled = false; yes.IsDefault = true;
                line.TextChanged += (s, e) => yes.IsEnabled = good(line.Text);
            }
            Action<bool> end = r => { layers.Children.Remove(box); body.IsEnabled = true; done.TrySetResult(r); };
            yes.Click += (s, e) => end(true);
            no.Click += (s, e) => end(false);
            body.IsEnabled = false;
            layers.Children.Add(box);
            if (hint != null) line.Focus(); else no.Focus();
            return done.Task;
        }

        /// The demo's picture: this window alone, as DWM composed it.
        public void SavePicture(string file) {
            var s = PresentationSource.FromVisual(this).CompositionTarget.TransformToDevice;
            int w = (int)(ActualWidth * s.M11), h = (int)(ActualHeight * s.M22);
            using (var b = new System.Drawing.Bitmap(w, h)) {
                using (var g = System.Drawing.Graphics.FromImage(b)) {
                    IntPtr dc = g.GetHdc();
                    bool ok = PrintWindow(Handle, dc, 2);
                    g.ReleaseHdc(dc);
                    if (!ok) throw new InvalidOperationException("PrintWindow");
                }
                b.Save(file, System.Drawing.Imaging.ImageFormat.Png);
            }
        }
    }

    public static class Motion {
        /// The Windows 11 page entrance: up a little, and in.
        public static void Enter(UIElement e) {
            if (!SystemParameters.ClientAreaAnimation) return;
            var move = new TranslateTransform();
            e.RenderTransform = move;
            var ease = new CubicEase { EasingMode = EasingMode.EaseOut };
            move.BeginAnimation(TranslateTransform.YProperty, new DoubleAnimation(24, 0, TimeSpan.FromMilliseconds(250)) { EasingFunction = ease });
            e.BeginAnimation(UIElement.OpacityProperty, new DoubleAnimation(0, 1, TimeSpan.FromMilliseconds(170)));
        }
    }

    /// Where the touch keyboard's top edge is while it covers part of the screen (WPF does not make room by itself).
    static class KeyboardPlace {
        [StructLayout(LayoutKind.Sequential)] public struct ScreenRect { public int Left, Top, Right, Bottom; }
        [ComImport, Guid("226C537B-1E76-4D9E-A760-33DB29922F18"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        public interface IHandler {
            void Showing(ref ScreenRect place, [MarshalAs(UnmanagedType.Bool)] bool ensureFocusedElementInView);
            void Hiding([MarshalAs(UnmanagedType.Bool)] bool ensureFocusedElementInView);
        }
        [ComImport, Guid("5752238B-24F0-495A-82F1-2FD593056796"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        interface IPane {
            void Advise([MarshalAs(UnmanagedType.IUnknown)] object window, IHandler handler, out uint cookie);
            void AdviseWithHWND(IntPtr window, IHandler handler, out uint cookie);
            void Unadvise(uint cookie);
            void Location(out ScreenRect place);
        }
        sealed class Handler : IHandler {
            readonly Action<double?> tell;
            public Handler(Action<double?> tell) { this.tell = tell; }
            public void Showing(ref ScreenRect place, bool ensure) { tell(place.Top); }
            public void Hiding(bool ensure) { tell(null); }
        }
        /// Lasts as long as the window. false when this Windows has no such service: then nothing makes room for the keyboard.
        public static bool Watch(IntPtr window, Action<double?> tell) {
            Dispatcher ui = Dispatcher.CurrentDispatcher;
            try {
                uint cookie;
                pane = (IPane)Activator.CreateInstance(Type.GetTypeFromCLSID(new Guid("D5120AA3-46BA-44C5-822D-CA8092C1FC72")));
                pane.AdviseWithHWND(window, new Handler(top => ui.BeginInvoke(new Action(() => tell(top)))), out cookie);
                return true;
            } catch (COMException) { return false; }
        }
        static IPane pane;
    }

    /// One window per app and user; a second start brings the first one's window up.
    public static class OneInstance {
        static Mutex mine; static EventWaitHandle show;
        public static bool First(string name, Action bringUp) {
            bool first;
            mine = new Mutex(true, @"Local\" + name, out first);
            show = new EventWaitHandle(false, EventResetMode.AutoReset, @"Local\" + name + ".Show");
            if (!first) { show.Set(); return false; }
            ThreadPool.RegisterWaitForSingleObject(show, (s, timedOut) => bringUp(), null, Timeout.Infinite, false);
            return true;
        }
    }

    /// -Demo [view]: invented data only. With it: -Theme light|dark, -Size WxH, -Shot file.png (saves its own window, then ends).
    public static class Demo {
        public static bool On; public static string View = "", Shot, Perf; public static Size? Size;
        public static void Read(string[] a) {
            for (int i = 0; i < a.Length; i++) {
                string next = i + 1 < a.Length && !a[i + 1].StartsWith("-") ? a[i + 1] : null;
                if (a[i] == "-Demo") { On = true; View = next ?? ""; }
                if (a[i] == "-Theme" && next != null) Theme.Forced = next == "dark";
                if (a[i] == "-Shot") Shot = next;
                if (a[i] == "-Perf") Perf = next;
                if (a[i] == "-Size" && next != null) { string[] p = next.Split('x'); Size = new Size(double.Parse(p[0]), double.Parse(p[1])); }
            }
            if (!On) { Shot = Perf = null; Size = null; Theme.Forced = null; } // a picture of real messages or calls is never taken
        }
        [StructLayout(LayoutKind.Sequential)] struct MinMax { public long Reserved, MaxSize, MaxPosition, MinTrack; public int MaxTrackX, MaxTrackY; }
        public static IntPtr LargerThanTheScreen(IntPtr h, int message, IntPtr w, IntPtr l, ref bool handled) {
            if (message == 0x24) {
                var m = (MinMax)Marshal.PtrToStructure(l, typeof(MinMax));
                m.MaxTrackX = m.MaxTrackY = 4000;
                Marshal.StructureToPtr(m, l, false);
                handled = true;
            }
            return IntPtr.Zero;
        }
        /// -Perf file: start time, what draws (tier 2: the GPU), and the frame times while `moving` runs for three seconds.
        public static void MeasureAndEnd(FluentWindow w, Action moving) {
            if (Perf == null) return;
            double started = (DateTime.Now - System.Diagnostics.Process.GetCurrentProcess().StartTime).TotalMilliseconds, shown = 0;
            w.ContentRendered += async (s, e) => {
                shown = (DateTime.Now - System.Diagnostics.Process.GetCurrentProcess().StartTime).TotalMilliseconds;
                await Task.Delay(1500);
                var times = new List<double>(); TimeSpan last = TimeSpan.Zero;
                EventHandler frame = (o, a) => { TimeSpan t = ((RenderingEventArgs)a).RenderingTime; if (t == last) return; if (last != TimeSpan.Zero) times.Add((t - last).TotalMilliseconds); last = t; };
                TimeSpan cpu = System.Diagnostics.Process.GetCurrentProcess().TotalProcessorTime;
                CompositionTarget.Rendering += frame;
                var step = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(400) };
                step.Tick += (o, a) => moving(); step.Start();
                await Task.Delay(3000);
                step.Stop(); CompositionTarget.Rendering -= frame;
                double used = (System.Diagnostics.Process.GetCurrentProcess().TotalProcessorTime - cpu).TotalMilliseconds / 30;
                times.Sort();
                File.WriteAllText(Perf, string.Format("code at {0:0} ms, first picture {1:0} ms, tier {2}, software only {3}, frames {4}, median {5:0.0} ms, 95% {6:0.0} ms, worst {7:0.0} ms, cpu {8:0}% of a core",
                    started, shown, RenderCapability.Tier >> 16, RenderOptions.ProcessRenderMode, times.Count, times.Count == 0 ? 0 : times[times.Count / 2], times.Count == 0 ? 0 : times[times.Count * 95 / 100], times.Count == 0 ? 0 : times[times.Count - 1], used));
                Application.Current.Shutdown();
            };
        }
        public static void ShootAndEnd(FluentWindow w) {
            // (this Windows opens every window maximized; the asked size comes after that)
            if (Size.HasValue) w.ContentRendered += (s, e) => { w.WindowState = WindowState.Normal; w.Width = Size.Value.Width; w.Height = Size.Value.Height; };
            if (Shot == null) return;
            var t = new DispatcherTimer { Interval = TimeSpan.FromSeconds(2.5) };
            t.Tick += (s, e) => { t.Stop(); w.SavePicture(Shot); Application.Current.Shutdown(); };
            t.Start();
        }
    }
}
