using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Net.Http;
using System.Threading;
using System.Threading.Tasks;
using Microsoft.Web.WebView2.Core;

namespace PiikRTC
{
    internal interface IBridgeHost
    {
        void ShowSetup(string error);
        void NavigateServer(string url);
        void SubmitAuth(string userName, string password, bool remember);
        void CancelAuth();
        AppConfig Config { get; }
        string ServerUrl { get; }
    }

    internal sealed class Bridge
    {
        private readonly IBridgeHost _host;
        private readonly CoreWebView2 _core;
        private readonly SynchronizationContext _uiContext;
        private SourceListResult _lastList;
        private DesktopSource _selected;
        private IntPtr _minimizedWindow;
        private bool _setupMode;
        private IVideoCapture _video;
        private string _videoMode;
        private volatile bool _nativeVideo;
        private AudioProcessHost _audio;
        private readonly NativeRtc _nativeRtc;
        private readonly object _bufferGate = new object();
        private readonly List<CoreWebView2SharedBuffer> _freeBuffers = new List<CoreWebView2SharedBuffer>();
        private readonly Dictionary<int, CoreWebView2SharedBuffer> _inFlightBuffers = new Dictionary<int, CoreWebView2SharedBuffer>();
        private int _nextBufferId;
        private int _pendingRawFrames;
        private long _rawPosted;
        private long _rawDroppedPending;
        private long _rawDroppedBuffer;
        private int _pendingNativeFrames;
        private long _nativePosted;
        private long _nativeDropped;
        private long _nativeSeq;
        private long _nativePushOk;
        private long _nativePushWarn;
        private long _nativePushError;
        private System.Threading.Timer _rawStats;

        public Bridge(IBridgeHost host, CoreWebView2 core)
        {
            _host = host;
            _core = core;
            _nativeRtc = new NativeRtc();
            _nativeRtc.Frame += PostNativeFrame;
            _uiContext = SynchronizationContext.Current;
            _rawStats = new System.Threading.Timer(LogRawStats, null, 2000, 2000);
        }

        public bool SetupMode
        {
            get { return _setupMode; }
            set { _setupMode = value; }
        }

        private string ServerOrigin
        {
            get
            {
                var url = _host.ServerUrl;
                if (string.IsNullOrWhiteSpace(url)) return "";
                try { return new Uri(url).GetLeftPart(UriPartial.Authority); } catch { return ""; }
            }
        }

        private static bool IsSetupSource(string source)
        {
            return !string.IsNullOrEmpty(source) && source.StartsWith("https://piik.setup/", StringComparison.OrdinalIgnoreCase);
        }

        private bool IsTrustedSource(string source)
        {
            var origin = ServerOrigin;
            if (string.IsNullOrEmpty(origin) || string.IsNullOrEmpty(source)) return false;
            return source.StartsWith(origin + "/", StringComparison.OrdinalIgnoreCase) || string.Equals(source, origin, StringComparison.OrdinalIgnoreCase);
        }

        public async void HandleMessage(object sender, CoreWebView2WebMessageReceivedEventArgs eventArgs)
        {
            var source = eventArgs.Source ?? "";
            Dictionary<string, object> request;
            try { request = SimpleJson.ParseObject(eventArgs.WebMessageAsJson); }
            catch (Exception exception) { Log.Write("bridge parse failed: " + exception.Message); return; }

            var id = GetInt(request, "id");
            var type = GetString(request, "type");
            if (type == "ui-dismiss") return;
            var payload = request.TryGetValue("payload", out var payloadValue) ? payloadValue as Dictionary<string, object> : null;
            if (payload == null) payload = new Dictionary<string, object>();

            if (type == "video-frame-consumed")
            {
                if (!IsTrustedSource(source)) return;
                ReleaseSharedBuffer(GetInt(request, "bufferId"));
                return;
            }

            if (!Authorize(source, type, out var denial))
            {
                Reply(id, false, null, denial);
                return;
            }

            try
            {
                var result = await Dispatch(type, payload);
                Reply(id, true, result, null);
            }
            catch (Exception exception)
            {
                Log.Write("bridge '" + type + "' failed: " + exception);
                Reply(id, false, null, exception.Message);
            }
        }

