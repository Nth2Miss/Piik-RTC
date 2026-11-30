using System;
using System.Collections.Generic;
using System.IO;
using System.Net;
using System.Net.Http;
using System.Threading;
using System.Threading.Tasks;
using PiikRTC;

var path = Path.Combine(Path.GetTempPath(), "piik-update-test-" + Guid.NewGuid().ToString("N"));
try
{
    File.WriteAllText(path, "abc");
    var trusted = new HashSet<string> { "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" };
    if (!UpdateIntegrity.MatchesFile(path, trusted)) throw new Exception("Valid digest rejected");
    if (UpdateIntegrity.MatchesFile(path, new HashSet<string>())) throw new Exception("Missing digest accepted");
    if (UpdateIntegrity.MatchesFile(path, new HashSet<string> { new string('0', 64) })) throw new Exception("Wrong digest accepted");
    File.AppendAllText(path, "tampered");
    if (UpdateIntegrity.MatchesFile(path, trusted)) throw new Exception("Tampered update accepted");
    File.Delete(path);
    if (UpdateIntegrity.MatchesFile(path, trusted)) throw new Exception("Missing update accepted");
    Console.WriteLine("Update integrity: 5 checks passed.");
}
finally { if (File.Exists(path)) File.Delete(path); }

var manifest = "{\"version\":\"1.2.3\",\"exe\":\"Piik-RTC-v1.2.3.exe\",\"native\":{\"version\":\"1.2.3\",\"file\":\"native-volc-v1.2.3.zip\",\"sha256\":\"" + new string('a', 64) + "\",\"size\":123}}";
string Release(string tag, string body) => SimpleJson.Stringify(new Dictionary<string, object> { ["tag_name"] = tag, ["body"] = body });
var notes = "更新说明\n<!-- piik-version\n" + manifest + "\n-->\n更多说明";
var parsed = ReleaseManifest.FromReleaseJson(Release("v1.2.3", notes));
if (parsed == null || !parsed.TryGetValue("native", out var nativeValue) || nativeValue is not Dictionary<string, object> native || (string)native["file"] != "native-volc-v1.2.3.zip")
    throw new Exception("Release body metadata was not parsed");
if (ReleaseManifest.FromReleaseJson(Release("1.2.3", notes)) == null) throw new Exception("Tag without v was rejected");
if (ReleaseManifest.FromReleaseJson(Release("v1.2.4", notes)) != null) throw new Exception("Mismatched release version was accepted");
if (ReleaseManifest.FromReleaseJson(Release("v1.2.3", "旧版更新说明")) != null) throw new Exception("Release without metadata was accepted");
if (ReleaseManifest.FromReleaseJson(Release("v1.2.3", "<!-- piik-version\n" + manifest)) != null) throw new Exception("Incomplete metadata was accepted");
try
{
    ReleaseManifest.FromReleaseJson("{\"message\":\"Not Found\"}");
    throw new Exception("Response without a tag was accepted");
}
catch (InvalidOperationException) { }
Console.WriteLine("Release metadata: 6 checks passed.");

var apiUrls = new[] { "https://proxy.test/api", "https://github.test/api" };
var manifestUrls = new[] { "https://proxy.test/version.json", "https://github.test/version.json" };
var validResponse = Release("v1.2.3", notes);
var oldResponse = Release("v1.2.3", "旧版更新说明");
var wrongVersion = Release("v1.2.4", notes);

async Task CheckFetch(Func<string, (HttpStatusCode status, string body)> respond, string[] expectedUrls, bool succeeds)
{
    using var handler = new FakeHandler(respond);
    using var client = new HttpClient(handler);
    var errors = new List<string>();
    var result = await NativeComponent.FetchMetadataAsync(client, apiUrls, manifestUrls, errors);
    if ((result != null) != succeeds || (result != null && (result.File != "native-volc-v1.2.3.zip" || result.Size != 123)))
        throw new Exception("Unexpected native component metadata");
    if (string.Join("|", handler.Requests) != string.Join("|", expectedUrls)) throw new Exception("Incorrect metadata fallback order");
    if (!succeeds && errors.Count != expectedUrls.Length) throw new Exception("Metadata errors were not recorded");
}

await CheckFetch(url => (HttpStatusCode.OK, validResponse), new[] { apiUrls[0] }, true);
await CheckFetch(url => url == apiUrls[0] ? (HttpStatusCode.ServiceUnavailable, "") : (HttpStatusCode.OK, validResponse), apiUrls, true);
await CheckFetch(url => (HttpStatusCode.OK, url.EndsWith("/api") ? oldResponse : manifest), new[] { apiUrls[0], apiUrls[1], manifestUrls[0] }, true);
await CheckFetch(url => url == apiUrls[0] ? (HttpStatusCode.BadGateway, "") :
    url == apiUrls[1] ? (HttpStatusCode.OK, wrongVersion) :
    url == manifestUrls[0] ? (HttpStatusCode.NotFound, "") : (HttpStatusCode.OK, manifest),
    new[] { apiUrls[0], apiUrls[1], manifestUrls[0], manifestUrls[1] }, true);
await CheckFetch(url => (HttpStatusCode.ServiceUnavailable, ""), new[] { apiUrls[0], apiUrls[1], manifestUrls[0], manifestUrls[1] }, false);
Console.WriteLine("Native metadata requests: 5 checks passed.");

var now = DateTime.UtcNow;
var stale = now.AddMinutes(-6);
var recentFailure = now.AddSeconds(-30);
if (!NativeComponent.ShouldUseCachedMetadata(false, true, stale, recentFailure, now)) throw new Exception("Stale cache was not reused during backoff");
if (!NativeComponent.ShouldUseCachedMetadata(false, false, stale, recentFailure, now)) throw new Exception("Failure without cache was not backed off");
if (NativeComponent.ShouldUseCachedMetadata(false, true, stale, now.AddSeconds(-61), now)) throw new Exception("Expired backoff was reused");
if (NativeComponent.ShouldUseCachedMetadata(true, true, now, recentFailure, now)) throw new Exception("Forced refresh was backed off");
if (!NativeComponent.ShouldUseCachedMetadata(false, true, now.AddMinutes(-4), default, now)) throw new Exception("Fresh cache was ignored");
Console.WriteLine("Native metadata cache: 5 checks passed.");

sealed class FakeHandler(Func<string, (HttpStatusCode status, string body)> respond) : HttpMessageHandler
{
    public List<string> Requests { get; } = new List<string>();

    protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken token)
    {
        var url = request.RequestUri!.ToString();
        Requests.Add(url);
        if (url.EndsWith("/api") && !request.Headers.Accept.ToString().Contains("application/vnd.github+json"))
            throw new Exception("Missing GitHub API Accept header");
        var (status, body) = respond(url);
        return Task.FromResult(new HttpResponseMessage(status) { Content = new StringContent(body) });
    }
}
