import { t } from '../i18n.ts';

export interface DesktopCapabilities {
  available: boolean;
  processLoopback: boolean;
  osBuild: number;
  arch?: string;
  message?: string;
}

export interface DesktopSource {
  id: string;
  name: string;
  kind: 'window' | 'screen';
  thumbnail: string;
  icon: string | null;
  displayId: string | null;
  hwnd: number | null;
  pid: number | null;
  appName: string | null;
  voice: boolean;
  minimized?: boolean;
}

export interface DesktopApp {
  pid: number;
  name: string;
  exe: string;
  title: string;
  voice: boolean;
  windows: number;
}

export interface DesktopSourceList {
  sources: DesktopSource[];
  apps: DesktopApp[];
  capabilities: DesktopCapabilities;
}

export interface DesktopAudioFormat {
  sampleRate: number;
  channels: number;
  bits: number;
  encoding: 'pcm_s16le' | 'pcm_s32le' | 'pcm_f32le' | string;
  blockAlign: number;
  mode: string;
}

export interface DesktopSelectResult {
  ok: boolean;
  kind?: 'window' | 'screen';
  hwnd?: number | null;
  pid?: number | null;
  appName?: string | null;
  voice?: boolean;
  code?: string;
  message?: string;
}

export interface DesktopAudioStartResult {
  ok: boolean;
  sampleRate?: number;
  channels?: number;
  bits?: number;
  encoding?: string;
  blockAlign?: number;
  mode?: string;
  code?: string;
  message?: string;
}

export interface DesktopVideoFrame {
  data: string;
  width: number;
  height: number;
  seq: number;
}

export interface DesktopVideoFrameRaw {
  frame: VideoFrame;
  width: number;
  height: number;
  seq: number;
}

export interface DesktopVideoStartOptions {
  sourceId: string;
  width: number;
  height: number;
  fps: number;
  native?: boolean;
  raw?: boolean;
}

export interface DesktopVideoStartResult {
  ok: boolean;
  width?: number;
  height?: number;
  mode?: 'raw' | 'jpeg';
  code?: string;
  message?: string;
}

export interface DesktopNativeComponentStatus {
  supported: boolean;
  available: boolean;
  bundled: boolean;
  updateAvailable: boolean;
  installedVersion: string;
  latestVersion: string;
  sdk: string;
  directory: string;
  size: number;
  error: string;
}

export interface DesktopNativeComponentProgress {
  phase: 'downloading' | 'verifying' | 'extracting' | 'done' | string;
  percent: number;
  received: number;
  total: number;
}

export interface DesktopUpdateStatus {
  status: 'available' | 'latest' | 'error' | 'disabled';
  currentVersion: string;
  latestVersion?: string;
  downloaded?: boolean;
  error?: string;
}

export interface DesktopUpdateProgress {
  phase: 'preparing' | 'downloading' | 'starting' | string;
  percent: number;
  bytesPerSecond: number;
}

export interface DesktopBridge {
  nativeRtc?(options: Record<string, unknown>): Promise<Record<string, unknown>>;
  nativeComponent?(options: { operation: 'status' | 'install'; force?: boolean; local?: boolean }): Promise<DesktopNativeComponentStatus>;
  isDesktop: true;
  captureMode?: 'webview2';
  platform: string;
  capabilities(): Promise<DesktopCapabilities>;
  listSources(): Promise<DesktopSourceList>;
  selectSource(id: string): Promise<DesktopSelectResult>;
  startVideo(options: DesktopVideoStartOptions): Promise<DesktopVideoStartResult>;
  stopVideo(): Promise<{ ok: boolean }>;
  onVideoFrame(handler: (frame: DesktopVideoFrame) => void): () => void;
  onVideoFrameRaw(handler: (frame: DesktopVideoFrameRaw) => void): () => void;
  onNativeFrame?(handler: (frame: { frame: VideoFrame; stream: string; width: number; height: number; seq: number }) => void): () => void;
  onNativeComponentProgress?(handler: (progress: DesktopNativeComponentProgress) => void): () => void;
  onVideoEnded(handler: (info: { code: string; message: string }) => void): () => void;
  startAudio(options: { mode: 'system' | 'include' | 'exclude'; pid?: number | null; native?: boolean }): Promise<DesktopAudioStartResult>;
  stopAudio(): Promise<{ ok: boolean }>;
  clearSource(): Promise<{ ok: boolean }>;
  onAudioData(handler: (data: Uint8Array) => void): () => void;
  onAudioEnded(handler: (info: { code: string; message: string }) => void): () => void;
  getConfig(): Promise<{ serverUrl: string; version: string; desktop: boolean; platform: string }>;
  checkUpdate?(options?: { manual?: boolean }): Promise<DesktopUpdateStatus>;
  installUpdate?(): Promise<{ ok: boolean }>;
  onUpdateProgress?(handler: (progress: DesktopUpdateProgress) => void): () => void;
  onUpdateError?(handler: (info: { message: string }) => void): () => void;
  onUpdateRequested?(handler: () => void): () => void;
  setServer(url: string): Promise<{ ok: boolean; serverUrl?: string; message?: string }>;
  cancelSetup(): Promise<{ ok: boolean }>;
}

export interface CaptureSelection {
  sourceId: string;
  kind: 'window' | 'screen';
  name: string;
  pid: number | null;
  audio: 'none' | 'system' | 'app';
  filterPid?: number | null;
  filterName?: string | null;
}

declare global {
  interface Window {
    piikDesktop?: DesktopBridge;
  }
}

export const desktopBridge: DesktopBridge | undefined = typeof window === 'undefined' ? undefined : window.piikDesktop;
export const isDesktopApp = desktopBridge?.isDesktop === true;

export function desktopAudioLabel(selection: CaptureSelection, hasAudio: boolean): string {
  if (!hasAudio || selection.audio === 'none') return t('capture.audioSummaryVideoOnly');
  if (selection.audio === 'app') return t('capture.audioSummaryApp');
  if (selection.filterPid) {
    return t('capture.audioSummarySystemFiltered', {
      target: selection.filterName || t('capture.audioSummaryVoiceApp'),
    });
  }
  return t('capture.audioSummarySystem');
}
