import { t } from '../i18n.ts';
import type { CapturedScreen } from '../capture';
import { desktopBridge, type CaptureSelection, type DesktopBridge } from '../desktop/bridge.ts';
import { effectiveBitrate, encoderConfig, type Preferences } from '../preferences.ts';
import { browserVideoTrack } from './browser.ts';
import type { BrowserLocalVideoTrack, BrowserVideoTrack, LocalTrack, LocalVideoStats, MediaKind, RemoteVideoStats, RtcAdapter, RtcEventSink, RtcRemoteUser } from './types';
import { diagnosticNumber, encodingDiagnostics, statisticsObservation } from './diagnostics.ts';

type Command = NonNullable<DesktopBridge['nativeRtc']>;
type FrameTrack = BrowserVideoTrack & { getMediaStreamTrack(): MediaStreamTrack; close(): void };
const selections = new WeakMap<LocalTrack, CaptureSelection>();
const number = (value: unknown) => typeof value === 'number' && Number.isFinite(value) ? value : 0;

/** The track is a native render handle; no dummy MediaStream is encoded in WebView2. */
export class VolcNativeAdapter implements RtcAdapter {
  private users = new Map<number, RtcRemoteUser>();
  private local: LocalVideoStats = {};
  private remote: Record<string, RemoteVideoStats> = {};
  private pollTimer?: ReturnType<typeof setInterval>;
  private polling = false;
  private waiters = new Map<string, {resolve:()=>void; reject:(error:Error)=>void}>();
  private active = false;
  private revision = 0;
  private output = new Map<string, number>();
  private events: RtcEventSink;
  private command: Command;
  private frameConsumers = new Map<string, (frame: VideoFrame) => void>();
  private rawConsumers = new Map<string, (frame: VideoFrame) => void>();
  private detachFrames?: () => void;
  private static activeAdapter?: VolcNativeAdapter;
  constructor(events: RtcEventSink, command: Command) {
    this.events = events; this.command = command;
    VolcNativeAdapter.activeAdapter = this;
    this.listenFrames();
  }
  // Only the newest adapter consumes host frames: a stale adapter would close
  // frames before the active one sees them.
  private listenFrames() {
    if (this.detachFrames) return;
    const offNative = desktopBridge?.onNativeFrame?.(({ frame, stream }) => {
      if (VolcNativeAdapter.activeAdapter !== this) return;
      const consumer = this.frameConsumers.get(stream);
      if (consumer) consumer(frame); else frame.close();
    });
    // The host captures the local share with WGC and pushes those frames into
    // the SDK as an external video source. Those frames do not reliably reach the
    // SDK's local sink, so the preview consumes the host frames directly.
    const offRaw = desktopBridge?.onVideoFrameRaw?.(({ frame }) => {
      if (VolcNativeAdapter.activeAdapter !== this) return;
      const consumer = this.rawConsumers.get('local');
      if (consumer) consumer(frame); else frame.close();
    });
    this.detachFrames = () => { offNative?.(); offRaw?.(); };
  }
  static async create(events: RtcEventSink) {
    if (!desktopBridge?.nativeRtc) return undefined;
    const command = desktopBridge.nativeRtc;
    const status = await command({operation:'available'});
    return status.available === true ? new VolcNativeAdapter(events,command) : undefined;
  }
  get remoteUsers() { return [...this.users.values()]; }
  private async request(operation: string, options: Record<string, unknown> = {}) { return this.command({operation,...options}); }
  private async confirmed(key: string, operation: () => Promise<unknown>) {
    let timer: ReturnType<typeof setTimeout> | undefined;
    const confirmation = new Promise<void>((resolve, reject) => {
      this.waiters.set(key,{resolve,reject});
      timer = setTimeout(() => reject(new Error(t('rtc.volc.nativeTimeout'))),12000);
    });
    // Register before invoking the SDK: callbacks may arrive before the bridge reply.
    void confirmation.catch(() => {});
    try { await operation(); await confirmation; }
    finally { clearTimeout(timer); this.waiters.delete(key); }
  }
  private async poll() {
    if (this.polling || !this.active) return;
    const revision = this.revision;
    this.polling = true;
    try {
      const result = await this.request('poll');
      if (!this.active || revision !== this.revision) return;
      for (const event of Array.isArray(result.events) ? result.events : []) {
        if (!event || typeof event !== 'object') continue;
        this.receive(event as Record<string, unknown>);
      }
    } catch (error) {
      if (this.active && revision === this.revision) this.fail(error instanceof Error ? error : new Error(t('rtc.volc.nativeEventsFailed')));
    } finally { this.polling = false; }
  }
  private fail(error: Error) {
    for (const waiter of this.waiters.values()) waiter.reject(error);
    this.events.emit('screen-publish-error',error.message);
  }
  private receive(event: Record<string, unknown>) {
    if (event.type === 'connection') {
      if (event.state === 0) { this.waiters.get('join')?.resolve(); this.events.emit('connection-state-change','CONNECTED'); }
      else if (event.state === 1) this.fail(new Error(t('rtc.volc.nativeConnFailed', { reason: number(event.reason) })));
      else this.events.emit('connection-state-change','DISCONNECTED');
    } else if (event.type === 'token') this.events.emit('token-privilege-will-expire');
    else if (event.type === 'error') this.fail(new Error(t('rtc.volc.nativeSdkError', { code: number(event.code) })));
    else if (event.type === 'publish-state') {
      if (event.state === 0) this.waiters.get('publish')?.resolve();
      else if (number(event.reason) > 1) this.fail(new Error(t('rtc.volc.nativePublishFailed', { reason: number(event.reason) })));
    } else if (event.type === 'local-stats') {
      this.local = {sendResolutionWidth:number(event.width),sendResolutionHeight:number(event.height),captureFrameRate:number(event.captureFps),sendFrameRate:number(event.sendFps),sendBitrate:number(event.bitrate),sendRttMs:number(event.rtt)};
      this.local.diagnostics = encodingDiagnostics({encoderOutputFps:diagnosticNumber(event.encoderFps)});
      this.local.observation = statisticsObservation('volc-native.onLocalStreamStats','callback',Date.now());
      this.output.set('',number(event.sendFps));
    } else if (event.type === 'remote-stats') {
      const user = this.remoteUsers.find(user => user.streamId === event.streamId);
      if (!user) return;
      this.remote[String(user.uid)] = {receiveResolutionWidth:number(event.width),receiveResolutionHeight:number(event.height),decodeFrameRate:number(event.decodeFps),renderFrameRate:number(event.renderFps),receiveBitrate:number(event.bitrate)};
      this.remote[String(user.uid)].observation = statisticsObservation('volc-native.onRemoteStreamStats','callback',Date.now());
      this.output.set(String(event.streamId),number(event.renderFps));
    } else if (event.type === 'publication') {
      const uid = Number(event.uid), kind = event.kind;
      if (!Number.isSafeInteger(uid) || uid <= 0 || (kind !== 'audio' && kind !== 'video') || typeof event.streamId !== 'string') return;
      let user = this.users.get(uid);
      if (!user) { user = {uid,hasVideo:false,hasAudio:false,streamId:event.streamId}; this.users.set(uid,user); }
      // A late removal for another stream cannot retire the current publication.
      if (event.published !== true && user.streamId !== event.streamId) return;
      if (user.streamId !== event.streamId) { user.videoTrack?.stop(); user.audioTrack?.stop(); user.videoTrack = undefined; user.audioTrack = undefined; user.hasVideo = user.hasAudio = false; }
      user.streamId = event.streamId;
      if (kind === 'video') { user.hasVideo = event.published === true; user.publicationRevision = (user.publicationRevision ?? 0) + 1; }
      else user.hasAudio = event.published === true;
      if (event.published !== true) { if (kind === 'video') {user.videoTrack?.stop();user.videoTrack = undefined;} else {user.audioTrack?.stop();user.audioTrack = undefined;} }
      this.events.emit(event.published === true ? 'user-published' : 'user-unpublished',user,kind);
    } else if (event.type === 'left') {
      const user = this.users.get(Number(event.uid));
      if (user) { user.videoTrack?.stop(); user.audioTrack?.stop(); this.users.delete(Number(event.uid)); this.events.emit('user-left',user); }
    }
  }
  async join(appId: string | number, room: string, token: string, uid: number) {
    VolcNativeAdapter.activeAdapter = this;
    this.listenFrames();
    this.active = true; this.revision++;
    this.events.emit('connection-state-change','CONNECTING');
    this.pollTimer = setInterval(() => { void this.poll(); },100);
    try { await this.confirmed('join',() => this.request('join',{appId:String(appId),room,token,uid:String(uid)})); return uid; }
    catch (error) { await this.leave(); throw error; }
  }
  async leave() {
    this.active = false; this.revision++; clearInterval(this.pollTimer);
    for (const waiter of this.waiters.values()) waiter.reject(new Error(t('rtc.mediaConnCancelled')));
    this.waiters.clear();
    this.users.forEach(user => {user.videoTrack?.stop();user.audioTrack?.stop();});
    await desktopBridge?.stopAudio?.().catch(() => {});
    await this.request('leave');
    if (VolcNativeAdapter.activeAdapter === this) VolcNativeAdapter.activeAdapter = undefined;
    this.detachFrames?.(); this.detachFrames = undefined;
    this.frameConsumers.clear(); this.rawConsumers.clear();
    this.users.clear(); this.remote = {}; this.local = {}; this.output.clear();
    this.events.emit('connection-state-change','DISCONNECTED');
  }
  private frameTrack(stream: string, source: 'native' | 'raw' = 'native'): FrameTrack {
    let generator: MediaStreamTrackGenerator | undefined;
    let writer: WritableStreamDefaultWriter<VideoFrame> | undefined;
    let view: BrowserVideoTrack | undefined;
    let timer: ReturnType<typeof setInterval> | undefined;
    let latest: VideoFrame | null = null;
    let writing = false;
    let closed = false;
    const raw = source === 'raw';
    const consumers = raw ? this.rawConsumers : this.frameConsumers;
    let lastRawAt = 0;
    let localSink = false;
    const ensureGenerator = () => {
      if (!generator) {
        generator = new MediaStreamTrackGenerator({ kind:'video' });
        writer = generator.writable.getWriter();
      }
      return generator;
    };
    const consume = (frame: VideoFrame) => {
      if (closed) { frame.close(); return; }
      if (latest) latest.close();
      latest = frame;
      if (writing) return;
      writing = true;
      void (async () => {
        while (latest && !closed) {
          const next = latest; latest = null;
          try { await writer?.write(next); } catch { /* dropped */ } finally { next.close(); }
        }
        writing = false;
      })();
    };
    // The local preview comes from the host capture. The SDK's local sink only
    // carries frames when the SDK captures internally (PIIK_NATIVE_INTERNAL or
    // a WGC failure), so it stays off while host frames keep arriving.
    const consumeNative = (frame: VideoFrame) => {
      if (raw && Date.now() - lastRawAt < 2000) { frame.close(); return; }
      consume(frame);
    };
    const consumeRaw = (frame: VideoFrame) => { lastRawAt = Date.now(); consume(frame); };
    const sink = (visible: boolean) => {
      if (!raw || localSink === visible) return;
      localSink = visible;
      void this.request('render',{streamId:'',visible}).catch(() => { localSink = !visible; });
    };
    const render = (visible: boolean) => { if (!raw) void this.request('render',{streamId:stream,visible}).catch(() => {}); };
    const unsubscribe = () => {
      clearInterval(timer); timer = undefined;
      consumers.delete(stream);
      if (raw) this.frameConsumers.delete('');
      if (latest) latest.close();
      latest = null;
    };
    const track: FrameTrack = {
      getPlaybackState: () => view?.getPlaybackState?.() ?? { attached:false, readyState:0, paused:true, frames:0, droppedFrames:0, trackState: closed ? 'ended' : 'live' },
      getMediaStreamTrack() {
        if (closed) throw new Error(t('rtc.volc.nativeVideoClosed'));
        return ensureGenerator();
      },
      play: (container, options) => {
        if (closed) return;
        view ??= browserVideoTrack(ensureGenerator());
        view.play(container, options);
        if (raw) { this.rawConsumers.set(stream, consumeRaw); this.frameConsumers.set('', consumeNative); }
        else consumers.set(stream, consume);
        render(true);
        clearInterval(timer);
        timer = setInterval(() => {
          if (!(raw ? this.rawConsumers.has(stream) : consumers.has(stream))) return;
          if (raw) sink(Date.now() - lastRawAt > 2000); else render(true);
        },1000);
      },
      stop: () => {
        unsubscribe();
        view?.stop();
        render(false);
        sink(false);
      },
      close: () => {
        if (closed) return;
        closed = true;
        unsubscribe();
        view?.stop(); view = undefined;
        void writer?.abort().catch(() => {});
        writer = undefined; generator = undefined;
        render(false);
        sink(false);
      },
    };
    return track;
  }
  async capture(selection: CaptureSelection, preferences: Preferences): Promise<CapturedScreen> {
    const config = encoderConfig(preferences);
    const size = await this.request('prepare',{sourceId:selection.sourceId,width:config.width || 7680,height:config.height || 4320});
    // Bind the local sink before publishing so the internal-capture fallback can
    // render a preview; frames stay gated off until the host pipeline is absent.
    await this.request('render',{streamId:'',visible:false}).catch(() => {});
    let closed = false;
    const preview = this.frameTrack('local', 'raw');
    const track: BrowserLocalVideoTrack = {
      trackMediaType:'video',get enabled() {return !closed;},
      getMediaStreamTrack() { return preview.getMediaStreamTrack(); },
      play:preview.play,stop:preview.stop,close:() => { closed = true; preview.close(); selections.delete(track); },
    };
    selections.set(track,selection);
    return {tracks:[track],width:number(size.width),height:number(size.height),hasAudio:preferences.audio && selection.audio !== 'none',surface:selection.kind === 'window' ? 'window' : 'monitor',onEnded() {},close:track.close};
  }
  async publish(tracks: LocalTrack[], preferences?: Preferences, size?: {width:number;height:number}) {
    const selection = selections.get(tracks[0]);
    if (!selection || !preferences || !size) throw new Error(t('rtc.volc.nativeInvalidSource'));
    const audio = preferences.audio && selection.audio !== 'none';
    const externalAudio = audio && (selection.audio === 'app' || (selection.audio === 'system' && !!selection.filterPid));
    let audioStarted = false;
    if (externalAudio) {
      if (!desktopBridge?.startAudio) throw new Error(t('capture.audioCaptureUnavailableVideoOnly'));
      const mode = selection.audio === 'app' ? 'include' : 'exclude';
      const pid = selection.audio === 'app' ? selection.pid : selection.filterPid;
      await desktopBridge.startAudio({ mode, pid: pid ?? null, native: true });
      audioStarted = true;
    }
    try {
      await this.confirmed('publish',() => this.request('start',{sourceId:selection.sourceId,...size,fps:preferences.fps,bitrate:effectiveBitrate(preferences),audio,audioMode:selection.audio,externalAudio,externalVideo:true}));
    } catch (error) {
      if (audioStarted) void desktopBridge?.stopAudio?.().catch(() => {});
      throw error;
    }
  }
  async unpublish(_tracks: LocalTrack[]) { await desktopBridge?.stopAudio?.().catch(() => {}); await this.request('stop'); this.local = {}; this.output.delete(''); }
  async renewToken(token: string) { await this.request('token',{token}); }
  async subscribe(user: RtcRemoteUser, kind: MediaKind, signal?: AbortSignal) {
    const streamId = user.streamId, revision = user.publicationRevision;
    if (!streamId) throw new Error(t('rtc.volc.nativeStreamNotReady'));
    await this.request('subscribe',{streamId,kind,enabled:true});
    if (signal?.aborted || this.users.get(Number(user.uid)) !== user || user.streamId !== streamId || user.publicationRevision !== revision) {
      if (user.streamId === streamId && user.publicationRevision === revision) await this.request('subscribe',{streamId,kind,enabled:false});
      return;
    }
    if (kind === 'video') {
      user.videoTrack = this.videoTrack(streamId);
      // A static publisher only encodes an IDR when a new frame arrives; ask the
      // SDK explicitly instead of leaving the viewer black until the source moves.
      setTimeout(() => { void this.request('keyframe',{streamId}).catch(() => {}); }, 250);
    }
    else {
      let volume = 80;
      const apply = (value: number) => { if (this.active && this.users.get(Number(user.uid)) === user && user.streamId === streamId && user.publicationRevision === revision) void this.request('volume',{volume:value}).catch(() => {}); };
      user.audioTrack = {setVolume:value=>{volume=value;apply(value);},play:()=>apply(volume),stop:()=>apply(0)};
    }
  }
  async unsubscribe(user: RtcRemoteUser) {
    user.videoTrack?.stop(); user.audioTrack?.stop();
    if (user.streamId) for (const kind of ['video','audio']) await this.request('subscribe',{streamId:user.streamId,kind,enabled:false});
    delete this.remote[String(user.uid)];
    if (user.streamId) this.output.delete(user.streamId);
    user.videoTrack = undefined; user.audioTrack = undefined;
  }
  private videoTrack(streamId: string): BrowserVideoTrack { return this.frameTrack(streamId); }
  getRTCStats() { return {RTT:this.local.sendRttMs,SendBitrate:this.local.sendBitrate ?? 0,RecvBitrate:Object.values(this.remote).reduce((sum,value)=>sum+(value.receiveBitrate??0),0),Duration:0,UserCount:this.users.size+1}; }
  getNetworkQuality() { return {uplinkNetworkQuality:0,downlinkNetworkQuality:0}; }
  getLocalVideoStats() { return {...this.local}; }
  getRemoteVideoStats() { return {...this.remote}; }
}