        private bool Authorize(string source, string type, out string error)
        {
            error = null;
            if (IsSetupSource(source))
            {
                if (type == "setServer" || type == "cancelSetup" || type == "getConfig"
                    || type == "submitAuth" || type == "cancelAuth") return true;
                error = "设置页不能访问桌面采集功能。";
                return false;
            }
            if (IsTrustedSource(source)) return true;
            error = "不受信任的页面请求。";
            return false;
        }

        private async Task<object> Dispatch(string type, Dictionary<string, object> payload)
        {
            switch (type)
            {
                case "nativeComponent":
                {
                    var nativeOperation = GetString(payload, "operation");
                    if (nativeOperation == "status") return (await NativeComponent.GetStatusAsync(GetBool(payload, "force"), GetBool(payload, "local"))).ToJson();
                    if (nativeOperation == "install")
                    {
                        var progress = new Progress<NativeComponentProgress>(value => Post(new Dictionary<string, object>
                        {
                            ["type"] = "native-component-progress",
                            ["phase"] = value.Phase,
                            ["percent"] = value.Percent,
                            ["received"] = value.Received,
                            ["total"] = value.Total,
                        }));
                        return (await NativeComponent.InstallAsync(progress, CancellationToken.None)).ToJson();
                    }
                    throw new InvalidOperationException("未知的原生组件操作：" + nativeOperation);
                }
                case "nativeRtc":
                    var operation = GetString(payload, "operation");
                    if (operation == "prepare" || operation == "start")
                    {
                        var selected = FindSource(GetString(payload, "sourceId"));
                        if (selected == null) throw new InvalidOperationException("共享来源已失效，请重新选择。");
                        _selected = selected;
                    }
                    if (operation == "start")
                    {
                        // Escape hatch for A/B testing and rollback.
                        if (GetBool(payload, "externalVideo")
                            && string.Equals(Environment.GetEnvironmentVariable("PIIK_NATIVE_INTERNAL"), "1", StringComparison.Ordinal))
                            payload["externalVideo"] = false;
                        if (GetBool(payload, "externalVideo"))
                        {
                            try
                            {
                                // Oopz-style: WGC capture in the host, the native SDK
                                // only encodes and publishes the pushed BGRA frames.
                                var started = StartVideo(new Dictionary<string, object>
                                {
                                    ["raw"] = true,
                                    ["push"] = true,
                                    ["width"] = GetInt(payload, "width"),
                                    ["height"] = GetInt(payload, "height"),
                                    ["fps"] = GetInt(payload, "fps"),
                                });
                                // WGC may round the target to the source aspect/size;
                                // configure the encoder for the frames we actually push.
                                if (started.TryGetValue("width", out var actualWidth) && started.TryGetValue("height", out var actualHeight))
                                {
                                    payload["width"] = Convert.ToInt32(actualWidth, System.Globalization.CultureInfo.InvariantCulture);
                                    payload["height"] = Convert.ToInt32(actualHeight, System.Globalization.CultureInfo.InvariantCulture);
                                }
                            }
                            catch (Exception exception)
                            {
                                Log.Write("WGC native source unavailable, falling back to SDK capture: " + exception.Message);
                                StopVideo();
                                payload["externalVideo"] = false;
                            }
                        }
                        if (!GetBool(payload, "externalVideo") && _selected != null && _selected.Kind == "window" && _selected.Hwnd != 0)
                        {
                            var previous = Win32.GetForegroundWindow();
                            var source = new IntPtr(_selected.Hwnd);
                            var minimized = Win32.IsIconic(source);
                            try
                            {
                                var result = _nativeRtc.Command(payload, _selected);
                                // The SDK's window capturer brings the source window to the
                                // foreground; put focus/z-order back without touching capture.
                                RestoreSharedWindow(previous, source, minimized);
                                return result;
                            }
                            catch { StopVideo(); throw; }
                        }
                        try { return _nativeRtc.Command(payload, _selected); }
                        catch { StopVideo(); throw; }
                    }
                    if (operation == "stop" || operation == "leave")
                    {
                        StopVideo();
                        return _nativeRtc.Command(payload, _selected);
                    }
                    return _nativeRtc.Command(payload, _selected);
                case "capabilities":
                    return SourceList.Capabilities();

                case "listSources":
                    var listWatch = Stopwatch.StartNew();
                    Log.Write("listSources begin");
                    _lastList = await Task.Run(() => SourceList.List());
                    Log.Write("listSources: " + _lastList.Sources.Count + " sources, " + listWatch.ElapsedMilliseconds + "ms");
                    return _lastList.ToJson();

                case "selectSource":
                {
                    var id = GetString(payload, "id");
                    var source = FindSource(id);
                    if (source == null) throw new InvalidOperationException("共享来源已失效，请刷新后重新选择。");
                    _selected = source;
                    return new Dictionary<string, object>
                    {
                        ["ok"] = true,
                        ["kind"] = source.Kind,
                        ["hwnd"] = source.Hwnd == 0 ? (object)null : source.Hwnd,
                        ["pid"] = source.Pid <= 0 ? (object)null : source.Pid,
                        ["appName"] = string.IsNullOrEmpty(source.AppName) ? null : source.AppName,
                        ["voice"] = source.Voice,
                    };
                }

                case "clearSource":
                    if (_video == null) _selected = null;
                    return new Dictionary<string, object> { ["ok"] = true };

                case "startVideo":
                    return StartVideo(payload);

                case "stopVideo":
                    StopVideo();
                    return new Dictionary<string, object> { ["ok"] = true };

                case "startAudio":
                    return StartAudio(payload);

                case "stopAudio":
                    StopAudio();
                    return new Dictionary<string, object> { ["ok"] = true };

                case "getConfig":
                    return new Dictionary<string, object>
                    {
                        ["serverUrl"] = _host.ServerUrl,
                        ["version"] = typeof(Bridge).Assembly.GetName().Version.ToString(3),
                        ["desktop"] = true,
                        ["platform"] = "win32",
                    };

                case "checkUpdate":
                {
                    var update = await UpdateChecker.CheckForUpdateAsync(GetBool(payload, "manual"));
                    return new Dictionary<string, object>
                    {
                        ["status"] = update.State,
                        ["currentVersion"] = update.CurrentVersion ?? "",
                        ["latestVersion"] = update.LatestVersion ?? "",
                        ["downloaded"] = update.Downloaded,
                        ["error"] = update.Error ?? "",
                    };
                }

                case "installUpdate":
                {
                    var started = UpdateChecker.StartInstall(
                        new Progress<DownloadProgress>(value => Post(new Dictionary<string, object>
                        {
                            ["type"] = "update-progress",
                            ["phase"] = value.Phase.Length > 0 ? value.Phase : value.Percent < 0 ? "preparing" : value.Percent >= 100 ? "starting" : "downloading",
                            ["percent"] = value.Percent,
                            ["bytesPerSecond"] = value.BytesPerSecond,
                        })),
                        message => Post(new Dictionary<string, object>
                        {
                            ["type"] = "update-error",
                            ["message"] = message,
                        }));
                    if (!started) throw new InvalidOperationException("更新已在进行中。");
                    return new Dictionary<string, object> { ["ok"] = true };
                }

                case "setServer":
                    return await SetServer(GetString(payload, "url"));

                case "cancelSetup":
                    if (string.IsNullOrWhiteSpace(_host.Config.ServerUrl)) return new Dictionary<string, object> { ["ok"] = false };
                    _host.NavigateServer(_host.Config.ServerUrl);
                    return new Dictionary<string, object> { ["ok"] = true };

                case "submitAuth":
                    _host.SubmitAuth(GetString(payload, "username"), GetString(payload, "password"), GetBool(payload, "remember"));
                    return new Dictionary<string, object> { ["ok"] = true };

                case "cancelAuth":
                    _host.CancelAuth();
                    return new Dictionary<string, object> { ["ok"] = true };

                default:
                    throw new InvalidOperationException("未知的桌面请求：" + type);
            }
        }

