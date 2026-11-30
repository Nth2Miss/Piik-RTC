using System.IO;

namespace PiikRTC
{
    internal static class AppConfig
    {
        public static string DataDirectory => Path.GetTempPath();
    }

    internal static class Log
    {
        public static string FilePath => Path.Combine(Path.GetTempPath(), "piik-test.log");
        public static void Write(string message) { }
    }
}

namespace System.Windows.Forms
{
    internal static class Application
    {
        public static string ExecutablePath => Path.Combine(Path.GetTempPath(), "piik-test-update-" + System.Environment.ProcessId, "Piik.exe");
        public static void Exit() { }
    }
}
