// SPDX-License-Identifier: MIT
// A program beside the clock: closing its window leaves it there, Windows starts it so when its user signs in (HKCU Run, the
// program with -Tray), and it can show a notification. Taken out of Dialer/Systems/BackgroundSystem.cs for both programs.
using System;
using System.Drawing;
using System.Reflection;
using System.Windows.Forms;
using Microsoft.Win32;

namespace Fluent {
    public class Background : IDisposable {
        const string RunKey = @"Software\Microsoft\Windows\CurrentVersion\Run";
        readonly string runName, open, waiting; readonly Action bringUp, quit;
        NotifyIcon icon; Action clicked;
        public Background(string runName, string open, string waiting, Action bringUp, Action quit) {
            this.runName = runName; this.open = open; this.waiting = waiting; this.bringUp = bringUp; this.quit = quit;
        }
        static string Command { get { return "\"" + Assembly.GetExecutingAssembly().Location + "\" -Tray"; } }
        public bool AtSignIn {
            get { using (var k = Registry.CurrentUser.OpenSubKey(RunKey)) return k != null && (k.GetValue(runName) as string) == Command; }
            set {
                using (var k = Registry.CurrentUser.CreateSubKey(RunKey)) { if (value) k.SetValue(runName, Command); else k.DeleteValue(runName, false); }
            }
        }
        public bool Enabled {
            get { return icon != null; }
            set {
                if (value == Enabled) return;
                if (!value) { Dispose(); return; }
                var menu = new ContextMenuStrip();
                menu.Items.Add(open, null, (s, e) => bringUp());
                var start = new ToolStripMenuItem("登入後自動啟動");
                start.Click += (s, e) => AtSignIn = !AtSignIn;
                menu.Opening += (s, e) => start.Checked = AtSignIn;
                menu.Items.Add(start);
                menu.Items.Add("結束", null, (s, e) => { Enabled = false; quit(); });
                icon = new NotifyIcon { Icon = Icon.ExtractAssociatedIcon(Assembly.GetExecutingAssembly().Location), Text = waiting, ContextMenuStrip = menu, Visible = true };
                icon.MouseClick += (s, e) => { if (e.Button == MouseButtons.Left) bringUp(); };
                icon.BalloonTipClicked += (s, e) => { bringUp(); if (clicked != null) clicked(); };
            }
        }
        /// A Windows notification with the sound the user has for them; clicked: the window, then `then`.
        public void Tell(string title, string text, Action then) {
            if (icon == null) return;
            clicked = then;
            icon.ShowBalloonTip(10000, title.Length > 60 ? title.Substring(0, 60) : title, text.Length == 0 ? " " : text.Length > 240 ? text.Substring(0, 240) + "…" : text, ToolTipIcon.None);
        }
        public void Dispose() { if (icon != null) { icon.Visible = false; icon.Dispose(); icon = null; } }
    }
}