        private async void RestoreSharedWindow(IntPtr previous, IntPtr source, bool minimized)
        {
            if (previous == IntPtr.Zero || previous == source) return;
            for (var attempt = 0; attempt < 20; attempt++)
            {
                try { await Task.Delay(attempt == 0 ? 120 : 150); } catch { return; }
                try
                {
                    if (minimized && attempt == 0) Win32.ShowWindow(source, Win32.SwMinimize);
                    if (Win32.GetForegroundWindow() == source)
                    {
                        BringToForeground(previous);
                        Win32.SetWindowPos(source, previous, 0, 0, 0, 0, Win32.SwpNomove | Win32.SwpNosize | Win32.SwpNoactivate);
                    }
                }
                catch { }
            }
        }

        private static void BringToForeground(IntPtr target)
        {
            var foreground = Win32.GetForegroundWindow();
            var foregroundThread = Win32.GetWindowThreadProcessId(foreground, out _);
            var currentThread = Win32.GetCurrentThreadId();
            var attached = foregroundThread != 0 && foregroundThread != currentThread && Win32.AttachThreadInput(currentThread, foregroundThread, true);
            try { Win32.SetForegroundWindow(target); }
            finally { if (attached) Win32.AttachThreadInput(currentThread, foregroundThread, false); }
        }

