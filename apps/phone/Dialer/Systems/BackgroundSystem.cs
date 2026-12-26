// SPDX-License-Identifier: MIT
// Changed from WOA-Project/woadialer Dialer/Systems/BackgroundSystem.cs (MIT, see licenses/woadialer.txt).
// Closing the window leaves the program beside the clock, and an incoming call brings the window up (Shared/Background.cs).
namespace Dialer.Systems {
    public sealed class BackgroundSystem : Fluent.Background {
        public BackgroundSystem() : base("Op8Dialer", "開啟電話", "電話：等待來電", () => App.Current.Window.BringUp(false), () => App.Current.Window.Close()) { }
    }
}
