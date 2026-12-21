import type { UID } from 'agora-rtc-sdk-ng';
import { getAgoraSdk } from './agora-sdk';
import { browserCaptureTracks, captureScreen, type CapturedScreen, type CapturePipelineStats } from './capture';
import { captureDesktopScreen } from './desktop/capture.ts';
import { desktopAudioLabel, desktopBridge, isDesktopApp, type CaptureSelection } from './desktop/bridge.ts';
import { defaults, effectiveBitrate, normalizePreferences, ZEGO_MAX_BITRATE, type Preferences } from './preferences';
import { SourceController } from './source-controller';
import { usernameError } from './username';
import type { Participant, Room, RtcProvider } from './types';
import { RtcClient } from './rtc-client';
import type { PlaybackSnapshot } from './playback-stats';
import { ShareDiagnostics, type ShareAttemptSnapshot } from './share-diagnostics.ts';
import type { EncodingDiagnostics, StatisticsObservation } from './rtc/diagnostics';
import type { StartupRecoverySnapshot } from './rtc/volc-startup';
import { ViewerRecovery, type ViewerRecoveryRecord } from './rtc/viewer-recovery.ts';
import { hasVideoOutput } from './rtc/browser.ts';
import type { LocalTrack, LocalVideoTrack, MediaKind, RtcRemoteUser, VideoTrack, VideoPlaybackState } from './rtc/types';

export interface RoomState {
  view: 'welcome' | 'lobby' | 'room';
  name: string;
  configured: boolean;
  realtime: boolean;
  ready: boolean;
  busy: boolean;
  rooms: Room[];
  room?: Room;
  members: Participant[];
  uid?: number;
  selected?: UID;
  connected: boolean;
  connecting: boolean;
  sharing: boolean;
  video?: VideoTrack;
  connection: string;
  caption: string;
  notice?: { message: string; error: boolean };
  budgetAlert?: string;
  preferences: Preferences;
  providers: Record<RtcProvider, boolean>;
}
export interface ConnectionSnapshot {
  viewerRecovery?: ViewerRecoveryRecord;
  playbackElement?: VideoPlaybackState;
  shareId?: string;
  capturePipeline?: CapturePipelineStats;
  at: number;
  connected: boolean;
  connecting: boolean;
  connection: string;
  playback?: PlaybackSnapshot;
  room?: { id: string; isOwner: boolean; members: number };
  network?: { rtt?: number; uplinkKbps?: number; recvBitrate: number; sendBitrate: number; quality: number };
  local?: {
    startupRecovery?: StartupRecoverySnapshot;
    diagnostics?: EncodingDiagnostics;
    observation?: StatisticsObservation;
    width: number; height: number;
    captureFrameRate?: number; sendFrameRate?: number;
    codec?: string; sendBitrate: number; targetBitrate?: number;
    rtt?: number; encodeDelay?: number;
    hasAudio: boolean; surface: string;
  };
  remote?: {
    observation?: StatisticsObservation;
    uid: number; name: string;
    width: number; height: number;
    receiveFrameRate?: number; decodeFrameRate?: number; renderFrameRate?: number;
    codec?: string; receiveBitrate: number;
    packetLossRate: number; currentPacketLossRate: number;
    receiveDelay: number; transportDelay: number; endToEndDelay: number;
  };
}
export interface DiagnosticsReport {
  viewerRecovery: ViewerRecoveryRecord[];
  schemaVersion: number;
  shareAttempts: ShareAttemptSnapshot[];
  capturePipeline?: CapturePipelineStats;
  capturedAt: string;
  app: { name: string; sdk: string; secureContext: boolean; mediaRevision: string };
  environment: Record<string, unknown>;
  room: { id: string; name: string; isOwner: boolean; closesAt: number | null } | null;
  session: {
    view: string; uid?: number; selected?: number | string;
    connected: boolean; connecting: boolean; sharing: boolean;
    connection: string; members: { uid: number; name: string; sharing: boolean; isOwner: boolean }[];
  };
  preferences: Preferences;
  media: ConnectionSnapshot;
  mediaHistory: ConnectionSnapshot[];
  rtcStats: unknown;
  localVideoStats: unknown;
  remoteVideoStats: unknown;
  networkQuality: unknown;
  capture: { surface: string; hasAudio: boolean; width?: number; height?: number; tracks: { kind: string; enabled: boolean }[] } | null;
  issues: { at: string; kind: string; message: string }[];
}
class ApiError extends Error {
  constructor(message: string, readonly status: number) { super(message); }
}
export function errorText(error: unknown) {
  const e = error as { code?: string; name?: string; message?: string; msg?: string };
  if (e.code === 'PERMISSION_DENIED' || /NotAllowed|cancel|permission denied/i.test(e.message || '')) return '未获得共享权限，请重新选择要分享的画面。';
  if (e.name === 'TimeoutError') return '请求超时，请检查网络或稍后重试。';
  return e.message || e.msg || '连接失败，请稍后重试。';
}
const pageVersion = typeof __APP_VERSION__ === 'string' ? __APP_VERSION__ : '';
let desktopVersion = '';
// The page and the desktop shell update independently; send both and let the
// server gate rooms on the lower version.
const versionReady = (async () => {
  if (!isDesktopApp || typeof desktopBridge?.getConfig !== 'function') return;
  try {
    const config = await Promise.race([desktopBridge.getConfig(), new Promise<undefined>(resolve => setTimeout(() => resolve(undefined), 1500))]);
    if (config?.version) desktopVersion = config.version;
  } catch { /* 旧桌面端不提供 getConfig 时退回页面版本 */ }
})();
async function api<T>(url: string, body?: unknown, method?: string): Promise<T> {
  await versionReady;
  const response = await fetch(url, { method: method || (body === undefined ? 'GET' : 'POST'),
    headers: { 'Content-Type': 'application/json', ...(pageVersion ? { 'X-Client-Version': pageVersion } : {}), ...(desktopVersion ? { 'X-Desktop-Version': desktopVersion } : {}) }, credentials: 'same-origin',
    body: body === undefined ? undefined : JSON.stringify(body), signal: AbortSignal.timeout(15000) });
  const data = await response.json();
  if (!response.ok) throw new ApiError(data.error || '请求失败，请稍后重试。', response.status);
  return data;
}
export const inviteUrl = (room: Room) => `${location.origin}/#room=${room.id}`;

