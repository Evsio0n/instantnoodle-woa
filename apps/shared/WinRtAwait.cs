// SPDX-License-Identifier: MIT
// "await" for WinRT operations. The framework's own version (System.Runtime.WindowsRuntime.dll) refers to the SDK's
// single Windows.winmd, which a phone does not have; this one needs only the split files in System32\WinMetadata.
using System;
using System.Runtime.CompilerServices;
using System.Threading.Tasks;
using Windows.Foundation;

static class WinRtAwait {
    public static Task<T> ToTask<T>(this IAsyncOperation<T> op) {
        var t = new TaskCompletionSource<T>();
        op.Completed = (o, s) => {
            if (s == AsyncStatus.Completed) { try { t.TrySetResult(o.GetResults()); } catch (Exception e) { t.TrySetException(e); } }
            else if (s == AsyncStatus.Canceled) t.TrySetCanceled();
            else t.TrySetException(o.ErrorCode);
        };
        return t.Task;
    }
    public static Task ToTask(this IAsyncAction op) {
        var t = new TaskCompletionSource<bool>();
        op.Completed = (o, s) => {
            if (s == AsyncStatus.Completed) t.TrySetResult(true);
            else if (s == AsyncStatus.Canceled) t.TrySetCanceled();
            else t.TrySetException(o.ErrorCode);
        };
        return t.Task;
    }
    public static TaskAwaiter<T> GetAwaiter<T>(this IAsyncOperation<T> op) { return op.ToTask().GetAwaiter(); }
    public static TaskAwaiter GetAwaiter(this IAsyncAction op) { return op.ToTask().GetAwaiter(); }
}
