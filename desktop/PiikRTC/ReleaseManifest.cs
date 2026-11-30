using System;
using System.Collections.Generic;

namespace PiikRTC
{
    internal static class ReleaseManifest
    {
        private const string StartMarker = "<!-- piik-version";
        private const string EndMarker = "-->";

        public static Dictionary<string, object>? FromReleaseJson(string text)
        {
            var release = SimpleJson.ParseObject(text);
            if (!release.TryGetValue("tag_name", out var tagValue) || !(tagValue is string tag) || string.IsNullOrWhiteSpace(tag))
                throw new InvalidOperationException("GitHub Release 响应缺少版本标签。");
            if (!release.TryGetValue("body", out var bodyValue) || !(bodyValue is string body)) return null;

            var start = body.IndexOf(StartMarker, StringComparison.Ordinal);
            if (start < 0) return null;
            start += StartMarker.Length;
            var end = body.IndexOf(EndMarker, start, StringComparison.Ordinal);
            if (end < 0) return null;

            var manifest = SimpleJson.ParseObject(body.Substring(start, end - start).Trim());
            if (!manifest.TryGetValue("version", out var versionValue) || !(versionValue is string version)) return null;
            tag = tag.Trim();
            if (tag.StartsWith("v", StringComparison.OrdinalIgnoreCase)) tag = tag.Substring(1);
            return string.Equals(version.Trim(), tag, StringComparison.OrdinalIgnoreCase) ? manifest : null;
        }
    }
}
