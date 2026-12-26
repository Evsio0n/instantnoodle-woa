// SPDX-License-Identifier: MIT
// Changed from WOA-Project/Chat ViewModels/ChatMessageViewModel.cs (MIT, see licenses/Chat.txt).
using System;
using System.Windows;
using Chat.Common;

namespace Chat.ViewModels {
    public sealed class ChatMessageViewModel {
        public string Id { get; private set; }
        public string MessageBody { get; private set; }
        public string Status { get; private set; }
        public string Day { get; private set; } // over the first message of a day
        public bool Incoming { get; private set; }
        public bool Failed { get; private set; }
        public HorizontalAlignment Alignment { get { return Incoming ? HorizontalAlignment.Left : HorizontalAlignment.Right; } }
        public Visibility DayVisibility { get { return Day == null ? Visibility.Collapsed : Visibility.Visible; } }
        public ChatMessageViewModel(MessageInfo m, DateTime? before) {
            Id = m.Id; MessageBody = m.Body; Incoming = m.Incoming; Failed = m.State == MessageState.Failed;
            Status = m.Time.ToString("HH:mm") + (Failed ? "　傳送失敗" : m.State == MessageState.Sending ? "　傳送中" : "") + (m.Slot != 0 ? "　" + Fluent.SimCards.Name(m.Slot) : "");
            if (before == null || before.Value.Date != m.Time.Date) Day = m.Time.Date == DateTime.Today ? "今天" : m.Time.Date == DateTime.Today.AddDays(-1) ? "昨天" : m.Time.ToString("yyyy年M月d日");
        }
        public override string ToString() { return (Incoming ? "收到：" : "送出：") + MessageBody + "，" + Status; }
    }
}
