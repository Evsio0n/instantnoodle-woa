// SPDX-License-Identifier: MIT
// Changed from WOA-Project/Chat App.xaml.cs (MIT, see licenses/Chat.txt).
using System;
using System.Windows;
using Chat.Common;
using Fluent;

namespace Chat {
    public sealed class App : Application {
        public static new App Current { get { return (App)Application.Current; } }
        public IMessageStore Store { get; private set; }
        public Shell Shell { get; private set; }
        public Background Background { get; private set; }

        /// -Tray: start without a window, beside the clock. -Demo list|thread|compose|dialog: see Fluent.Demo.
        [STAThread]
        static void Main(string[] args) {
            Demo.Read(args);
            App app = null;
            if (!Demo.On && !OneInstance.First("Op8Messages", () => { if (app != null) app.Dispatcher.BeginInvoke(new Action(() => app.Shell.BringUp())); })) return;
            app = new App { ShutdownMode = ShutdownMode.OnExplicitShutdown };
            bool tray = !Demo.On && Array.IndexOf(args, "-Tray") >= 0;
            app.Startup += (s, e) => {
                Theme.Start(app);
                app.Store = Demo.On ? (IMessageStore)new DemoMessageStore() : new WindowsMessageStore();
                app.Background = new Background("Op8Messages", "開啟訊息", "訊息：等待簡訊", () => app.Shell.BringUp(), () => app.Shell.Close());
                app.Shell = new Shell(tray);
                app.Shell.Closed += (o, a) => { app.Background.Dispose(); app.Shutdown(); };
                app.Background.Enabled = !Demo.On; //
                int turn = 0;
                Demo.MeasureAndEnd(app.Shell, () => app.Shell.DemoTurn(turn++));
                if (tray) app.Shell.Prepare(); else app.Shell.Show();
                Demo.ShootAndEnd(app.Shell);
            };
            app.Run();
        }
    }
}
