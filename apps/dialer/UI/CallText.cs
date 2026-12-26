// SPDX-License-Identifier: MIT
// Changed from WOA-Project/woadialer Dialer/UI/Converters/CallToCallStateTextString.cs (MIT, see licenses/woadialer.txt).
using System;
using Dialer.Systems;
using Windows.Globalization.PhoneNumberFormatting;

namespace Dialer.UI {
    static class CallText {
        static readonly PhoneNumberFormatter formatter = new PhoneNumberFormatter();
        public static string Number(string digits) { return digits.IndexOfAny(new[] { '*', '#' }) >= 0 ? digits : formatter.FormatPartialString(digits); }
        /// A contact's name, else the number, else why there is none.
        public static string Who(string number, bool hidden) {
            return ContactSystem.NameOf(number) ?? (!string.IsNullOrEmpty(number) ? Number(number) : hidden ? "未顯示號碼" : "未知號碼");
        }
        public static string Length(int seconds) {
            return seconds >= 3600 ? seconds / 3600 + " 小時 " + seconds / 60 % 60 + " 分" : seconds >= 60 ? seconds / 60 + " 分 " + seconds % 60 + " 秒" : seconds + " 秒";
        }
        public static string When(DateTime utc) {
            DateTime at = utc.ToLocalTime(), now = DateTime.Now;
            double days = (now.Date - at.Date).TotalDays;
            return days < 1 ? at.ToString("HH:mm") : days < 2 ? "昨天 " + at.ToString("HH:mm") : at.Year == now.Year ? at.ToString("M月d日 HH:mm") : at.ToString("yyyy/M/d");
        }
        public static string State(Call c) {
            switch (c.State) {
                case CallState.Dialing: return "撥號中";
                case CallState.Incoming: return "來電";
                case CallState.ActiveTalking: return "通話中";
                case CallState.Connecting: return "接續中";
                case CallState.Alerting: return "對方響鈴中";
                case CallState.OnHold: return "保留中";
                case CallState.Waiting: return "插撥等待中";
                case CallState.Disconnecting: return "掛斷中";
                case CallState.Disconnected: return "通話已結束";
                case CallState.Setup: return "準備中";
                default: return "狀態 " + (int)c.State;
            }
        }
        public static string Error(int e) {
            switch (e) {
                case 0: return "";
                case -1: return "正在連接電話驅動…";
                case 1: case 50: return "目前的驅動還不支援這個功能";
                case 2: return "找不到電話裝置：數據機驅動沒有載入，或版本太舊";
                case 21: return "數據機還沒準備好";
                case 170: return "驅動還在處理上一個要求，請稍後再試";
                default: return "電話驅動回報錯誤 " + e;
            }
        }
        public static string Dial(PhoneState s) {
            switch (s.Dial) {
                case 1: return "數據機已接受撥號";
                case 2: return "數據機拒絕撥號（代碼 " + s.DialError + "）";
                case 3: return "驅動沒有撥這個號碼（緊急號碼不能從這裡撥）";
                case 4: return "已有通話，沒有再撥";
                case 5: return "數據機沒有回應撥號";
                default: return "";
            }
        }
        /// Why a code to the network brought nothing to show; null: there is something to show.
        public static string Ussd(UssdState s) {
            if (s.Error != 0) return Error(s.Error);
            switch (s.Step) {
                case UssdStep.Told: case UssdStep.Asked: return null;
                case UssdStep.Waiting: return "電信商一分鐘內沒有回應";
                case UssdStep.Failed: return "代碼沒有送成（數據機代碼 " + s.Code + (s.Cause != 0 ? "，網路代碼 " + s.Cause : "") + "）";
                case UssdStep.Bad: return "驅動不送這個代碼";
                default: return "電信商結束了這次查詢";
            }
        }
        public static string Ims(uint v) { return v == 0 ? "未註冊" : v == 1 ? "註冊中" : v == 2 ? "已註冊" : v == 3 ? "受限" : "狀態 " + v; }
        public static string Sound(uint v) {
            uint how = v >> 8 & 0xff, where = v >> 16 & 0xff;
            string s = how == 0 ? "關閉" : how == 1 ? "建立中" : how == 2 ? "已接通" : how == 3 ? "建立失敗" : "狀態 " + how;
            return how == 2 && where == 1 ? s + "（聽筒）" : how == 2 && where == 2 ? s + "（免持）" : s;
        }
    }
}
