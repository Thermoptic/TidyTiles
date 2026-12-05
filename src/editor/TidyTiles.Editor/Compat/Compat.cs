// TidyTiles: small replacements for the PowerToys shared libraries the editor used
// (ManagedCommon.Logger, Common.UI.NativeEventWaiter, RunnerHelper). No telemetry, no GPO.
using System;
using System.Diagnostics;
using System.IO;
using System.Runtime.CompilerServices;
using System.Threading;
using System.Threading.Tasks;
using System.Windows.Threading;

namespace ManagedCommon
{
    /// <summary>Minimal file logger. Writes to "&lt;config&gt;\Logs\editor.log"; only warnings and errors by default.</summary>
    public static class Logger
    {
        private static readonly object Sync = new();
        private static string logFile;

        public static bool Verbose { get; set; }

        public static void InitializeLogger(string configFolder)
        {
            try
            {
                string dir = Path.Combine(configFolder, "Logs");
                Directory.CreateDirectory(dir);
                logFile = Path.Combine(dir, "editor.log");
            }
            catch (Exception)
            {
                logFile = null;
            }
        }

        public static void LogError(string message, Exception ex = null) => Write("ERROR", ex == null ? message : message + ": " + ex);

        public static void LogWarning(string message) => Write("WARN", message);

        public static void LogInfo(string message)
        {
            if (Verbose)
            {
                Write("INFO", message);
            }
        }

        public static void LogTrace([CallerMemberName] string member = "")
        {
            // Intentionally empty: trace logging is disabled to keep the editor light.
        }

        private static void Write(string level, string message)
        {
            if (logFile == null)
            {
                return;
            }

            try
            {
                lock (Sync)
                {
                    File.AppendAllText(logFile, $"[{DateTime.Now:yyyy-MM-dd HH:mm:ss.fff}] [{level}] {message}{Environment.NewLine}");
                }
            }
            catch (Exception)
            {
                // Logging must never crash the editor.
            }
        }
    }
}

namespace Common.UI
{
    /// <summary>Waits for a named Win32 event and raises a callback on the UI thread.</summary>
    public static class NativeEventWaiter
    {
        public static void WaitForEventLoop(string eventName, Action callback, Dispatcher dispatcher, CancellationToken cancel)
        {
            var thread = new Thread(() =>
            {
                try
                {
                    using var ev = new EventWaitHandle(false, EventResetMode.AutoReset, eventName);
                    var handles = new WaitHandle[] { ev, cancel.WaitHandle };
                    while (WaitHandle.WaitAny(handles) == 0)
                    {
                        dispatcher.BeginInvoke(callback);
                    }
                }
                catch (Exception)
                {
                    // ignore: the editor still works without the exit event
                }
            })
            {
                IsBackground = true,
                Name = "ExitEventWaiter",
            };
            thread.Start();
        }
    }
}

namespace FancyZonesEditor
{
    /// <summary>Exit the editor when the TidyTiles process that started it goes away.</summary>
    public static class RunnerHelper
    {
        public static void WaitForPowerToysRunner(int pid, Action onExit)
        {
            if (pid <= 0)
            {
                return;
            }

            Task.Run(() =>
            {
                try
                {
                    using var parent = Process.GetProcessById(pid);
                    parent.WaitForExit();
                }
                catch (ArgumentException)
                {
                    // already gone
                }

                onExit();
            });
        }
    }
}
