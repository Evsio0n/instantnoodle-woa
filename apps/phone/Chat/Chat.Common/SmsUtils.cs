// SPDX-License-Identifier: MIT
// Changed from WOA-Project/Chat Chat.Common/SmsUtils.cs (MIT, see licenses/Chat.txt).
// Upstream hid every error; here the caller gets what happened: sent or not, kept in Windows' store or not, and the codes.
using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;
using Windows.ApplicationModel.Chat;
using Windows.Devices.Sms;

namespace Chat.Common {
    static class SmsUtils {
        /// The default device itself is asked. (Upstream looked for a Ready one among the enumerated devices and showed
        /// "cellular unavailable" on a phone whose SMS works.)
        public static string DeviceProblem() {
            SmsDevice2 d;
            try { d = SmsDevice2.GetDefault(); } catch (Exception e) { return "Windows 的簡訊服務沒有回應（0x" + e.HResult.ToString("X8") + "）"; }
            if (d == null) return "Windows 沒有找到可以傳簡訊的裝置";
            switch (d.DeviceStatus) {
                case SmsDeviceStatus.Ready: return null;
                // Windows says Off for a card no cellular network takes, also while the phone service is up over Wi-Fi: then
                // it is tried, and Windows and the network decide.
                case SmsDeviceStatus.Off: return PhoneService.Up() ? null : "行動網路沒有服務，Wi-Fi 通話也還沒接上";
                // What Windows says with its cellular switch off (measured): it takes no message then. Data need not be connected.
                case SmsDeviceStatus.DeviceFailure:
                    return PhoneService.Up() ? "行動網路開關關著，Windows 不傳簡訊。打開就能傳，不必連上數據；收簡訊和通話照常。" : "簡訊裝置沒有回應";
                case SmsDeviceStatus.SimNotInserted: return "沒有插入 SIM 卡";
                case SmsDeviceStatus.DeviceLocked: return "SIM 卡已鎖定";
                case SmsDeviceStatus.BadSim: return "SIM 卡無法使用";
                default: return "簡訊裝置還沒準備好（" + d.DeviceStatus + "）";
            }
        }
        static async Task<string> TransportId() {
            const string text = "0"; // Windows' own text transport, the one upstream uses
            if (await ChatMessageManager.GetTransportAsync(text) != null) return text;
            ChatMessageTransport t = (await ChatMessageManager.GetTransportsAsync()).FirstOrDefault(x => x.TransportKind == ChatMessageTransportKind.Text);
            return t == null ? null : t.TransportId;
        }
        public static async Task<SendResult> SendTextMessageAsync(ChatMessageStore store, string number, string body, int slot) {
            var r = new SendResult();
            Fluent.SimCards cards = PhoneService.Cards();
            bool two = cards != null && cards.Two;
            string problem = DeviceProblem();
            if (problem != null) { r.Error = problem; return r; }
            // (the driver has one choice for calls and messages: changed for this message, then put back)
            if (two && !await PhoneService.Line(slot)) { r.Error = "沒有換到 SIM " + slot; return r; }
            SmsSendMessageResult sent = null;
            try { sent = await SmsDevice2.GetDefault().SendMessageAndGetResultAsync(new SmsTextMessage2 { To = number, Body = body }); }
            catch (Exception e) { r.Error = "Windows 沒有送出（0x" + e.HResult.ToString("X8") + "）"; }
            if (two && cards.Line != slot) await PhoneService.Line(cards.Line);
            if (sent != null) {
                r.Sent = sent.IsSuccessful;
                if (!r.Sent) r.Error = "網路沒有接受（數據機代碼 " + sent.ModemErrorCode + "，網路代碼 " + sent.NetworkCauseCode + "，傳輸 " + sent.TransportFailureCause + "）";
            }
            try {
                DateTimeOffset now = DateTimeOffset.Now;
                if (two) MessageCards.Sent(now, slot != 0 ? slot : cards.Data);
                var m = new ChatMessage { Body = body, LocalTimestamp = now, NetworkTimestamp = now, IsIncoming = false, TransportId = await TransportId(),
                    MessageOperatorKind = ChatMessageOperatorKind.Sms, Status = r.Sent ? ChatMessageStatus.Sent : ChatMessageStatus.SendFailed };
                m.Recipients.Add(number);
                await store.SaveMessageAsync(m);
                r.Stored = true;
            } catch (Exception e) { r.Error += (r.Error == "" ? "" : "；") + "沒有存進訊息庫（0x" + e.HResult.ToString("X8") + "）"; }
            return r;
        }
        /// How many text messages the network will carry this as; 0 when Windows cannot say.
        public static int Segments(string body, out int left) {
            left = 0;
            if (body.Length == 0) return 0;
            try {
                SmsEncodedLength l = SmsDevice2.GetDefault().CalculateLength(new SmsTextMessage2 { Body = body });
                left = (int)l.CharactersPerSegment - (int)l.CharacterCountLastSegment;
                return (int)l.SegmentCount;
            } catch (Exception) { return 0; } // only the counter is lost
        }
    }
}