        private DesktopSource FindSource(string id)
        {
            if (_lastList == null) return null;
            foreach (var source in _lastList.Sources)
            {
                if (string.Equals(source.Id, id, StringComparison.Ordinal)) return source;
            }
            return null;
        }

        private Dictionary<string, object> StartVideo(Dictionary<string, object> payload)
        {
            if (_selected == null) throw new InvalidOperationException("请先选择要共享的程序或屏幕。");
            var width = GetInt(payload, "width");
            var height = GetInt(payload, "height");
            var fps = GetInt(payload, "fps");
            if (fps <= 0) fps = 30;
            if (fps > 60) fps = 60;
            var push = GetBool(payload, "push");
            StopVideo();
            _nativeVideo = push;
            PrepareMinimizedWindow();

            var wantRaw = GetBool(payload, "raw")
                && width > 0 && height > 0
                && (long)width * height <= (push ? 4096L * 2160L : 1920L * 1080L)
                && fps <= 60
                && WgcCapture.IsSupported()
                && (push || SupportsSharedBuffers());
            if (wantRaw)
            {
                var capture = new WgcCapture(_selected, width, height, fps, PostRawFrame, EndVideo, captureCursor: true, repeatIdle: push);
                try
                {
                    capture.Start();
                    _video = capture;
                    _videoMode = "raw";
                }
                catch (Exception exception)
                {
                    Log.Write("WGC unavailable, falling back to JPEG: " + exception);
                    try { capture.Stop(); } catch { }
                }
            }
            if (_video == null && push) throw new InvalidOperationException("当前系统或窗口不支持 WGC 采集，无法使用原生视频源。");
            if (_video == null)
            {
                var capture = new VideoCapture(_selected, width, height, fps,
                    frame => Post(new Dictionary<string, object>
                    {
                        ["type"] = "video-frame",
                        ["data"] = Convert.ToBase64String(frame.Data),
                        ["width"] = frame.Width,
                        ["height"] = frame.Height,
                        ["seq"] = frame.Sequence,
                    }),
                    info => Post(new Dictionary<string, object>
                    {
                        ["type"] = "video-ended",
                        ["info"] = new Dictionary<string, object> { ["code"] = info.Code, ["message"] = info.Message },
                    }));
                capture.Start();
                _video = capture;
                _videoMode = "jpeg";
            }
            Log.Write("video start: mode=" + _videoMode + " " + _video.Width + "x" + _video.Height + " fps=" + fps);
            return new Dictionary<string, object>
            {
                ["ok"] = true,
                ["width"] = _video.Width,
                ["height"] = _video.Height,
                ["mode"] = _videoMode,
            };
        }

        private bool SupportsSharedBuffers()
        {
            try
            {
                var version = _core.Environment?.BrowserVersionString ?? "";
                return int.TryParse(version.Split('.')[0], out var major) && major >= 93;
            }
            catch { return false; }
        }

        private void EndVideo(VideoEndedInfo info)
        {
            Post(new Dictionary<string, object>
            {
                ["type"] = "video-ended",
                ["info"] = new Dictionary<string, object> { ["code"] = info.Code, ["message"] = info.Message },
            });
        }

