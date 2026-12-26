// SPDX-License-Identifier: MIT
// Changed from WOA-Project/Chat ViewModels/ConversationViewModel.cs (MIT, see licenses/Chat.txt).
using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Linq;
using System.Threading.Tasks;
using Chat.Common;

namespace Chat.ViewModels {
    public sealed class ConversationViewModel {
        const int Page = 40;
        readonly IMessageStore store; string shown; int count; int turn;
        public ObservableCollection<ChatMessageViewModel> ChatMessages { get; private set; }
        public bool More { get; private set; }
        public int LastSlot { get; private set; } // the card the last message that came in came by
        public ConversationViewModel(IMessageStore store) { this.store = store; ChatMessages = new ObservableCollection<ChatMessageViewModel>(); }
        public void Open() { count = Page; shown = null; ChatMessages.Clear(); }
        public void Earlier() { count += Page; }

        /// true: what is on the screen changed. An answer that a later question has overtaken is dropped.
        public async Task<bool> Refresh(string conversation) {
            int mine = ++turn;
            List<MessageInfo> now = await store.Messages(conversation, count + 1);
            if (mine != turn) return false;
            More = now.Count > count;
            if (More) now.RemoveAt(0);
            MessageInfo came = now.LastOrDefault(m => m.Incoming);
            LastSlot = came == null ? 0 : came.Slot;
            string looks = string.Join("|", now.Select(m => m.Id + m.State + m.Slot));
            if (looks == shown) return false;
            shown = looks;
            ChatMessages.Clear();
            DateTime? before = null;
            foreach (MessageInfo m in now) { ChatMessages.Add(new ChatMessageViewModel(m, before)); before = m.Time; }
            return true;
        }
    }
}
