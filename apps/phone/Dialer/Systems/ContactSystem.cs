// SPDX-License-Identifier: MIT
// Changed from WOA-Project/woadialer Dialer/Systems/ContactSystem.cs (MIT, see licenses/woadialer.txt).
using System;
using System.Collections.Generic;
using System.Threading.Tasks;
using Windows.ApplicationModel.Contacts;

namespace Dialer.Systems {
    public sealed class ContactEntry {
        public string Name { get; set; }
        public string Kind { get; set; }
        public string Number { get; set; }
        public string Initial { get { return string.IsNullOrEmpty(Name) ? "?" : Name.Substring(0, 1); } }
    }
    static class ContactSystem {
        // Names for numbers: compared by their last eight digits, so that +852 1234 5678 and 12345678 are the same.
        static Dictionary<string, string> names = new Dictionary<string, string>();
        public static event Action Read;
        static string Key(string number) {
            var d = new System.Text.StringBuilder();
            foreach (char c in number) if (c >= '0' && c <= '9') d.Append(c);
            return d.Length > 8 ? d.ToString(d.Length - 8, 8) : d.ToString();
        }
        /// The contact's name, or null.
        public static string NameOf(string number) {
            string name;
            return !string.IsNullOrEmpty(number) && names.TryGetValue(Key(number), out name) ? name : null;
        }
        /// Read again at the start and whenever a page with names comes up. Without contacts the numbers are shown.
        public static async void Refresh() {
            var now = new Dictionary<string, string>();
            try { foreach (ContactEntry c in await Load()) if (!string.IsNullOrEmpty(c.Name) && Key(c.Number).Length > 2) now[Key(c.Number)] = c.Name; }
            catch (Exception e) { System.Diagnostics.Debug.WriteLine("contacts: 0x" + e.HResult.ToString("X8")); return; }
            names = now;
            if (Read != null) Read();
        }
        public static async Task<List<ContactEntry>> Load() {
            var list = new List<ContactEntry>();
            if (Fluent.Demo.On) {
                list.Add(new ContactEntry { Name = "示範甲", Kind = "手機", Number = "0000000001" });
                list.Add(new ContactEntry { Name = "示範乙", Kind = "住家", Number = "0000000002" });
                return list;
            }
            ContactStore store = await ContactManager.RequestStoreAsync(ContactStoreAccessType.AllContactsReadOnly);
            if (store == null) return list;
            foreach (Contact c in await store.FindContactsAsync())
                foreach (ContactPhone p in c.Phones) list.Add(new ContactEntry { Name = c.DisplayName, Kind = KindText(p.Kind), Number = p.Number });
            return list;
        }
        static string KindText(ContactPhoneKind k) {
            switch (k) { case ContactPhoneKind.Mobile: return "手機"; case ContactPhoneKind.Home: return "住家"; case ContactPhoneKind.Work: return "公司"; default: return "電話"; }
        }
    }
}