        private void PostRawFrame(RawVideoFrame frame)
        {
            if (frame == null || frame.Data == null) return;
            if (_nativeVideo)
            {
                int result;
                try { result = _nativeRtc.PushVideo(frame); }
                catch { result = -1; }
                if (result == -202) Interlocked.Increment(ref _nativePushWarn);
                else if (result < 0 && result != -1000) Interlocked.Increment(ref _nativePushError);
                else if (result >= 0) Interlocked.Increment(ref _nativePushOk);
                // The WGC frame is retained by the capture for idle repeats, so it
                // is still valid when the preview copy runs on the UI thread.
                PostPreviewFrame(frame);
                return;
            }
            if (Interlocked.Increment(ref _pendingRawFrames) > 2)
            {
                Interlocked.Increment(ref _rawDroppedPending);
                Interlocked.Decrement(ref _pendingRawFrames);
                frame.Release?.Invoke();
                return;
            }
            if (_uiContext == null)
            {
                try { ShareRawFrame(frame); }
                finally
                {
                    frame.Release?.Invoke();
                    Interlocked.Decrement(ref _pendingRawFrames);
                }
                return;
            }
            _uiContext.Post(_ =>
            {
                try { ShareRawFrame(frame); }
                finally
                {
                    frame.Release?.Invoke();
                    Interlocked.Decrement(ref _pendingRawFrames);
                }
            }, null);
        }

        /// <summary>
        /// Delivers the captured frame to the page for the local share preview.
        /// The SDK's local sink does not reliably deliver externally pushed frames,
        /// so the preview consumes the host capture instead.
        /// </summary>
        private void PostPreviewFrame(RawVideoFrame frame)
        {
            if (!_nativeVideo) return;
            if (Interlocked.Increment(ref _pendingRawFrames) > 2)
            {
                Interlocked.Decrement(ref _pendingRawFrames);
                Interlocked.Increment(ref _rawDroppedPending);
                return;
            }
            if (_uiContext == null)
            {
                try { ShareRawFrame(frame); }
                finally { Interlocked.Decrement(ref _pendingRawFrames); }
                return;
            }
            _uiContext.Post(_ =>
            {
                try { ShareRawFrame(frame); }
                finally { Interlocked.Decrement(ref _pendingRawFrames); }
            }, null);
        }

        private void ShareRawFrame(RawVideoFrame frame)
        {
            if (_videoMode != "raw" || _video == null) return;
            CoreWebView2SharedBuffer buffer = null;
            var bufferId = 0;
            lock (_bufferGate)
            {
                while (_freeBuffers.Count > 0)
                {
                    var candidate = _freeBuffers[_freeBuffers.Count - 1];
                    _freeBuffers.RemoveAt(_freeBuffers.Count - 1);
                    if (candidate == null) continue;
                    if (candidate.Size >= (ulong)frame.Length) { buffer = candidate; break; }
                    try { candidate.Close(); } catch { }
                }
                if (buffer == null && _freeBuffers.Count + _inFlightBuffers.Count < 4)
                {
                    try { buffer = _core.Environment.CreateSharedBuffer((ulong)frame.Length); }
                    catch (Exception exception) { Log.Write("shared buffer create failed: " + exception.Message); return; }
                }
                // Backpressure: the renderer keeps at most a few buffers in flight.
                if (buffer == null) { Interlocked.Increment(ref _rawDroppedBuffer); return; }
                bufferId = ++_nextBufferId;
                _inFlightBuffers[bufferId] = buffer;
            }
            try
            {
                using (var stream = buffer.OpenStream()) stream.Write(frame.Data, 0, frame.Length);
                var payload = new Dictionary<string, object>
                {
                    ["type"] = "video-frame-raw",
                    ["bufferId"] = bufferId,
                    ["width"] = frame.Width,
                    ["height"] = frame.Height,
                    ["stride"] = frame.Stride,
                    ["seq"] = frame.Sequence,
                    ["timestamp"] = frame.TimestampUs,
                };
                _core.PostSharedBufferToScript(buffer, CoreWebView2SharedBufferAccess.ReadOnly, SimpleJson.Stringify(payload));
                Interlocked.Increment(ref _rawPosted);
            }
            catch (Exception exception)
            {
                Log.Write("raw frame post failed: " + exception.Message);
                lock (_bufferGate)
                {
                    _inFlightBuffers.Remove(bufferId);
                    _freeBuffers.Add(buffer);
                }
            }
        }

