// SPDX-License-Identifier: MIT
// Changed from WOA-Project/Chat ViewModels/ChatMenuItemViewModel.cs (MIT, see licenses/Chat.txt).
using System;
using System.Collections.Generic;
using Chat.Common;
using Chat.Helpers;

namespace Chat.ViewModels {
    public sealed class ChatMenuItemViewModel : Observable {
        string displayName, displayDescription, time; bool unread;
        public string Id { get; private set; }
        public List<string> Participants { get; private set; }
        public string LastId { get; private set; }
        public string DisplayName { get { return displayName; } private set { Set(ref displayName, value); } }
        public string DisplayDescription { get { return displayDescription; } private set { Set(ref displayDescription, value); } }
        public string TimeStamp { get { return time; } private set { Set(ref time, value); } }
        public bool Unread { get { return unread; } private set { Set(ref unread, value); } }
        public ChatMenuItemViewModel(string id) { Id = id; }
        public void Update(ConversationInfo c, string name) {
            Participants = c.Participants; LastId = c.LastId; DisplayName = name; Unread = c.Unread;
            DisplayDescription = (c.LastIncoming || c.LastId == null ? "" : "你：") + c.LastBody.Replace('\r', ' ').Replace('\n', ' ');
            DateTime t = c.LastTime, today = DateTime.Today;
            TimeStamp = c.LastId == null ? "" : t.Date == today ? t.ToString("HH:mm") : t.Date == today.AddDays(-1) ? "昨天" : t.Year == today.Year ? t.ToString("M/d") : t.ToString("yyyy/M/d");
        }
        // (what a screen reader says for the row)
        public override string ToString() { return DisplayName + (Unread ? "，未讀" : ""); }
    }
}
