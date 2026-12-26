// SPDX-License-Identifier: MIT
// Changed from WOA-Project/Chat ViewModels (their reads of ChatMessageStore) (MIT, see licenses/Chat.txt).
// Windows' message store in one place. Upstream asked it five times for each message on the screen; here a list is read once.
using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;
using Windows.ApplicationModel.Chat;

namespace Chat.Common {
    public sealed class ConversationInfo {
        public string Id, LastId, LastBody; public List<string> Participants; public DateTime LastTime; public bool Unread, LastIncoming; public int LastSlot;
    }
    public enum MessageState { Received, Sent, Sending, Failed, Other }
    public sealed class MessageInfo {
        public string Id, Body; public DateTime Time; public bool Incoming; public MessageState State; public int Attachments, Slot; // the card's, 0 unknown
    }
    public sealed class SendResult {
        public bool Sent, Stored; public string Error = "";
    }
    public interface IMessageStore {
        event Action Changed; // from any thread
        Task<List<ConversationInfo>> Conversations();
        Task<List<MessageInfo>> Messages(string conversation, int count); // the newest `count`, oldest first
        Task MarkRead(string conversation);
        Task DeleteMessage(string message);
        Task DeleteConversation(string conversation);
        Task<SendResult> Send(string number, string body, int slot); // the card's slot, 0: the one Windows uses
        string DeviceProblem(); // null: SMS can be sent
        Fluent.SimCards Cards(); // null: not known
    }

    public sealed class WindowsMessageStore : IMessageStore {
        ChatMessageStore store;
        public event Action Changed;

        async Task<ChatMessageStore> Open() {
            if (store != null) return store;
            ChatMessageStore s = await ChatMessageManager.RequestStoreAsync();
            if (s == null) throw new InvalidOperationException("Windows 沒有給出訊息庫");
            // (Upstream also calls ChangeTracker.Enable(): 0x80070032 for a program without a package; the event does not need it.)
            s.StoreChanged += (o, e) => { if (Changed != null) Changed(); };
            return store = s;
        }
        public async Task<List<ConversationInfo>> Conversations() {
            ChatConversationReader reader = (await Open()).GetConversationReader();
            var list = new List<ConversationInfo>();
            MessageCards.Arrived();
            while (true) {
                IReadOnlyList<ChatConversation> batch = await reader.ReadBatchAsync();
                if (batch.Count == 0) break;
                foreach (ChatConversation c in batch) {
                    ChatMessage last = string.IsNullOrEmpty(c.MostRecentMessageId) ? null : await store.GetMessageAsync(c.MostRecentMessageId);
                    if (last == null) last = (await c.GetMessageReader().ReadBatchAsync()).FirstOrDefault();
                    var i = new ConversationInfo { Id = c.Id, Participants = c.Participants.ToList(), Unread = c.HasUnreadMessages, LastBody = "" };
                    if (last != null) { i.LastId = last.Id; i.LastBody = Text(last); i.LastTime = last.LocalTimestamp.LocalDateTime; i.LastIncoming = last.IsIncoming; i.LastSlot = MessageCards.Of(last.IsIncoming, last.IsIncoming ? last.NetworkTimestamp : last.LocalTimestamp); }
                    list.Add(i);
                }
            }
            return list.OrderByDescending(x => x.LastTime).ToList();
        }
        public async Task<List<MessageInfo>> Messages(string conversation, int count) {
            var list = new List<MessageInfo>();
            ChatConversation c = await (await Open()).GetConversationAsync(conversation);
            if (c == null) return list;
            MessageCards.Arrived();
            ChatMessageReader reader = c.GetMessageReader();
            while (list.Count < count) {
                IReadOnlyList<ChatMessage> batch = await reader.ReadBatchAsync();
                if (batch.Count == 0) break;
                foreach (ChatMessage m in batch)
                    list.Add(new MessageInfo { Id = m.Id, Body = Text(m), Time = m.LocalTimestamp.LocalDateTime, Incoming = m.IsIncoming, State = State(m), Attachments = m.Attachments.Count,
                        Slot = MessageCards.Of(m.IsIncoming, m.IsIncoming ? m.NetworkTimestamp : m.LocalTimestamp) });
            }
            return list.Take(count).OrderBy(x => x.Time).ToList();
        }
        static string Text(ChatMessage m) {
            return !string.IsNullOrEmpty(m.Body) ? m.Body : m.Attachments.Count > 0 ? "（多媒體訊息，這裡無法顯示）" : "（沒有文字）";
        }
        static MessageState State(ChatMessage m) {
            if (m.IsIncoming) return MessageState.Received;
            switch (m.Status) {
                case ChatMessageStatus.Sent: return MessageState.Sent;
                case ChatMessageStatus.Sending: case ChatMessageStatus.SendRetryNeeded: return MessageState.Sending;
                case ChatMessageStatus.SendFailed: return MessageState.Failed;
                default: return MessageState.Other;
            }
        }
        public async Task MarkRead(string conversation) {
            ChatConversation c = await (await Open()).GetConversationAsync(conversation);
            if (c != null && c.HasUnreadMessages) await c.MarkMessagesAsReadAsync();
        }
        public async Task DeleteMessage(string message) { await (await Open()).DeleteMessageAsync(message); }
        public async Task DeleteConversation(string conversation) {
            ChatConversation c = await (await Open()).GetConversationAsync(conversation);
            if (c != null) await c.DeleteAsync();
        }
        public async Task<SendResult> Send(string number, string body, int slot) { return await SmsUtils.SendTextMessageAsync(await Open(), number, body, slot); }
        public string DeviceProblem() { return SmsUtils.DeviceProblem(); }
        public Fluent.SimCards Cards() { return PhoneService.Cards(); }
    }
}