        private void PostNativeFrame(string stream, int width, int height, int rotation, byte[] data, long timestampUs)
        {
            if (data == null || data.Length == 0 || width <= 0 || height <= 0) return;
            if (Interlocked.Increment(ref _pendingNativeFrames) > 2)
            {
                Interlocked.Decrement(ref _pendingNativeFrames);
                Interlocked.Increment(ref _nativeDropped);
                return;
            }
            if (_uiContext == null)
            {
                try { ShareNativeFrame(stream, width, height, data, timestampUs); }
                finally { Interlocked.Decrement(ref _pendingNativeFrames); }
                return;
            }
            _uiContext.Post(_ =>
            {
                try { ShareNativeFrame(stream, width, height, data, timestampUs); }
                finally { Interlocked.Decrement(ref _pendingNativeFrames); }
            }, null);
        }

        private void ShareNativeFrame(string stream, int width, int height, byte[] data, long timestampUs)
        {
            CoreWebView2SharedBuffer buffer = null;
            var bufferId = 0;
            lock (_bufferGate)
            {
                while (_freeBuffers.Count > 0)
                {
                    var candidate = _freeBuffers[_freeBuffers.Count - 1];
                    _freeBuffers.RemoveAt(_freeBuffers.Count - 1);
                    if (candidate == null) continue;
                    if (candidate.Size >= (ulong)data.Length) { buffer = candidate; break; }
                    try { candidate.Close(); } catch { }
                }
                if (buffer == null && _freeBuffers.Count + _inFlightBuffers.Count < 4)
                {
                    try { buffer = _core.Environment.CreateSharedBuffer((ulong)data.Length); }
                    catch (Exception exception) { Log.Write("native frame buffer failed: " + exception.Message); return; }
                }
                if (buffer == null) { Interlocked.Increment(ref _nativeDropped); return; }
                bufferId = ++_nextBufferId;
                _inFlightBuffers[bufferId] = buffer;
            }
            try
            {
                using (var output = buffer.OpenStream()) output.Write(data, 0, data.Length);
                var payload = new Dictionary<string, object>
                {
                    ["type"] = "native-frame",
                    ["bufferId"] = bufferId,
                    ["stream"] = stream,
                    ["width"] = width,
                    ["height"] = height,
                    ["stride"] = width,
                    ["seq"] = Interlocked.Increment(ref _nativeSeq),
                    ["timestamp"] = timestampUs,
                };
                _core.PostSharedBufferToScript(buffer, CoreWebView2SharedBufferAccess.ReadOnly, SimpleJson.Stringify(payload));
                Interlocked.Increment(ref _nativePosted);
            }
            catch (Exception exception)
            {
                Log.Write("native frame post failed: " + exception.Message);
                lock (_bufferGate)
                {
                    _inFlightBuffers.Remove(bufferId);
                    _freeBuffers.Add(buffer);
                }
            }
        }

        private void LogRawStats(object state)
        {
            var nativeOk = Interlocked.Exchange(ref _nativePushOk, 0);
            var nativeWarn = Interlocked.Exchange(ref _nativePushWarn, 0);
            var nativeError = Interlocked.Exchange(ref _nativePushError, 0);
            if (nativeOk + nativeWarn + nativeError > 0)
                Log.Write($"NATIVE video push fps={nativeOk / 2.0:F1} warnings={nativeWarn / 2.0:F1} errors={nativeError / 2.0:F1}");
            var posted = Interlocked.Exchange(ref _rawPosted, 0);
            var pending = Interlocked.Exchange(ref _rawDroppedPending, 0);
            var buffer = Interlocked.Exchange(ref _rawDroppedBuffer, 0);
            if (posted + pending + buffer == 0) return;
            Log.Write($"WEBVIEW raw fps posted={posted / 2.0:F1} dropPending={pending / 2.0:F1} dropBuffer={buffer / 2.0:F1}");
        }

        private void ReleaseSharedBuffer(int bufferId)
        {
            if (bufferId <= 0) return;
            lock (_bufferGate)
            {
                if (!_inFlightBuffers.TryGetValue(bufferId, out var buffer)) return;
                _inFlightBuffers.Remove(bufferId);
                _freeBuffers.Add(buffer);
            }
        }

