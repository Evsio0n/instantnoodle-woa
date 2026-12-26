// SPDX-License-Identifier: MIT
// Changed from WOA-Project/woadialer Dialer/App.xaml.cs (MIT, see licenses/woadialer.txt).
using System;
using System.Windows;
using Dialer.Systems;
using Fluent;

namespace Dialer {
    public sealed class App : Application {
        public static new App Current { get { return (App)Application.Current; } }
        public CallSystem CallSystem { get; private set; }
        public UssdSystem UssdSystem { get; private set; }
        public UISystem UISystem { get; private set; }
        public ToneSystem ToneSystem { get; private set; }
        public RingSystem RingSystem { get; private set; }
        public DeviceSystem DeviceSystem { get; private set; }
        public BackgroundSystem BackgroundSystem { get; private set; }
        public CallLog CallLog { get; private set; }
        public MainWindow Window { get; private set; }

        /// -Tray: start without a window, beside the clock. -Demo keypad|dialing|incoming|call|keys|ear|settings|contacts|history: see Fluent.Demo.
        [STAThread]
        static void Main(string[] args) {
            Demo.Read(args);
            App app = null;
            if (!Demo.On && !OneInstance.First("Op8Dialer", () => { if (app != null) app.Dispatcher.BeginInvoke(new Action(() => app.Window.BringUp(false))); })) return;
            app = new App { ShutdownMode = ShutdownMode.OnExplicitShutdown };
            bool tray = !Demo.On && Array.IndexOf(args, "-Tray") >= 0;
            app.Startup += (s, e) => app.Begin(tray);
            app.Run();
        }
        void Begin(bool tray) {
            Theme.Start(this);
            IPhoneDevice phone = Demo.On ? (IPhoneDevice)new DemoPhone(Demo.View) : new Op8PhoneDevice();
            CallSystem = new CallSystem(phone, Dispatcher);
            UssdSystem = new UssdSystem(phone);
            ToneSystem = new ToneSystem();
            RingSystem = new RingSystem();
            CallSystem.StateChanged += RingSystem.Follow;
            CallLog = new CallLog();
            CallSystem.StateChanged += CallLog.Follow;
            DeviceSystem = new DeviceSystem(Dispatcher, CallSystem);
            UISystem = new UISystem();
            BackgroundSystem = new BackgroundSystem();
            Window = new MainWindow();
            CallLog.Missed += c => BackgroundSystem.Tell("未接來電", UI.CallText.Who(c.Number, c.Hidden) + (c.Slot != 0 ? "　" + SimCards.Name(c.Slot) : ""), () => Window.Navigate(UISystem.HISTORY_PAGE));
            bool turn = false;
            Demo.MeasureAndEnd(Window, () => { turn = !turn; Window.Navigate(turn ? UISystem.SETTINGS_PAGE : UISystem.DIAL_PAGE); });
            Window.Closed += (s, e) => { if (UssdSystem.Open) UssdSystem.End().Wait(500); BackgroundSystem.Dispose(); CallSystem.Dispose(); Shutdown(); };
            BackgroundSystem.Enabled = !Demo.On; // (calls are to come in the background, always)
            if (tray) Window.Prepare(); else Window.Show();
            CallSystem.Start();
            Demo.ShootAndEnd(Window);
        }
    }
}
