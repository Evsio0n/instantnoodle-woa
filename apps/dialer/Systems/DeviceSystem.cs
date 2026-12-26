// SPDX-License-Identifier: MIT
// Takes the place of WOA-Project/woadialer Dialer/Systems/DeviceSystem.cs (MIT), whose display control needs Windows' phone stack.
// In a call that is not on hands-free, a black window covers the screen while the
// proximity sensor says near. Black pixels of this panel are off; the display itself is never powered down.
using System;
using System.Linq;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Input;
using System.Windows.Interop;
using System.Windows.Media;
using System.Windows.Threading;
using Windows.Devices.Enumeration;
using Windows.Devices.Sensors;
using Windows.Foundation;

namespace Dialer.Systems {
    public sealed class DeviceSystem {
        readonly Dispatcher ui; ProximitySensor sensor; TypedEventHandler<ProximitySensor, ProximitySensorReadingChangedEventArgs> handler;
        EarCover cover; bool wanted, looking, dismissed;
        public string SensorText { get; private set; }
        public bool Near { get; private set; }
        /// Windows has the sensor and it is listened to (or still being looked for).
        public bool Works { get { return handler != null || looking; } }
        public event Action Changed;

        public DeviceSystem(Dispatcher ui, CallSystem calls) { this.ui = ui; SensorText = "尚未使用"; calls.StateChanged += Follow; }

        static bool AtTheEar(PhoneState s) {
            return s.Error == 0 && !s.Ringing && !s.HandsFree && s.Calls.Exists(c => c.State == CallState.Dialing || c.State == CallState.Alerting || c.State == CallState.ActiveTalking);
        }
        async void Follow(PhoneState s) {
            wanted = AtTheEar(s);
            bool call = s.Error == 0 && s.Calls.Count > 0;
            if (call && handler == null && !looking) {
                looking = true;
                try { await Listen(); } catch (Exception e) { Tell("距離感應器無法使用（0x" + e.HResult.ToString("X8") + "）", false); }
                looking = false;
            }
            if (!call) { Stop(); dismissed = false; }
            Cover();
        }
        /// Finds the sensor; null when Windows has none.
        async System.Threading.Tasks.Task<ProximitySensor> Find() {
            if (sensor == null) {
                DeviceInformation d = (await DeviceInformation.FindAllAsync(ProximitySensor.GetDeviceSelector())).FirstOrDefault();
                if (d != null) sensor = ProximitySensor.FromId(d.Id);
            }
            return sensor;
        }
        public async void Look() {
            if (handler != null) return;
            try { Tell(await Find() == null ? "沒有距離感應器" : "有（通話時才啟用）", false); }
            catch (Exception e) { Tell("無法使用（0x" + e.HResult.ToString("X8") + "）", false); }
        }
        async System.Threading.Tasks.Task Listen() {
            if (Fluent.Demo.On) { DemoSensor(); return; }
            if (await Find() == null) { Tell("沒有距離感應器", false); return; }
            handler = (o, a) => { bool near = a.Reading.IsDetected; ui.BeginInvoke(new Action(() => { if (handler != null) Tell(near ? "靠近" : "遠離", near); })); };
            sensor.ReadingChanged += handler;
            Tell("等感應器的第一筆", false);
            // GetCurrentReading waits up to 5 s for a report (measured on this phone), so it must not run on
            // the window's thread; a change that arrived meanwhile is newer and wins.
            ProximitySensor s0 = sensor; TypedEventHandler<ProximitySensor, ProximitySensorReadingChangedEventArgs> h0 = handler;
            System.Threading.Tasks.Task.Run(() => {
                ProximitySensorReading now = null;
                try { now = s0.GetCurrentReading(); } catch (Exception) { }
                if (now == null) return;
                bool close = now.IsDetected;
                ui.BeginInvoke(new Action(() => { if (handler == h0 && SensorText == "等感應器的第一筆") Tell(close ? "靠近" : "遠離", close); }));
            });
        }
        void Stop() {
            if (handler == null) return;
            if (sensor != null) sensor.ReadingChanged -= handler;
            handler = null;
            Tell("遠離", false);
        }
        void DemoSensor() {
            handler = (o, a) => Tell("遠離", false);
            Tell("遠離", false);
            if (Fluent.Demo.View != "ear") return;
            int n = 0;
            var t = new DispatcherTimer { Interval = TimeSpan.FromSeconds(1.5) };
            t.Tick += (s, e) => { n++; Tell(n == 1 ? "靠近" : "遠離", n == 1); if (n == 2) t.Stop(); };
            t.Start();
        }
        void Tell(string text, bool near) {
            SensorText = text; Near = near;
            if (!near) dismissed = false;
            Cover();
            if (Changed != null) Changed();
        }
        void Cover() {
            bool on = wanted && Near && !dismissed;
            if (on == (cover != null)) return;
            if (on) { cover = new EarCover(); cover.Dismissed += () => { dismissed = true; Cover(); }; cover.Show(); }
            else { cover.Close(); cover = null; App.Current.Window.Activate(); }
        }
    }

    /// Takes every touch and does nothing with it. Esc on a keyboard takes it away, should the sensor stay at "near".
    sealed class EarCover : Window {
        [StructLayout(LayoutKind.Sequential, Pack = 4)] struct Key { public Guid Format; public uint Id; }
        [StructLayout(LayoutKind.Explicit, Size = 24)] struct Variant { [FieldOffset(0)] public ushort Type; [FieldOffset(8)] public short Bool; }
        [ComImport, Guid("886D8EEB-8CF2-4446-8D02-CDBA1DBDCF99"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        interface IPropertyStore {
            void GetCount(out uint n); void GetAt(uint i, out Key k); void GetValue(ref Key k, out Variant v);
            void SetValue(ref Key k, ref Variant v); void Commit();
        }
        [DllImport("shell32.dll")] static extern int SHGetPropertyStoreForWindow(IntPtr h, ref Guid iid, out IPropertyStore store);
        [DllImport("user32.dll")] static extern bool SetWindowFeedbackSetting(IntPtr h, int feedback, uint flags, uint size, ref int value);
        public event Action Dismissed;
        public EarCover() {
            Title = "貼耳"; Background = Brushes.Black; WindowStyle = WindowStyle.None; ResizeMode = ResizeMode.NoResize;
            ShowInTaskbar = false; Topmost = true; Cursor = Cursors.None; WindowState = WindowState.Maximized;
            KeyDown += (s, e) => { if (e.Key == System.Windows.Input.Key.Escape && Dismissed != null) Dismissed(); };
        }
        protected override void OnSourceInitialized(EventArgs e) {
            base.OnSourceInitialized(e);
            IntPtr h = new WindowInteropHelper(this).Handle;
            // System.EdgeGesture.DisableTouchWhenFullscreen: a cheek at the edge must not open Start or the notifications
            Guid iid = typeof(IPropertyStore).GUID; IPropertyStore store;
            if (SHGetPropertyStoreForWindow(h, ref iid, out store) == 0) {
                var k = new Key { Format = new Guid("32CE38B2-2C9A-41B1-9BC5-B3784394AA44"), Id = 2 };
                var yes = new Variant { Type = 11, Bool = -1 };
                store.SetValue(ref k, ref yes); store.Commit();
                Marshal.ReleaseComObject(store);
            }
            int off = 0;
            for (int f = 1; f <= 11; f++) SetWindowFeedbackSetting(h, f, 0, 4, ref off); // no light where it is touched
        }
    }
}