        private void PrepareMinimizedWindow()
        {
            if (_selected == null || _selected.Kind != "window" || _selected.Hwnd == 0) return;
            var window = new IntPtr(_selected.Hwnd);
            if (!Win32.IsIconic(window)) return;
            var previous = Win32.GetForegroundWindow();
            // WGC cannot capture a minimized window. Restore it without taking
            // focus and keep it behind the Piik window so DWM still composes it.
            Win32.ShowWindow(window, Win32.SwShowNoActivate);
            if (previous != IntPtr.Zero && previous != window)
                Win32.SetWindowPos(window, previous, 0, 0, 0, 0, Win32.SwpNomove | Win32.SwpNosize | Win32.SwpNoactivate);
            if (Win32.GetForegroundWindow() == window) BringToForeground(previous);
            try { Win32.DwmFlush(); } catch { }
            _minimizedWindow = window;
            WatchRestoredWindow(previous, window);
        }

        private async void WatchRestoredWindow(IntPtr previous, IntPtr window)
        {
            for (var attempt = 0; attempt < 20; attempt++)
            {
                try { await Task.Delay(attempt == 0 ? 80 : 150); } catch { return; }
                if (_minimizedWindow != window || previous == IntPtr.Zero) return;
                try
                {
                    if (Win32.GetForegroundWindow() == window)
                    {
                        BringToForeground(previous);
                        Win32.SetWindowPos(window, previous, 0, 0, 0, 0, Win32.SwpNomove | Win32.SwpNosize | Win32.SwpNoactivate);
                    }
                }
                catch { }
            }
        }

        private void RestoreMinimizedWindow()
        {
            if (_minimizedWindow == IntPtr.Zero) return;
            var window = _minimizedWindow;
            _minimizedWindow = IntPtr.Zero;
            try { if (!Win32.IsIconic(window)) Win32.ShowWindow(window, Win32.SwMinimize); } catch { }
        }

        private void StopVideo()
        {
            _nativeVideo = false;
            var video = _video;
            _video = null;
            _videoMode = null;
            if (video != null) { try { video.Stop(); } catch { } }
            DisposeSharedBuffers();
            RestoreMinimizedWindow();
        }

        private void DisposeSharedBuffers()
        {
            List<CoreWebView2SharedBuffer> buffers;
            lock (_bufferGate)
            {
                buffers = new List<CoreWebView2SharedBuffer>(_freeBuffers);
                buffers.AddRange(_inFlightBuffers.Values);
                _freeBuffers.Clear();
                _inFlightBuffers.Clear();
            }
            foreach (var buffer in buffers)
            {
                try { buffer.Close(); } catch { }
            }
        }

        private Dictionary<string, object> StartAudio(Dictionary<string, object> payload)
        {
            var mode = GetString(payload, "mode");
            var pid = GetInt(payload, "pid");
            var native = GetBool(payload, "native");
            if (mode != "system" && mode != "include" && mode != "exclude") throw new InvalidOperationException("未知的音频采集模式。");
            if (mode != "system" && pid <= 0) throw new InvalidOperationException("缺少要采集的程序进程号。");
            StopAudio();
            AudioFormat format = null;
            _audio = new AudioProcessHost(
                (data, length) =>
                {
                    if (native) _nativeRtc.PushAudio(data, length, format);
                    else Post(new Dictionary<string, object>
                    {
                        ["type"] = "audio-data",
                        ["data"] = Convert.ToBase64String(data, 0, length),
                    });
                },
                info =>
                {
                    if (native) Log.Write("native audio ended: " + info.Code + " " + info.Message);
                    else Post(new Dictionary<string, object>
                    {
                        ["type"] = "audio-ended",
                        ["info"] = new Dictionary<string, object> { ["code"] = info.Code, ["message"] = info.Message },
                    });
                });
            format = _audio.Start(mode, pid);
            return new Dictionary<string, object>
            {
                ["ok"] = true,
                ["sampleRate"] = format.SampleRate,
                ["channels"] = format.Channels,
                ["bits"] = format.Bits,
                ["encoding"] = format.Encoding,
                ["blockAlign"] = format.BlockAlign,
                ["mode"] = mode,
            };
        }

        private void StopAudio()
        {
            if (_audio == null) return;
            try { _audio.Stop(); } catch { }
            _audio = null;
        }