/** Agora owns transport. Piik components consume this store through React. */
export function createRoomService() {
  const client = new RtcClient();
  let preferences = { ...defaults }, name = '';
  try { preferences = normalizePreferences(JSON.parse(localStorage.getItem('screen-preferences') || '{}')); name = localStorage.getItem('screen-display-name') || ''; } catch { /* optional storage */ }
  let state: RoomState = { view:'welcome', name, configured:false, realtime:false, ready:false, busy:false, rooms:[], members:[], connected:false, connecting:false, sharing:false, connection:'准备就绪', caption:'选择成员可切换观看，你自己的共享会继续。', preferences, providers:{ agora:false, zego:false, volc:false, volc2:false } };
  const listeners = new Set<() => void>();
  const issues: { at:string; kind:string; message:string }[] = [];
  const mediaHistory: ConnectionSnapshot[] = [];
  const shareDiagnostics = new ShareDiagnostics();
  let playback: PlaybackSnapshot | undefined, playbackAt = 0;
  let lastCapturePipeline: CapturePipelineStats | undefined;
  const redact = (value: string) => value
    .replace(/((?:token|sessionKey|inviteKey|appId|password|secret)\s*[=:]\s*)[^\s,;&"']+/gi, '$1[redacted]')
    .replace(/eyJ[A-Za-z0-9_-]+\.[A-Za-z0-9_-]+\.[A-Za-z0-9_-]+/g, '[token]');
  function recordIssue(kind: string, message: string) {
    issues.push({ at:new Date().toISOString(), kind, message:redact(String(message)).slice(0, 500) });
    if (issues.length > 50) issues.shift();
  }
  window.addEventListener('error', event => recordIssue('window-error', event.message || '未知错误'));
  window.addEventListener('unhandledrejection', event => {
    const reason = event.reason as { message?: string } | undefined;
    recordIssue('unhandled-rejection', reason?.message || String(event.reason));
  });
  let joined = false, confirmed = false, attempt = 0, revision = 0, listRevision = 0;
  let sessionKey: string | undefined;
  let participants: Participant[] = [];
  let tracks: LocalTrack[] = [];
  let capture: CapturedScreen | undefined;
  let heartbeatTimer: ReturnType<typeof setInterval> | undefined;
  let heartbeatPending = false, renewing = false;
  let socket: WebSocket | undefined;
  let socketRetry: ReturnType<typeof setTimeout> | undefined;
  let socketDelay = 1000;
  let noticeTimer: ReturnType<typeof setTimeout> | undefined;
  // Media is joined on demand: an empty room with nothing to watch costs nothing.
  let idleTimer: ReturnType<typeof setTimeout> | undefined;
  let mediaConnecting: Promise<void> | undefined;
  let mediaLeaving: Promise<void> | undefined;
  let mediaRetryAt = 0;
  let mediaIdle = false;
  let presenceSignature = '';
  let quotaLeaseAt = 0;
  let quotaWatchdogBusy = false;
  let viewerIntentRevision = 0;
  let viewerExplicitlyCleared = false;
  let leaving = false;
  let nativeEntryGate: ((provider: RtcProvider) => Promise<boolean>) | undefined;
  let versionEntryGate: ((room: Room) => Promise<boolean>) | undefined;
  function members(): Participant[] {
    if (!joined || state.uid === undefined) return [];
    const known = new Map(participants.map(person => [person.uid, person]));
    const result: Participant[] = [{ uid:state.uid, name:state.name, sharing:tracks.length > 0, isOwner:!!state.room?.isOwner }];
    for (const uid of new Set([...known.keys(), ...client.remoteUsers.map(user => Number(user.uid))])) {
      if (uid === state.uid) continue;
      const remote = client.remoteUsers.find(user => user.uid === uid);
      const volc = state.room?.provider === 'volc' || state.room?.provider === 'volc2';
      result.push({ uid, name:known.get(uid)?.name || `成员 ${uid}`, sharing:remote ? remote.hasVideo || (volc && !!known.get(uid)?.sharing) : known.get(uid)?.sharing || false, isOwner:known.get(uid)?.isOwner || false });
    }
    return result;
  }
  function emit(patch: Partial<RoomState> = {}) {
    state = { ...state, ...patch };
    state = { ...state, members:members(), selected:source.selected, sharing:tracks.length > 0 };
    listeners.forEach(listener => listener());
    if (joined && state.room && sessionKey) {
      const signature = JSON.stringify(presencePayload());
      if (signature !== presenceSignature) {
        presenceSignature = signature;
        if (!sendPresence()) void heartbeat();
      }
    }
  }
  function notify(message: string, error = false) {
    if (error) recordIssue('notice', message);
    clearTimeout(noticeTimer); emit({ notice:{ message, error } });
    noticeTimer = setTimeout(() => emit({ notice:undefined }), 9000);
  }
  function notifyClosure(message:string) {
    if (message.includes('达到 500 分钟保护线')) emit({ budgetAlert:message });
    else notify(message, true);
  }
  function connectionSnapshot(): ConnectionSnapshot {
    const snapshot: ConnectionSnapshot = {
      viewerRecovery:viewerRecovery.export().at(-1),
      playbackElement:videoPlaybackState(),
      shareId:shareDiagnostics.shareId,
      capturePipeline:capture?.diagnostics?.() ?? lastCapturePipeline,
      at:Date.now(), connected:state.connected, connecting:state.connecting, connection:state.connection,
      playback:Date.now() - playbackAt <= 5000 ? playback : undefined,
      room:state.room ? { id:state.room.id, isOwner:state.room.isOwner, members:state.members.length } : undefined,
    };
    if (!state.connected) return snapshot;
    const watched = typeof state.selected === 'number' ? state.selected : undefined;
    try {
      const rtc = client.getRTCStats(watched);
      const quality = client.getNetworkQuality(watched);
      snapshot.network = { rtt:rtc.RTT === undefined ? undefined : Math.round(rtc.RTT), uplinkKbps:rtc.OutgoingAvailableBandwidth === undefined ? undefined : Math.round(rtc.OutgoingAvailableBandwidth),
        recvBitrate:Math.round(rtc.RecvBitrate || 0), sendBitrate:Math.round(rtc.SendBitrate || 0),
        quality:quality.uplinkNetworkQuality || quality.downlinkNetworkQuality };
    } catch { /* stats are unavailable until media connects */ }
    if (tracks.length) {
      try {
        const stats = client.getLocalVideoStats();
        snapshot.local = {
          startupRecovery:stats.startupRecovery,
          diagnostics:stats.diagnostics, observation:stats.observation,
          width:Math.round(stats.sendResolutionWidth || stats.captureResolutionWidth || 0),
          height:Math.round(stats.sendResolutionHeight || stats.captureResolutionHeight || 0),
          captureFrameRate:stats.captureFrameRate, sendFrameRate:stats.sendFrameRate,
          codec:stats.codecType, sendBitrate:Math.round(stats.sendBitrate || 0),
          targetBitrate:stats.targetSendBitrate === undefined ? undefined : Math.round(stats.targetSendBitrate),
          rtt:stats.sendRttMs === undefined ? undefined : Math.round(stats.sendRttMs), encodeDelay:stats.encodeDelay,
          hasAudio:!!capture?.hasAudio, surface:capture?.surface || 'unknown',
        };
      } catch { /* not publishing video */ }
    }
    if (state.selected !== undefined && state.selected !== state.uid) {
      try {
        const stats = client.getRemoteVideoStats()[String(state.selected)];
        if (stats) {
          const person = state.members.find(member => member.uid === state.selected);
          snapshot.remote = {
            observation:stats.observation,
            uid:Number(state.selected), name:person?.name || `成员 ${state.selected}`,
            width:Math.round(stats.receiveResolutionWidth || 0), height:Math.round(stats.receiveResolutionHeight || 0),
            receiveFrameRate:stats.receiveFrameRate, decodeFrameRate:stats.decodeFrameRate, renderFrameRate:stats.renderFrameRate,
            codec:stats.codecType, receiveBitrate:Math.round(stats.receiveBitrate || 0),
            packetLossRate:stats.packetLossRate || 0, currentPacketLossRate:stats.currentPacketLossRate || 0,
            receiveDelay:Math.round(stats.receiveDelay || 0), transportDelay:Math.round(stats.transportDelay || 0),
            endToEndDelay:Math.round(stats.end2EndDelay || 0),
          };
        }
      } catch { /* not subscribed yet */ }
    }
    return snapshot;
  }
  function collectDiagnostics(): DiagnosticsReport {
    const attempt = <T,>(read: () => T): T | { unavailable:string } => {
      try { return read(); } catch (error) { return { unavailable:errorText(error) }; }
    };
    const navigation = navigator as Navigator & { deviceMemory?: number };
    return {
      schemaVersion:3,
      viewerRecovery:viewerRecovery.export(),
      shareAttempts:shareDiagnostics.export(),
      capturedAt:new Date().toISOString(),
      capturePipeline:capture?.diagnostics?.() ?? lastCapturePipeline,
      app:{ name:'piik-rtc', mediaRevision:'2026-11-02-native-rtc-v1', sdk:client.nativeRtc ? 'volc-native 3.60.107.2100' : !state.room ? '未连接' : state.room.provider && state.room.provider !== 'agora' ? state.room.provider : `agora ${getAgoraSdk().VERSION}`, secureContext:window.isSecureContext },
      environment:{
        userAgent:navigator.userAgent, platform:navigator.platform, language:navigator.language,
        languages:[...navigator.languages], hardwareConcurrency:navigator.hardwareConcurrency,
        deviceMemory:navigation.deviceMemory,
        screen:{ width:screen.width, height:screen.height, availWidth:screen.availWidth, availHeight:screen.availHeight },
        devicePixelRatio:window.devicePixelRatio, online:navigator.onLine, visibility:document.visibilityState,
      },
      room:state.room ? { id:state.room.id, name:state.room.name, isOwner:state.room.isOwner, closesAt:state.room.closesAt } : null,
      session:{
        view:state.view, uid:state.uid, selected:state.selected,
        connected:state.connected, connecting:state.connecting, sharing:state.sharing, connection:state.connection,
        members:state.members.map(({ uid, name, sharing, isOwner }) => ({ uid, name, sharing, isOwner })),
      },
      preferences:state.preferences,
      media:connectionSnapshot(),
      mediaHistory:[...mediaHistory],
      rtcStats:state.connected ? attempt(() => client.getRTCStats(typeof state.selected === 'number' ? state.selected : undefined)) : null,
      localVideoStats:tracks.length ? attempt(() => client.getLocalVideoStats()) : null,
      remoteVideoStats:state.connected ? attempt(() => client.getRemoteVideoStats()) : null,
      networkQuality:state.connected ? attempt(() => client.getNetworkQuality(typeof state.selected === 'number' ? state.selected : undefined)) : null,
      capture:capture ? { surface:capture.surface, hasAudio:capture.hasAudio, width:capture.width, height:capture.height,
        tracks:tracks.map(track => ({ kind:track.trackMediaType, enabled:track.enabled })) } : null,
      issues:[...issues],
    };
  }
  function exportDiagnostics() {
    const blob = new Blob([JSON.stringify(collectDiagnostics(), null, 2)], { type:'application/json' });
    const url = URL.createObjectURL(blob);
    const link = document.createElement('a');
    link.href = url;
    link.download = `piik-rtc-diagnostics-${new Date().toISOString().replace(/[:.]/g, '-')}.json`;
    link.click();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
    notify('诊断信息已导出，可附在问题反馈中。');
  }
  const source = new SourceController({ client,
    remote:uid => client.remoteUsers.find(user => user.uid === uid),
    video:video => emit({ video }), empty:() => emit({ video:undefined }),
    error:error => {
      if (viewerRecovery.running || leaving) recordIssue('viewer-recovery-subscribe', errorText(error));
      else notify(`切换画面失败：${errorText(error)}`, true);
    },
  });
  function videoPlaybackState(): VideoPlaybackState | undefined {
    const video = state.video;
    return video && 'getPlaybackState' in video ? video.getPlaybackState?.() : undefined;
  }
  const viewerRecovery: ViewerRecovery = new ViewerRecovery({
    read:() => {
      const selected = source.selected;
      const intended = selected ?? viewerRecovery.targetUid;
      const expected = intended === undefined ? participants.find(person => person.sharing && person.uid !== state.uid)
        : participants.find(person => person.uid === intended && person.sharing && person.uid !== state.uid);
      const remote = expected ? client.remoteUsers.find(user => user.uid === expected.uid) : undefined;
      const playback = videoPlaybackState();
      const frameReady = playback ? hasVideoOutput(playback) : !!state.video;
      return {
        scope:joined && state.room ? `${state.room.id}:${revision}` : undefined,
        enabled:!viewerExplicitlyCleared && (state.room?.provider === 'volc' || state.room?.provider === 'volc2'),
        connected:state.connected,connecting:state.connecting,busy:state.busy,sharing:tracks.length > 0,
        visible:!document.hidden,paused:source.isPaused,leaseHealthy:quotaLeaseAt > 0 && Date.now() - quotaLeaseAt <= 60000,
        intentRevision:viewerIntentRevision,targetUid:expected?.uid,published:!!remote?.hasVideo,
        videoReady:!!remote?.hasVideo && !!remote.videoTrack && selected === expected?.uid && frameReady,
        playbackBlocked:playback?.playError === 'blocked',
      };
    },
    disconnect:() => disconnectMedia(true), connect:() => connectMedia(false), select, resubscribe:uid => select(uid, true),
    changed:record => {
      recordIssue('viewer-recovery', JSON.stringify(record));
      if (record.status === 'failed') notify('观看连接恢复失败，请重新进入房间。', true);
      else emit();
    },
  });
  source.setAudio(preferences.volume, preferences.muted);
  async function run(action: () => Promise<void>): Promise<boolean> {
    if (state.busy) return false;
    emit({ busy:true });
    try { await action(); return true; }
    catch (error) { notify(errorText(error), true); return false; }
    finally { emit({ busy:false }); }
  }
  async function select(uid?: UID, refresh = false) {
    if (uid !== undefined && !state.connected) {
      const target = members().find(person => person.uid === uid);
      if (!target?.sharing) {
        notify(uid === state.uid ? '你还没有开始共享，点击“开始共享”选择画面。' : '对方暂未共享画面。');
        return;
      }
      try { await connectMedia(); }
      catch (error) { notify(errorText(error), true); return; }
      if (!state.connected) return;
    }
    const pending = source.select(uid, refresh); emit(); await pending; emit();
  }
  function fallback() { void select(members().find(person => person.uid !== source.selected && person.sharing)?.uid); }
  async function token() {
    if (!state.room) throw new Error('请先选择房间。');
    const result = await api<{ appId:string; token:string; uid:number; sessionKey:string; room:Room; displayName:string }>(`/api/rooms/${state.room.id}/token`, { sessionKey });
    sessionKey = result.sessionKey;
    emit({ uid:result.uid, room:result.room, name:result.displayName });
    return result;
  }
  function scheduleHeartbeat() {
    clearInterval(heartbeatTimer); heartbeatTimer = undefined;
    if (!joined || socket?.readyState === WebSocket.OPEN) return;
    heartbeatTimer = setInterval(() => {
      if (socket?.readyState === WebSocket.OPEN) { clearInterval(heartbeatTimer); heartbeatTimer = undefined; return; }
      void heartbeat();
    }, 30000);
  }
  function reactToParticipants(next: Participant[]) {
    const sharer = next.find(person => person.sharing && person.uid !== state.uid);
    if (sharer) {
      cancelIdleDisconnect();
      const volc = state.room?.provider === 'volc' || state.room?.provider === 'volc2';
      if (viewerRecovery.running || viewerExplicitlyCleared || (volc && source.isPaused)) return;
      if (!state.connected && Date.now() > mediaRetryAt) {
        const intent = viewerIntentRevision, roomRevision = revision;
        void connectMedia(!volc).then(() => {
          if (!state.connected) return;
          if (volc && (intent !== viewerIntentRevision || roomRevision !== revision || viewerExplicitlyCleared || source.isPaused
            || (source.selected !== undefined && source.selected !== sharer.uid))) return;
          void select(sharer.uid);
        }).catch(() => { mediaRetryAt = Date.now() + 30000; });
      } else if (state.connected && source.selected === undefined && volc) {
        const remote = client.remoteUsers.find(user => user.uid === sharer.uid && user.hasVideo);
        if (remote) void select(remote.uid);
      }
    } else if (!tracks.length) {
      scheduleIdleDisconnect();
    }
  }
  function presencePayload() {
    const dimensions = (track: VideoTrack | LocalTrack | undefined) => {
      try { const settings = track && 'getMediaStreamTrack' in track ? track.getMediaStreamTrack().getSettings() : undefined; return { width:settings?.width || 0, height:settings?.height || 0 }; }
      catch { return { width:0, height:0 }; }
    };
    const receive = dimensions(state.video), publish = dimensions(tracks.find(track => track.trackMediaType === 'video'));
    // Keep accounting during reconnection while a published or selected stream may still be billed.
    return { sharing:tracks.length > 0, media:{ connected:state.connected || state.connecting || tracks.length > 0 || source.selected !== undefined, selected:typeof source.selected === 'number' ? source.selected : undefined,
      width:receive.width, height:receive.height, publishWidth:publish.width, publishHeight:publish.height, pulls:client.zegoPulls } };
  }
  function sendPresence() {
    if (!socket || socket.readyState !== WebSocket.OPEN || !state.room) return false;
    socket.send(JSON.stringify({ type:'presence', ...presencePayload() }));
    return true;
  }
  function openSocket() {
    if (!state.realtime || !joined || !state.room || !sessionKey || socket) return;
    const roomId = state.room.id;
    const ws = new WebSocket(`${location.protocol === 'https:' ? 'wss' : 'ws'}://${location.host}/ws`);
    socket = ws;
    ws.onopen = () => {
      if (ws !== socket) { ws.close(); return; }
      socketDelay = 1000;
      clearInterval(heartbeatTimer); heartbeatTimer = undefined;
      if (joined && sessionKey) { ws.send(JSON.stringify({ type:'subscribe', roomId, sessionKey })); sendPresence(); }
    };
    ws.onmessage = event => {
      if (ws !== socket) return;
      let message: { type?: string; participants?: Participant[]; room?: Room; reason?:string; quotaHealthy?:boolean };
      try { message = JSON.parse(String(event.data)); } catch { return; }
      if (message.type === 'room' && message.room?.id === state.room?.id && Array.isArray(message.participants)) {
        if (message.quotaHealthy) quotaLeaseAt = Date.now();
        participants = message.participants;
        emit({ room:message.room });
        reactToParticipants(message.participants);
      } else if (message.type === 'quota-lease') {
        quotaLeaseAt = Date.now();
      } else if (message.type === 'closed') {
        closeSocket();
        notifyClosure(message.reason || '房间已关闭，请选择其他房间。');
        void leave().then(() => refreshRooms());
      } else if (message.type === 'expired') {
        closeSocket();
        notify('会话已失效，请重新进入房间。', true);
        void leave().then(() => refreshRooms());
      }
    };
    ws.onclose = () => {
      if (socket === ws) socket = undefined;
      if (!joined) return;
      scheduleHeartbeat();
      if (socketRetry) return;
      socketRetry = setTimeout(() => { socketRetry = undefined; openSocket(); }, socketDelay);
      socketDelay = Math.min(socketDelay * 2, 30000);
    };
    ws.onerror = () => { ws.close(); };
  }
  function closeSocket() {
    clearTimeout(socketRetry); socketRetry = undefined;
    const ws = socket; socket = undefined;
    if (ws) { ws.onclose = null; ws.close(); }
  }
  async function heartbeat() {
    if (!joined || !state.room || !sessionKey || heartbeatPending) return;
    if (sendPresence()) return;
    const id = state.room.id, key = sessionKey, version = revision;
    heartbeatPending = true;
    try {
      const result = await api<{ participants:Participant[]; room:Room; quotaHealthy:boolean }>(`/api/rooms/${id}/presence`, { sessionKey:key, ...presencePayload() });
      if (version !== revision || key !== sessionKey) return;
      if (result.quotaHealthy) quotaLeaseAt = Date.now();
      participants = result.participants; emit({ room:result.room });
      reactToParticipants(result.participants);
    } catch (error) {
      if (version === revision && key === sessionKey && error instanceof ApiError && [403,404].includes(error.status)) {
        notifyClosure(errorText(error)); await leave(); await refreshRooms();
      }
    } finally { heartbeatPending = false; }
  }
  function cancelIdleDisconnect() {
    clearTimeout(idleTimer); idleTimer = undefined;
  }
  function scheduleIdleDisconnect() {
    if (idleTimer || !joined || !state.connected || tracks.length) return;
    idleTimer = setTimeout(() => {
      idleTimer = undefined;
      if (!joined || !state.connected || tracks.length) return;
      if (client.remoteUsers.some(user => user.hasVideo)) return;
      void disconnectMedia();
    }, 60_000);
  }
  async function disconnectMedia(strict = false) {
    if (!joined || !state.connected || tracks.length) return;
    mediaIdle = true;
    emit({ connected:false });
    mediaLeaving = (async () => {
      await source.select(undefined);
      try { await client.leave(); } catch (error) { if (strict) throw error; }
      emit({ video:undefined, connection:'等待共享' });
    })();
    try { await mediaLeaving; } finally { mediaLeaving = undefined; }
  }
  async function connectMedia(autoSelect = true) {
    if (!joined) return;
    if (mediaLeaving) await mediaLeaving;
    if (!joined || state.connected) return;
    if (mediaConnecting) return mediaConnecting;
    const current = ++attempt;
    mediaIdle = false;
    emit({ connecting:true });
    mediaConnecting = (async () => {
      let timer: ReturnType<typeof setTimeout> | undefined;
      try {
        const result = await token();
        if (current !== attempt || !joined) return;
        await Promise.race([client.join(result.appId, state.room!.id, result.token, result.uid), new Promise<never>((_, reject) => {
          timer = setTimeout(() => reject(new Error('媒体连接超时，请检查网络后重试。')), 25000);
        })]);
        if (current !== attempt || !joined) return;
        cancelIdleDisconnect(); mediaRetryAt = 0;
        emit({ connected:true });
        const first = source.selected ?? client.remoteUsers.find(user => user.hasVideo)?.uid;
        if (autoSelect && first !== undefined) void select(first);
      } catch (error) {
        if (current !== attempt) return;
        await source.select(undefined); await client.leave().catch(() => {});
        emit({ connected:false }); throw error;
      } finally { clearTimeout(timer); if (current === attempt) emit({ connecting:false }); }
    })();
    try { await mediaConnecting; } finally { mediaConnecting = undefined; }
  }
  async function stop(switchSource = true) {
    if (shareDiagnostics.shareId) {
      mediaHistory.push(connectionSnapshot());
      if (mediaHistory.length > 120) mediaHistory.shift();
      shareDiagnostics.finish(shareDiagnostics.shareId, 'stopped', capture?.diagnostics?.());
    }
    const old = tracks; tracks = [];
    if (state.uid !== undefined) source.setLocal(state.uid);
    if (source.selected === state.uid) await source.select(switchSource ? members().find(person => person.uid !== state.uid && person.sharing)?.uid : undefined);
    if (old.length) {
      try { if (state.connected) await client.unpublish(old); } catch { /* release capture anyway */ }
      if (capture) capture.close(); else old.forEach(track => { track.stop(); track.close(); });
      capture = undefined;
    }
    emit({ caption:'你的共享已停止，其他成员的共享继续进行。' });
    if (switchSource && state.connected && !client.remoteUsers.some(user => user.hasVideo)) scheduleIdleDisconnect();
    if (switchSource) void heartbeat();
  }
  async function leave() {
    leaving = true;
    viewerRecovery.cancel();
    closeSocket();
    attempt++; revision++; clearInterval(heartbeatTimer); heartbeatTimer = undefined;
    cancelIdleDisconnect(); mediaIdle = false; source.setPaused(false);
    const room = state.room, key = sessionKey;
    try {
      if (mediaLeaving) await mediaLeaving.catch(() => {});
      await stop(false); await source.select(undefined);
      cancelIdleDisconnect();
      await client.leave();
    }
    finally {
      leaving = false;
      joined = false; participants = []; sessionKey = undefined; presenceSignature = ''; quotaLeaseAt = 0;
      if (room && key) await api(`/api/rooms/${room.id}/leave`, { sessionKey:key }).catch(() => {});
      history.replaceState(null, '', '/');
      emit({ view:'lobby', room:undefined, uid:undefined, video:undefined, connected:false, connecting:false });
    }
  }
  async function enter(room: Room) {
    if (!confirmed || (joined && state.room?.id === room.id)) return;
    if (versionEntryGate) {
      try { if (!(await versionEntryGate(room))) return; }
      catch { /* the gate is optional; never block entry on it */ }
      if (!confirmed) return;
    }
    if (room.joinable === false) throw new Error(`该房间需要 Piik-RTC v${room.minVersion} 或更高版本，请更新后再进入。`);
    const provider = room.provider || 'agora';
    if (nativeEntryGate) {
      try { if (!(await nativeEntryGate(provider))) return; }
      catch { /* the gate is optional; never block entry on it */ }
      if (!confirmed) return;
    }
    if (joined) await leave();
    leaving = false;
    viewerRecovery.reset();
    viewerExplicitlyCleared = false;
    await client.setProvider(provider);
    if (provider === 'agora') getAgoraSdk().onAutoplayFailed = () => { notify('点击页面可开启当前共享的声音。'); document.addEventListener('click', () => source.resumeAudio(), { once:true }); };
    mediaHistory.length = 0; playback = undefined;
    emit({ room });
    try {
      await token(); joined = true; revision++; participants = []; mediaIdle = true; quotaLeaseAt = Date.now();
      emit({ view:'room', connection:'等待共享', caption:'选择成员可切换观看，你自己的共享会继续。' });
      history.replaceState(null, '', `/#room=${room.id}`);
      await heartbeat();
      if (!joined) return;
      scheduleHeartbeat();
      openSocket();
    } catch (error) { emit({ view:'lobby', room:undefined }); throw error; }
  }
  async function refreshRooms() {
    if (!confirmed) return;
    const current = ++listRevision;
    const result = await api<{ rooms:Room[] }>('/api/rooms');
    if (current !== listRevision) return;
    const active = result.rooms.find(room => room.id === state.room?.id);
    if (state.room && !active && !state.busy) {
      let reason = '房间已关闭，请选择其他房间。';
      try { await api<Room>(`/api/rooms/${state.room.id}`); } catch (error) { reason = errorText(error); }
      await leave(); notifyClosure(reason);
    }
    emit({ rooms:result.rooms, ...(active ? { room:active } : {}) });
  }
  async function confirm(value: string) {
    const trimmed = value.trim();
    const invalid = usernameError(trimmed);
    if (invalid) throw new Error(invalid);
    const profile = await api<{name:string}>('/api/profile', { name:trimmed.slice(0, 24) });
    confirmed = true; emit({ name:profile.name, view:'lobby' });
    try { localStorage.setItem('screen-display-name', profile.name); } catch { /* optional storage */ }
    await refreshRooms();
    const id = new URLSearchParams(location.hash.slice(1)).get('room');
    if (id && /^[a-f0-9]{12}$/.test(id)) await enter(await api<Room>(`/api/rooms/${id}`));
  }
  async function activateNativeRtc() {
    const provider = state.room?.provider;
    if (!joined || (provider !== 'volc' && provider !== 'volc2')) throw new Error('当前房间未使用火山引擎。');
    if (state.sharing) throw new Error('请先停止共享，再启用原生组件。');
    const pending = mediaConnecting;
    if (pending) { try { await pending; } catch { /* connection failure is handled by connectMedia */ } }
    if (!joined || state.room?.provider !== provider) throw new Error('房间已退出，原生组件将在下次进房时生效。');
    if (state.sharing) throw new Error('请先停止共享，再启用原生组件。');
    if (state.connecting) throw new Error('媒体正在连接，请稍后再启用原生组件。');
    const wasConnected = state.connected;
    if (wasConnected) await disconnectMedia();
    await client.setProvider(provider);
    if (!client.nativeRtc) throw new Error('原生组件安装后仍不可用，请重启桌面端后重试。');
    if (wasConnected) await connectMedia();
    emit({ caption:'火山原生组件已启用，下次共享将使用原生采集。' });
  }
  async function share(selection?: CaptureSelection) {
    lastCapturePipeline = undefined;
    if (!selection && (!window.isSecureContext || !navigator.mediaDevices?.getDisplayMedia)) throw new Error('请在桌面 Chrome / Edge 中，通过 localhost 或 HTTPS 共享。');
    const isZego = state.room?.provider === 'zego';
    // Zego caps screen sharing at 1080P and 10 Mbps. The desktop picker can
    // offer native/1440P and the settings can exceed 10 Mbps, so clamp here.
    const requestedBitrate = effectiveBitrate(state.preferences);
    const sharePreferences: Preferences = {
      ...state.preferences,
      ...(isZego && (state.preferences.resolution === '1440' || state.preferences.resolution === 'native') ? { resolution:'1080' as const } : {}),
      bitrate:(isZego ? Math.min(requestedBitrate, ZEGO_MAX_BITRATE) : requestedBitrate) as Preferences['bitrate'],
      ...(isZego && requestedBitrate > ZEGO_MAX_BITRATE ? {bitrateMode:'manual' as const} : {}),
    };
    const shareId = shareDiagnostics.begin(state.room!.id,state.room?.provider || 'agora',state.preferences,sharePreferences);
    try {
    if (isZego && requestedBitrate > ZEGO_MAX_BITRATE) notify(`即构共享码率最高为 ${ZEGO_MAX_BITRATE / 1000} Mbps，已按该码率发送。`);
    // The browser picker must open while the click's activation is valid. The
    // desktop picker can connect and configure the screen encoder first, so the
    // first keyframe does not start at Volc's low default resolution.
    const captureTracks = (state.room?.provider || 'agora') === 'agora' ? getAgoraSdk() : browserCaptureTracks;
    let connectedBeforeCapture = false;
    if (selection && !state.connected) { await connectMedia(); connectedBeforeCapture = true; }
    const next = await (async (): Promise<Awaited<ReturnType<typeof captureScreen>>> => {
      try {
        return selection
          ? client.nativeRtc ? await client.captureNative(selection,sharePreferences) : await captureDesktopScreen(selection, sharePreferences, captureTracks, message => notify(message, true), {provider:state.room?.provider,onDiagnostics:stats => { lastCapturePipeline = stats; }})
          : await captureScreen(sharePreferences, captureTracks, undefined, undefined, isZego);
      } catch (error) {
        if (connectedBeforeCapture) await disconnectMedia();
        throw error;
      }
    })();
    shareDiagnostics.captured(shareId,next);
    const video = next.tracks[0] as LocalVideoTrack;
    let ended = false;
    next.onEnded(() => { ended = true; if (tracks.includes(video)) void stop(); });
    try {
      if (!state.connected) await connectMedia();
      if (ended || !joined || !state.connected) throw new Error('共享已停止，请重新选择。');
      cancelIdleDisconnect();
      await client.publish(next.tracks, sharePreferences, { width:next.width, height:next.height });
      await next.waitForOutput?.();
      if (ended || !joined) { await client.unpublish(next.tracks).catch(() => {}); throw new Error('共享已停止，请重新选择。'); }
      tracks = next.tracks; capture = next; source.setLocal(state.uid!, video);
      shareDiagnostics.published(shareId);
      await source.select(state.uid);
      const sourceAudio = next.surface === 'monitor' ? '系统' : next.surface === 'window' ? '窗口' : '标签页';
      const audioLabel = selection ? desktopAudioLabel(selection, next.hasAudio) : next.hasAudio ? `含${sourceAudio}音频` : '仅画面';
      const resolution = sharePreferences.resolution === 'native' ? '原画' : `${sharePreferences.resolution}p`;
      emit({ caption:`${resolution} · ${sharePreferences.fps} fps · ${audioLabel}，切换观看会保留你的共享。` });
      if (!selection && state.preferences.audio && !next.hasAudio) notify(`未获得${sourceAudio}音轨，本次仅共享画面。请在浏览器选择器中勾选共享音频。`);
      void heartbeat();
    } catch (error) {
      lastCapturePipeline = next.diagnostics?.();
      recordIssue('share-pipeline', lastCapturePipeline ? JSON.stringify(lastCapturePipeline) : errorText(error));
      await client.unpublish(next.tracks).catch(() => {});
      next.close();
      if (connectedBeforeCapture) await disconnectMedia();
      throw error;
    }
    } catch (error) {
      shareDiagnostics.finish(shareId,'failed',lastCapturePipeline);
      throw error;
    }
  }
  client.on('connection-state-change', (connection:string) => {
    emit({ connection:({ CONNECTED:'媒体已连接', CONNECTING:'正在连接媒体…', RECONNECTING:'正在重连…', DISCONNECTING:'正在断开…', DISCONNECTED: mediaIdle ? '等待共享' : '媒体未连接' } as Record<string,string>)[connection], ...(connection === 'DISCONNECTED' ? { connected:false } : connection === 'CONNECTED' ? { connected:true } : {}) });
  });
  client.on('user-joined', () => { emit(); void heartbeat(); });
  client.on('billing-change', () => emit());
  client.on('screen-publish-error', message => {
    recordIssue('screen-startup-recovery', message);
    void stop(); notify(message, true);
  });
  client.on('user-published', (user:RtcRemoteUser, kind:MediaKind) => {
    if (kind !== 'video' && kind !== 'audio') return;
    if (!viewerRecovery.running && !viewerExplicitlyCleared && (kind === 'video' || user.hasVideo) && (source.selected === user.uid || (kind === 'video' && source.selected === undefined))) void select(user.uid);
    emit(); void heartbeat();
  });
  client.on('user-unpublished', (user:RtcRemoteUser, kind:MediaKind) => {
    if (source.selected === user.uid) {
      if (kind === 'video') {
        if (state.room?.provider === 'volc' || state.room?.provider === 'volc2') source.holdForRepublish(user.uid, fallback);
        else fallback();
      } else if (user.hasVideo) void select(user.uid);
    }
    emit();
  });
  client.on('user-left', (user:RtcRemoteUser) => { if (source.selected === user.uid) fallback(); emit(); void heartbeat(); });
  async function renew() {
    if (!joined || renewing) return; renewing = true;
    try {
      const result = await token();
      if (!state.connected) return;
      try { await client.renewToken(result.token); }
      catch {
        // A single signaling hiccup should not drop the whole room; retry once
        // before giving up, the previous token is still valid for a while.
        await new Promise(resolve => setTimeout(resolve, 1500));
        if (!joined || !state.connected) return;
        await client.renewToken(result.token);
      }
    }
    catch (error) { notify(`续期失败：${errorText(error)}`, true); await leave(); }
    finally { renewing = false; }
  }
  client.on('token-privilege-will-expire', () => void renew());
  client.on('token-privilege-did-expire', () => void renew());
  const listTimer = setInterval(() => { if (confirmed && !state.busy && !document.hidden) void refreshRooms().catch(() => {}); }, 30000);
  const statsTimer = setInterval(() => {
    viewerRecovery.tick();
    if (!joined || !state.connected) return;
    mediaHistory.push(connectionSnapshot());
    if (mediaHistory.length > 120) mediaHistory.shift();
  }, 2000);
  // Stream tracks and their received resolution may change without a UI event.
  const mediaReport = setInterval(() => {
    if (!joined || !state.room || !sessionKey || state.room.provider !== 'zego') return;
    const signature = JSON.stringify(presencePayload());
    if (signature !== presenceSignature) {
      presenceSignature = signature;
      if (!sendPresence()) void heartbeat();
    }
  }, 10000);
  const quotaWatchdog = setInterval(() => {
    if (!joined || !(state.connected || state.connecting || tracks.length || source.selected !== undefined) || quotaWatchdogBusy || !quotaLeaseAt || Date.now() - quotaLeaseAt <= 60000) return;
    quotaWatchdogBusy = true;
    void (async () => {
      attempt++; cancelIdleDisconnect(); mediaIdle = true;
      await stop(false); await source.select(undefined); await client.leave().catch(() => {});
      emit({ connected:false, connecting:false, video:undefined, connection:'监控连接中断' });
      notify('余量监控连接中断，已停止媒体连接，请检查网络后重新开始共享。', true);
    })().finally(() => { quotaWatchdogBusy = false; });
  }, 15000);
  document.addEventListener('visibilitychange', () => {
    if (!joined) return;
    if (document.hidden) { scheduleHeartbeat(); return; }
    openSocket(); void heartbeat(); scheduleHeartbeat();
    if ((state.room?.provider === 'volc' || state.room?.provider === 'volc2') && !source.isPaused) reactToParticipants(participants);
  });
  window.addEventListener('pagehide', () => {
    viewerRecovery.cancel();
    closeSocket();
    clearInterval(statsTimer);
    clearInterval(listTimer); clearInterval(mediaReport); clearInterval(quotaWatchdog); clearInterval(heartbeatTimer); clearTimeout(idleTimer); capture?.close();
    if (state.room && sessionKey) navigator.sendBeacon(`/api/rooms/${state.room.id}/leave`, new Blob([JSON.stringify({ sessionKey })], { type:'application/json' }));
    void client.leave();
  });
  return {
    subscribe(listener: () => void) { listeners.add(listener); return () => { listeners.delete(listener); }; },
    getSnapshot:() => state,
    async initialize() {
      let saved = name;
      try {
        const [config, profile] = await Promise.all([
          api<{configured:boolean; realtime?:boolean; providers:RoomState['providers']}>('/api/config'),
          api<{name:string|null}>('/api/profile'),
        ]);
        saved = profile.name || saved;
        emit({ configured:config.configured, realtime:config.realtime === true, providers:config.providers, name:saved });
      }
      catch (error) { notify(errorText(error), true); }
      finally { emit({ ready:true }); }
      if (!saved) return;
      try { await confirm(saved); }
      catch (error) {
        if (usernameError(saved)) emit({ name:saved });
        notify(errorText(error), true);
      }
    },
    confirmName:(value: string) => run(() => confirm(value)),
    refresh:() => run(async () => {
      if (joined) await heartbeat();
      await refreshRooms();
    }),
    join:(room:Room) => run(() => enter(room)),
    setNativeEntryGate(gate?: (provider: RtcProvider) => Promise<boolean>) { nativeEntryGate = gate; },
    setVersionEntryGate(gate?: (room: Room) => Promise<boolean>) { versionEntryGate = gate; },
    joinInvite:(value:string) => run(async () => {
      const url = new URL(value), id = new URLSearchParams(url.hash.slice(1)).get('room');
      if (url.origin !== location.origin || !/^[a-f0-9]{12}$/.test(id || '')) throw new Error('请使用本站生成的完整邀请链接。');
      await enter(await api<Room>(`/api/rooms/${id}`));
    }),
    saveRoom:(fields:{name:string;description:string;provider?:RtcProvider}, room?:Room) => run(async () => {
      const saved = await api<Room>(room ? `/api/rooms/${room.id}` : '/api/rooms', fields, room ? 'PATCH' : 'POST');
      if (room) emit({ room:saved }); else {
        await refreshRooms();
        await enter(saved);
      }
      await refreshRooms();
    }),
    removeRoom:(room:Room) => run(async () => {
      if (state.room?.id === room.id) await leave();
      await api(`/api/rooms/${room.id}`, {}, 'DELETE'); await refreshRooms();
    }),
    leave:() => run(async () => { await leave(); await refreshRooms(); }),
    changeName:() => run(async () => { if (joined) await leave(); confirmed = false; emit({ view:'welcome' }); }),
    share:(selection?: CaptureSelection) => run(() => share(selection)), stop:() => run(() => stop()),
    activateNativeRtc:() => run(() => activateNativeRtc()),
    select:(uid?: UID) => {
      viewerIntentRevision++; viewerRecovery.cancel();
      viewerExplicitlyCleared = uid === undefined && (state.room?.provider === 'volc' || state.room?.provider === 'volc2');
      return select(uid);
    },
    setPlaybackPaused: (paused: boolean) => {
      source.setPaused(paused);
      if (!paused && (state.room?.provider === 'volc' || state.room?.provider === 'volc2')) reactToParticipants(participants);
    },
    savePreferences(value:Preferences) {
      const preferences = normalizePreferences(value);
      source.setAudio(preferences.volume, preferences.muted);
      try { localStorage.setItem('screen-preferences', JSON.stringify(preferences)); } catch { /* optional storage */ }
      emit({ preferences });
    },
    async copyInvite() {
      if (!state.room) return;
      try { await navigator.clipboard.writeText(inviteUrl(state.room)); notify('房间邀请链接已复制。'); }
      catch { notify('无法自动复制，请从房间信息中手动复制邀请链接。', true); }
    },
    dismissNotice:() => emit({ notice:undefined }),
    dismissBudgetAlert:() => emit({ budgetAlert:undefined }),
    getConnectionSnapshot: connectionSnapshot,
    reportPlayback(value: PlaybackSnapshot | undefined) { playback = value; playbackAt = Date.now(); },
    exportDiagnostics,
  };
}
export type RoomService = ReturnType<typeof createRoomService>;
