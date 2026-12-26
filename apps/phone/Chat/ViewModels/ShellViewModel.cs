// SPDX-License-Identifier: MIT
// Changed from WOA-Project/Chat ViewModels/ShellViewModel.cs (MIT, see licenses/Chat.txt).
using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Linq;
using System.Threading.Tasks;
using Chat.Common;

namespace Chat.ViewModels {
    public sealed class ShellViewModel {
        readonly IMessageStore store; bool busy, again;
        public ObservableCollection<ChatMenuItemViewModel> ChatConversations { get; private set; }
        public event Action<ConversationInfo, string, int> NewMessage; // one came in since the last look: its conversation, who, and the card's slot (0 unknown)
        public bool TellUnread; // the first look tells of what is unread, too (a start at sign-in)
        bool looked;
        public ShellViewModel(IMessageStore store) { this.store = store; ChatConversations = new ObservableCollection<ChatMenuItemViewModel>(); }

        /// Brings the list to what the store says now. A call during a call makes that one look once more.
        public async Task Refresh() {
            if (busy) { again = true; return; }
            busy = true;
            try {
                do {
                    again = false;
                    List<ConversationInfo> now = await store.Conversations();
                    var names = new Dictionary<string, string>();
                    foreach (ConversationInfo c in now) names[c.Id] = await ContactUtils.DisplayName(c.Participants);
                    var came = new List<ConversationInfo>();
                    foreach (ChatMenuItemViewModel gone in ChatConversations.Where(x => now.All(c => c.Id != x.Id)).ToList()) ChatConversations.Remove(gone);
                    for (int i = 0; i < now.Count; i++) {
                        ConversationInfo c = now[i];
                        ChatMenuItemViewModel item = ChatConversations.FirstOrDefault(x => x.Id == c.Id);
                        if (c.LastIncoming && (looked ? item == null || item.LastId != c.LastId : TellUnread && c.Unread && came.Count < 3)) came.Add(c);
                        if (item == null) { item = new ChatMenuItemViewModel(c.Id); ChatConversations.Insert(i, item); }
                        else if (ChatConversations.IndexOf(item) != i) ChatConversations.Move(ChatConversations.IndexOf(item), i);
                        item.Update(c, names[c.Id]);
                    }
                    looked = true;
                    foreach (ConversationInfo c in came) {
                        if (NewMessage != null) NewMessage(c, names[c.Id], c.LastSlot);
                    }
                } while (again);
            } finally { busy = false; }
        }
    }
}
