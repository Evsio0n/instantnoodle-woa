// SPDX-License-Identifier: MIT
// -Demo: invented people, numbers and messages. Nothing is read from Windows and nothing is sent.
using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;

namespace Chat.Common {
    public sealed class DemoMessageStore : IMessageStore {
        sealed class Talk { public string Id, Who; public bool Unread; public List<MessageInfo> Messages = new List<MessageInfo>(); }
        readonly List<Talk> talks = new List<Talk>(); int next;
        public event Action Changed;
        public DemoMessageStore() {
            DateTime now = DateTime.Now;
            Talk a = Add("示範甲", false), b = Add("0000-000-002", true), c = Add("0000-000-003", false);
            Say(a, true, "這是示範訊息，不是真的簡訊。", now.AddDays(-1).AddHours(-2)); Say(a, false, "收到，這是示範的回覆。", now.AddDays(-1).AddHours(-1));
            Say(a, true, "新的介面用了 Windows 11 的 Mica、圓角和系統強調色，直向和橫向都能用。這一則故意寫長一點，看看換行的樣子。", now.AddMinutes(-42));
            Say(a, false, "看起來不錯 👍", now.AddMinutes(-40)); Say(a, false, "這一則示範傳送失敗", now.AddMinutes(-3)); a.Messages.Last().State = MessageState.Failed;
            Say(b, true, "示範：未讀的訊息", now.AddMinutes(-12)); Say(c, false, "示範：上週的對話", now.AddDays(-6));
        }
        Talk Add(string who, bool unread) { var t = new Talk { Id = "demo" + talks.Count, Who = who, Unread = unread }; talks.Add(t); return t; }
        void Say(Talk t, bool incoming, string body, DateTime at) {
            t.Messages.Add(new MessageInfo { Id = "m" + next++, Body = body, Time = at, Incoming = incoming, Slot = incoming ? 1 : 2, State = incoming ? MessageState.Received : MessageState.Sent });
        }
        static Task<T> Now<T>(T v) { return Task.FromResult(v); }
        void Tell() { if (Changed != null) Changed(); }
        public Task<List<ConversationInfo>> Conversations() {
            return Now(talks.Where(t => t.Messages.Count > 0).Select(t => { MessageInfo m = t.Messages.Last(); return new ConversationInfo { Id = t.Id, Participants = new List<string> { t.Who }, Unread = t.Unread, LastId = m.Id, LastBody = m.Body, LastTime = m.Time, LastIncoming = m.Incoming }; })
                .OrderByDescending(x => x.LastTime).ToList());
        }
        public Task<List<MessageInfo>> Messages(string id, int count) {
            Talk t = talks.Find(x => x.Id == id);
            return Now(t == null ? new List<MessageInfo>() : t.Messages.Skip(Math.Max(0, t.Messages.Count - count)).ToList());
        }
        public Task MarkRead(string id) { Talk t = talks.Find(x => x.Id == id); if (t != null && t.Unread) { t.Unread = false; Tell(); } return Now(0); }
        public Task DeleteMessage(string id) { foreach (Talk t in talks) t.Messages.RemoveAll(m => m.Id == id); Tell(); return Now(0); }
        public Task DeleteConversation(string id) { talks.RemoveAll(t => t.Id == id); Tell(); return Now(0); }
        public Task<SendResult> Send(string number, string body, int slot) {
            Say(talks.Find(x => ContactUtils.Clean(x.Who) == number) ?? Add(number, false), false, body, DateTime.Now);
            Tell();
            return Now(new SendResult { Sent = true, Stored = true });
        }
        public string DeviceProblem() { return null; }
        public Fluent.SimCards Cards() {
            var b = new byte[88];
            b[76] = 2;
            new byte[] { 5, 3, 0, 2, 5, 1, 12, 2 }.CopyTo(b, 80);
            return Fluent.SimCards.Read(b);
        }
    }
}
