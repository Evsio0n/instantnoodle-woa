// SPDX-License-Identifier: MIT
// Changed from WOA-Project/Chat Helpers/Observable.cs (MIT, see licenses/Chat.txt).
using System.ComponentModel;
using System.Runtime.CompilerServices;

namespace Chat.Helpers {
    public class Observable : INotifyPropertyChanged {
        public event PropertyChangedEventHandler PropertyChanged;
        protected void Set<T>(ref T storage, T value, [CallerMemberName] string propertyName = null) {
            if (Equals(storage, value)) return;
            storage = value;
            if (PropertyChanged != null) PropertyChanged(this, new PropertyChangedEventArgs(propertyName));
        }
    }
}
