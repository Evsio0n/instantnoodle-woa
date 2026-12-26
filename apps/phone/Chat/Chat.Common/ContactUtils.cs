// SPDX-License-Identifier: MIT
// Changed from WOA-Project/Chat Chat.Common/ContactUtils.cs (MIT, see licenses/Chat.txt).
// The contacts are read once a minute at most, not once for each message.
using System;
using System.Collections.Generic;
using System.Linq;
using System.Text;
using System.Threading.Tasks;
using Windows.ApplicationModel.Contacts;
using Windows.Globalization.PhoneNumberFormatting;

namespace Chat.Common {
    public sealed class ContactEntry {
        public string Name { get; set; }
        public string Number { get; set; }
    }
    static class ContactUtils {
        static List<ContactEntry> known; static DateTime read;

        /// Without the marks people write into a number. What may be written to is left to Windows and the network.
        public static string Clean(string typed) {
            var b = new StringBuilder();
            typed = typed.Trim();
            if (typed.Any(char.IsLetter)) return typed; // a name for a sender
            foreach (char c in typed) if (" -().\u00a0".IndexOf(c) < 0) b.Append(c);
            return b.ToString();
        }
        public static bool ArePhoneNumbersMostLikelyTheSame(string a, string b) {
            if (a == b) return true;
            try {
                PhoneNumberMatchResult m = new PhoneNumberInfo(a).CheckNumberMatch(new PhoneNumberInfo(b));
                return m == PhoneNumberMatchResult.ExactMatch || m == PhoneNumberMatchResult.NationalSignificantNumberMatch;
            } catch (ArgumentException) { return false; } // a sender with letters is no number
        }
        public static async Task<List<ContactEntry>> Contacts() {
            if (known != null && DateTime.UtcNow - read < TimeSpan.FromMinutes(1)) return known;
            var list = new List<ContactEntry>();
            if (!Fluent.Demo.On) {
                try {
                    ContactStore store = await ContactManager.RequestStoreAsync(ContactStoreAccessType.AllContactsReadOnly);
                    if (store != null)
                        foreach (Contact c in await store.FindContactsAsync())
                            foreach (ContactPhone p in c.Phones) list.Add(new ContactEntry { Name = c.DisplayName, Number = p.Number });
                } catch (Exception) { list.Clear(); } // without contacts the numbers are shown
            }
            read = DateTime.UtcNow;
            return known = list;
        }
        public static async Task<string> DisplayName(IEnumerable<string> participants) {
            List<ContactEntry> contacts = await Contacts();
            var names = participants.Select(p => { ContactEntry c = contacts.FirstOrDefault(x => ArePhoneNumbersMostLikelyTheSame(x.Number, p)); return c == null || string.IsNullOrEmpty(c.Name) ? p : c.Name; }).ToList();
            return names.Count == 0 ? "未知的號碼" : string.Join("、", names);
        }
    }
}
