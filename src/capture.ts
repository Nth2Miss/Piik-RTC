import { t } from './i18n.ts';
import type { IAgoraRTC } from 'agora-rtc-sdk-ng';
import { encoderConfig, videoOptimization, sourceContentHint, type Preferences } from './preferences.ts';
import { browserVideoTrack } from './rtc/browser.ts';
import type { LocalTrack, LocalVideoTrack } from './rtc/types.ts';

export interface CaptureTrackFactory {
  createCustomVideoTrack(config: Parameters<IAgoraRTC['createCustomVideoTrack']>[0]): LocalVideoTrack;
  createCustomAudioTrack(config: Parameters<IAgoraRTC['createCustomAudioTrack']>[0]): LocalTrack;
}
// Non-Agora adapters publish the native tracks directly and apply their own encoder settings.
export const browserCaptureTracks: CaptureTrackFactory = {
  createCustomVideoTrack({ mediaStreamTrack:track }) {
    const preview = browserVideoTrack(track);
    return {
      trackMediaType:'video', get enabled() { return track.enabled; }, getMediaStreamTrack:() => track,
      play:preview.play, stop:preview.stop, close:() => { preview.stop(); track.stop(); },
    };
  },
  createCustomAudioTrack({ mediaStreamTrack:track }) {
    return {
      trackMediaType:'audio', get enabled() { return track.enabled; }, getMediaStreamTrack:() => track,
      stop() {}, close:() => track.stop(),
    };
  },
};

export function displayOptions(p: Preferences) {
  const { width, height } = encoderConfig(p);
  const frameRate = { ideal: p.fps, max: p.fps };
  return {
    video: p.resolution === 'native' ? { frameRate } : { width: { ideal: width as number }, height: { ideal: height as number }, frameRate },
    audio: p.audio ? { echoCancellation: false, noiseSuppression: false, autoGainControl: false } : false,
    windowAudio: p.audio ? 'window' : 'exclude',
    systemAudio: p.audio ? 'include' : 'exclude',
    selfBrowserSurface: p.includeSelf ? 'include' : 'exclude',
    surfaceSwitching: 'include',
    monitorTypeSurfaces: 'include',
  };
}
export interface CapturedScreen {
  diagnostics?: () => CapturePipelineStats;
  waitForOutput?: () => Promise<void>;
  tracks: LocalTrack[];
  surface: string;
  hasAudio: boolean;
  width: number;
  height: number;
  onEnded: (callback: () => void) => void;
  close: () => void;
}
export interface CapturePipelineStats {
  path: 'generator' | 'canvas-raw' | 'canvas-jpeg';
  width: number;
  height: number;
  targetFps: number;
  received: number;
  written: number;
  dropped: number;
  errors: number;
  firstInputAt?: number;
  firstOutputAt?: number;
  lastInputAt?: number;
  lastOutputAt?: number;
  lastError?: string;
}
export function knownWindowAudioSupport(userAgent: string): boolean {
  // Older engines may ignore windowAudio and return system loopback for windows.
  // Only known Chromium versions are allowed window audio; tabs remain supported separately.
  const version = /(?:Chrome|Chromium|Edg)\/(\d+)/.exec(userAgent);
  return !!version && Number(version[1]) >= 141 && !/iPhone|iPad|CriOS/.test(userAgent);
}
export async function captureScreen(
  p: Preferences,
  sdk: CaptureTrackFactory,
  acquire: (options: ReturnType<typeof displayOptions>) => Promise<MediaStream> = options => navigator.mediaDevices.getDisplayMedia(options as DisplayMediaStreamOptions),
  windowAudioSupported = knownWindowAudioSupport(typeof navigator === 'undefined' ? '' : navigator.userAgent),
  max1080 = false,
): Promise<CapturedScreen> {
  // Call immediately from the share button, before any await that could lose activation.
  const stream = await acquire(displayOptions(p));
  const tracks: LocalTrack[] = [];
  try {
    const rawVideo = stream.getVideoTracks()[0];
    if (!rawVideo) throw new Error(t('capture.browserNoStream'));
    // Tell the browser encoder whether to favour frame rate or sharpness;
    // this matches the selected optimisation used by the RTC SDKs.
    rawVideo.contentHint = sourceContentHint(p);
    const target = encoderConfig(p);
    // getDisplayMedia uses ideal dimensions for its picker; apply hard bounds
    // after selection so a 4K display does not silently become a 4K encoder input.
    try {
      await rawVideo.applyConstraints({ frameRate:{ ideal:p.fps, max:p.fps },
        ...(p.resolution !== 'native' || max1080 ? {
          width:{ max:max1080 ? Math.min(Number(target.width), 1920) : Number(target.width) },
          height:{ max:max1080 ? Math.min(Number(target.height), 1080) : Number(target.height) },
        } : {}) });
    } catch { throw new Error(t('capture.qualityApplyFailed')); }
    if (max1080) {
      const { width, height } = rawVideo.getSettings();
      if (!width || !height || width > 1920 || height > 1080) throw new Error(t('capture.zegoOver1080p'));
    }
    const surface = rawVideo.getSettings().displaySurface || 'unknown';
    const settings = rawVideo.getSettings();
    const config = encoderConfig(p, { width: settings.width, height: settings.height });
    const video = sdk.createCustomVideoTrack({ mediaStreamTrack: rawVideo, ...config, optimizationMode: videoOptimization(p) });
    tracks.push(video);
    // Match audio to the selected source; unknown/older window captures cannot
    // fall back to system loopback. Full-screen capture may include system audio.
    const allowAudio = p.audio && (surface === 'browser' || surface === 'monitor' || (surface === 'window' && windowAudioSupported));
    for (const audio of stream.getAudioTracks()) {
      if (allowAudio && tracks.length === 1) { audio.contentHint = 'music'; tracks.push(sdk.createCustomAudioTrack({ mediaStreamTrack: audio, encoderConfig: 'music_standard' })); }
      else audio.stop();
    }
    let callback: (() => void) | undefined;
    const ended = () => callback?.();
    rawVideo.addEventListener('ended', ended);
    return {
      tracks, surface, hasAudio: tracks.length > 1,
      width: settings.width || Number(target.width), height: settings.height || Number(target.height),
      onEnded: handler => { callback = handler; if (rawVideo.readyState === 'ended') handler(); },
      close: () => {
        rawVideo.removeEventListener('ended', ended);
        for (const track of tracks) { track.stop(); track.close(); }
        for (const track of stream.getTracks()) track.stop();
      },
    };
  } catch (error) {
    for (const track of tracks) track.close();
    for (const track of stream.getTracks()) track.stop();
    throw error;
  }
}
