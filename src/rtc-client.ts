import type { UID } from 'agora-rtc-sdk-ng';
import { t } from './i18n.ts';
import type { Preferences } from './preferences';
import type { RtcProvider } from './types';
import { AgoraRtcAdapter } from './rtc/agora.ts';
import { VolcRtcAdapter } from './rtc/volc.ts';
import { ZegoRtcAdapter } from './rtc/zego.ts';
import { VolcNativeAdapter } from './rtc/volc-native.ts';
import type { CaptureSelection } from './desktop/bridge';
import type { LocalTrack, MediaKind, RtcAdapter, RtcEventMap, RtcEventName, RtcEventSink, RtcListener, RtcRemoteUser } from './rtc/types';

/** Keeps room orchestration independent from provider-specific RTC SDKs. */
export class RtcClient {
  private loaders: {
    agora?: Parameters<typeof AgoraRtcAdapter.create>[1];
    volc?: ConstructorParameters<typeof VolcRtcAdapter>[1];
    zego?: ConstructorParameters<typeof ZegoRtcAdapter>[1];
  };
  constructor(loaders: RtcClient['loaders'] = {}) { this.loaders = loaders; }
  private adapter?: RtcAdapter;
  private handlers = new Map<RtcEventName, unknown[]>();
  private events: RtcEventSink = {
    emit:<K extends RtcEventName>(event:K, ...args:RtcEventMap[K]) => this.emit(event, ...args),
  };
  on<K extends RtcEventName>(event: K, handler: RtcListener<K>) {
    const handlers = this.handlers.get(event) as RtcListener<K>[] | undefined;
    if (handlers) handlers.push(handler); else this.handlers.set(event, [handler]);
  }
  private emit<K extends RtcEventName>(event: K, ...args: RtcEventMap[K]) {
    const handlers = this.handlers.get(event) as RtcListener<K>[] | undefined;
    for (const handler of handlers || []) handler(...args);
  }
  private current(): RtcAdapter {
    if (!this.adapter) throw new Error(t('rtc.sdkNotInitialized'));
    return this.adapter;
  }
  get remoteUsers(): RtcRemoteUser[] { return this.adapter?.remoteUsers ?? []; }
  get zegoPulls() { return this.adapter?.zegoPulls; }
  async setProvider(provider: RtcProvider) {
    if (provider === 'agora') this.adapter = await AgoraRtcAdapter.create(this.events, this.loaders.agora);
    else if (provider === 'zego') this.adapter = new ZegoRtcAdapter(this.events, this.loaders.zego);
    else this.adapter = (!this.loaders.volc && await VolcNativeAdapter.create(this.events)) || new VolcRtcAdapter(this.events, this.loaders.volc);
  }
  get nativeRtc() { return this.adapter instanceof VolcNativeAdapter; }
  captureNative(selection: CaptureSelection, preferences: Preferences) {
    if (!(this.adapter instanceof VolcNativeAdapter)) throw new Error(t('rtc.nativeSdkNotInitialized'));
    return this.adapter.capture(selection,preferences);
  }
  join(appId: string | number, room: string, token: string, uid: number): Promise<UID> {
    return this.current().join(appId, room, token, uid);
  }
  leave() { return this.adapter?.leave() ?? Promise.resolve(); }
  publish(tracks: LocalTrack[], preferences?: Preferences, size?: { width:number; height:number }) { return this.current().publish(tracks, preferences, size); }
  unpublish(tracks: LocalTrack[]) { return this.current().unpublish(tracks); }
  subscribe(user: RtcRemoteUser, kind: MediaKind, signal?: AbortSignal) { return this.current().subscribe(user, kind, signal); }
  unsubscribe(user: RtcRemoteUser) { return this.current().unsubscribe(user); }
  renewToken(token: string) { return this.current().renewToken(token); }
  getRTCStats(selected?: number) { return this.current().getRTCStats(selected); }
  getNetworkQuality(selected?: number) { return this.current().getNetworkQuality(selected); }
  getLocalVideoStats() { return this.current().getLocalVideoStats(); }
  getRemoteVideoStats() { return this.current().getRemoteVideoStats(); }
}