        private async Task<Dictionary<string, object>> SetServer(string value)
        {
            if (_host.Config.ServerLocked)
                return new Dictionary<string, object> { ["ok"] = false, ["message"] = "此客户端已固定服务器地址，无法更改。" };
            string url;
            try
            {
                url = NormalizeServerUrl(value);
            }
            catch (Exception exception)
            {
                return new Dictionary<string, object> { ["ok"] = false, ["message"] = exception.Message };
            }

            try
            {
                using (var client = new HttpClient { Timeout = TimeSpan.FromSeconds(6) })
                {
                    var response = await client.GetAsync(url + "/api/config");
                    // 反向代理开启 HTTP 认证（如 nginx auth_basic）时，不带凭据的探测会拿到 401。
                    // 地址本身是通的，后续由应用内的登录页处理认证，不能当成地址错误。
                    if ((int)response.StatusCode != 401 && !response.IsSuccessStatusCode)
                    {
                        return new Dictionary<string, object> { ["ok"] = false, ["message"] = "服务器返回 " + (int)response.StatusCode + "，请检查地址。" };
                    }
                }
            }
            catch (Exception exception)
            {
                return new Dictionary<string, object> { ["ok"] = false, ["message"] = "无法连接服务器：" + exception.Message };
            }

            _host.Config.ServerUrl = url;
            _host.Config.Save();
            _host.NavigateServer(url);
            return new Dictionary<string, object> { ["ok"] = true, ["serverUrl"] = url };
        }

        public static string NormalizeServerUrl(string value)
        {
            var text = (value ?? "").Trim();
            if (text.Length == 0) throw new InvalidOperationException("请填写服务器地址。");
            Uri uri;
            if (!Uri.TryCreate(text, UriKind.Absolute, out uri)) throw new InvalidOperationException("服务器地址格式不正确。");
            if (uri.Scheme != Uri.UriSchemeHttps && uri.Scheme != Uri.UriSchemeHttp) throw new InvalidOperationException("服务器地址必须以 https:// 或 http:// 开头。");
            if (uri.Scheme == Uri.UriSchemeHttp && !(uri.IsLoopback || string.Equals(uri.Host, "localhost", StringComparison.OrdinalIgnoreCase)))
            {
                throw new InvalidOperationException("除本机地址外，请使用 HTTPS 服务器地址。");
            }
            // 只保留协议、主机和端口。WebView2 不会使用地址里的 user:pass，
            // 带用户信息的地址还会让来源校验失败；登录统一交给应用内的登录页。
            return uri.Scheme + Uri.SchemeDelimiter + uri.Authority;
        }

        public void StopAll()
        {
            StopVideo();
            StopAudio();
            _nativeRtc.Leave();
            _selected = null;
        }

        private void Post(Dictionary<string, object> message)
        {
            var json = SimpleJson.Stringify(message);
            if (_uiContext == null)
            {
                try { _core.PostWebMessageAsJson(json); }
                catch (Exception exception) { Log.Write("post failed: " + exception.Message); }
                return;
            }
            _uiContext.Post(_ =>
            {
                try { _core.PostWebMessageAsJson(json); }
                catch (Exception exception) { Log.Write("post failed: " + exception.Message); }
            }, null);
        }

        private void Reply(int id, bool ok, object result, string error)
        {
            var message = new Dictionary<string, object>
            {
                ["id"] = id,
                ["ok"] = ok,
                ["result"] = result,
                ["error"] = error,
            };
            Post(message);
        }

        internal static int GetInt(Dictionary<string, object> map, string key)
        {
            if (map == null || !map.TryGetValue(key, out var value) || value == null) return 0;
            try { return Convert.ToInt32(value); } catch { return 0; }
        }

        internal static string GetString(Dictionary<string, object> map, string key)
        {
            if (map == null || !map.TryGetValue(key, out var value) || value == null) return "";
            return Convert.ToString(value);
        }

        internal static bool GetBool(Dictionary<string, object> map, string key)
        {
            if (map == null || !map.TryGetValue(key, out var value) || value == null) return false;
            if (value is bool flag) return flag;
            try { return Convert.ToBoolean(value, System.Globalization.CultureInfo.InvariantCulture); } catch { return false; }
        }
    }
}
