using System.IO;

namespace PiikRTC
{
    internal static class AppConfig
    {
        public static string DataDirectory => Path.GetTempPath();
    }

    internal static class Log
    {
        public static void Write(string message) { }
    }

    internal static class UpdateChecker
    {
        public const string ApiUrl = "https://github.test/api";
        public const string ApiProxyUrl = "https://proxy.test/api";
        public static string ProxyUrl(string url) => "https://proxy.test/" + url;
    }
}
