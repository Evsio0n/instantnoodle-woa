// SPDX-License-Identifier: MIT
// Changed from WOA-Project/woadialer Dialer/UI/Controls/DigitButton.xaml.cs (MIT, see licenses/woadialer.txt).
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;

namespace Dialer.UI.Controls {
    public sealed class DigitButton : Button {
        readonly TextBlock tb_Digit, tb_Chars;
        public string Chars { get { return tb_Chars.Text; } set { tb_Chars.Text = value; tb_Chars.Visibility = value == "" ? Visibility.Collapsed : Visibility.Visible; } }
        public string Digit { get { return tb_Digit.Text; } set { tb_Digit.Text = value; AutomationProperties.SetName(this, value == "*" ? "星號" : value == "#" ? "井號" : value); } }
        public DigitButton() {
            FrameworkElement root = Fluent.Xaml.Load("UI/Controls/DigitButton.xaml");
            tb_Digit = (TextBlock)root.FindName("tb_Digit");
            tb_Chars = (TextBlock)root.FindName("tb_Chars");
            Content = root;
            SetResourceReference(StyleProperty, typeof(Button));
            ClickMode = ClickMode.Press; // a telephone's key works when it goes down
            Focusable = false; // (the keyboard types digits itself)
            Margin = new Thickness(3); Padding = new Thickness(0);
        }
    }
}
