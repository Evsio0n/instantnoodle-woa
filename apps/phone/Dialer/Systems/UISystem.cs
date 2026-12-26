// SPDX-License-Identifier: MIT
// Changed from WOA-Project/woadialer Dialer/Systems/UISystem.cs (MIT, see licenses/woadialer.txt).
// The list of calls is new here; see CallLog.cs for where it is kept.
using System;
using System.Collections.Generic;
using System.Windows.Controls;
using Dialer.UI.Pages;

namespace Dialer.Systems {
    public sealed class UISystem {
        public const string CALL_UI_PAGE = "CallUIPage", CONTACTS_PAGE = "ContactsPage", DIAL_PAGE = "DialPage", HISTORY_PAGE = "HistoryPage", SETTINGS_PAGE = "SettingsPage";
        readonly Dictionary<string, UserControl> pages = new Dictionary<string, UserControl>();

        /// Each page is made once and kept.
        public UserControl Page(string name) {
            UserControl p;
            if (pages.TryGetValue(name, out p)) return p;
            switch (name) {
                case CALL_UI_PAGE: p = new CallUIPage(); break;
                case CONTACTS_PAGE: p = new ContactsPage(); break;
                case DIAL_PAGE: p = new DialPage(); break;
                case HISTORY_PAGE: p = new HistoryPage(); break;
                case SETTINGS_PAGE: p = new SettingsPage(); break;
                default: throw new ArgumentException(name);
            }
            return pages[name] = p;
        }
    }
}
