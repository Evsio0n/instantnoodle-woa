// SPDX-License-Identifier: MIT
// The Wi-Fi calling options, one for each card: asked from and set through the Op8WifiCalling service (its pipe), which keeps them.
using System;
using System.IO;
using System.IO.Pipes;
using System.Threading.Tasks;

namespace Dialer.Systems {
    public sealed class WifiCallingState {
        public bool Present;                 // the service answered
        public readonly int[] Mode = new int[2];  // each slot's: 0 off, 1 cellular first, 2 Wi-Fi first
        public readonly int[] Stage = new int[2]; // 0 off, 1 no usable Wi-Fi, 2 waiting for the modem, 3 its tunnel stands
        public string Text(int slot) {
            int s = Stage[slot - 1];
            return s == 0 ? "已關閉" : s == 1 ? "等待 Wi-Fi 連線" : s == 2 ? (Mode[slot - 1] == 1 ? "已開啟，需要時才用 Wi-Fi" : "正在連到電信商") : "已透過 Wi-Fi 連到電信商";
        }
    }
    public static class WifiCallingSystem {
        static readonly WifiCallingState demo = new WifiCallingState { Present = true };
        /// slot 0: only asked. The service answers with option and stage of slot 1, then of slot 2.
        public static Task<WifiCallingState> Ask(int slot, int mode) {
            if (Fluent.Demo.On) {
                if (slot == 0) { if (demo.Stage[0] == 0 && demo.Mode[0] == 0) { demo.Mode[0] = 2; demo.Stage[0] = 3; } }
                else { demo.Mode[slot - 1] = mode; demo.Stage[slot - 1] = mode == 0 ? 0 : 2; }
                return Task.FromResult(demo);
            }
            return Task.Run(() => {
                var state = new WifiCallingState();
                try {
                    using (var pipe = new NamedPipeClientStream(".", "Op8WifiCalling", PipeDirection.InOut)) {
                        pipe.Connect(500);
                        pipe.WriteByte(slot == 0 ? (byte)0xFF : (byte)(slot << 4 | mode));
                        int[] b = new int[4];
                        bool all = true;
                        for (int i = 0; i < 4; i++) { b[i] = pipe.ReadByte(); all = all && b[i] >= 0; }
                        if (all) { state.Present = true; for (int i = 0; i < 2; i++) { state.Mode[i] = b[2 * i]; state.Stage[i] = b[2 * i + 1]; } }
                    }
                } catch (TimeoutException) { } catch (IOException) { } catch (UnauthorizedAccessException) { }
                return state;
            });
        }
    }
}
