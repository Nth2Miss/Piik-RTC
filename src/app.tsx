import { useCallback, useEffect, useRef, useState, useSyncExternalStore, type CSSProperties, type ReactNode } from 'react';
import { createRoot } from 'react-dom/client';
import { StageOverlay, StageTv } from './vendor/piik/src/client/components/living/Stage';
import { Couch, type CouchEntry } from './vendor/piik/src/client/components/living/Couch';
import { BrandMark } from './vendor/piik/src/client/components/living/BrandMark';
import { Btn, Chip, NameTag, Row, SwitchItem } from './vendor/piik/src/client/components/living/primitives';
import { SharingSettings } from './vendor/piik/src/client/components/living/SharingSettings';
import { QualityTileGlyph } from './vendor/piik/src/client/components/living/QualityTileGlyph';
import { LanguageControl } from './vendor/piik/src/client/components/living/LanguageControl';
import { Glyph, type GlyphName } from './vendor/piik/src/client/ui/icons';
import { currentLang } from './vendor/piik/src/client/ui/copy';
import { applyTheme, currentTheme, subscribeTheme } from './vendor/piik/src/client/ui/theme';
import { formatLocaleNumber, formatLocaleTime, providerLabel, setUiLang, t } from './i18n';
import { useTr } from './use-tr';
import { automaticBitrate, defaults, ZEGO_MAX_BITRATE, type Preferences } from './preferences';
import { errorText, inviteUrl, type ConnectionSnapshot, type RoomService, type RoomState } from './room-service';
import { DesktopCapturePicker } from './desktop/CapturePicker.tsx';
import { isDesktopApp, desktopBridge, type CaptureSelection, type DesktopNativeComponentProgress, type DesktopNativeComponentStatus, type DesktopUpdateProgress, type DesktopUpdateStatus } from './desktop/bridge.ts';
import { useNativeComponent, setNativeComponentStatus } from './desktop/native-component.ts';
import { usernameError } from './username';
import type { Room, RtcProvider } from './types';
import { PlaybackSampler, formatFps } from './playback-stats';

setUiLang(currentLang());

const appVersion = typeof __APP_VERSION__ === 'string' ? __APP_VERSION__ : 'dev';

type Usage = { status:string; total?:number; used?:number; remaining?:number; unit?:string; from?:string; to?:string; packages?:number; estimated?:boolean; localUsed?:number; basis?:string; supplier?:Usage; kind?:string; queriedFrom?:string; missingDays?:string[]; delayHours?:number };
type ServiceStatus = Record<RtcProvider, Usage> & { updatedAt:string; cacheSeconds:number };
const providerKeys:readonly RtcProvider[] = ['volc','volc2','agora','zego'];
const recommendedProviders:ReadonlySet<RtcProvider> = new Set(['volc','volc2']);
const lowBalance = (usage?:Usage) => usage?.status === 'ok' && typeof usage.remaining === 'number' && Number.isFinite(usage.remaining) && usage.remaining <= 500;
const formatAmount = (value?:number) => value === undefined ? '—' : formatLocaleNumber(value <= 500 ? Math.floor(value * 100) / 100 : value);
const displayUnit = (unit?:string) => (!unit || unit === '分钟') ? t('common.minUnit') : unit;
const usageMessage = (usage?:Usage) => !usage ? t('common.checking')
  : usage.status === 'unconfigured' ? t('status.queryNotConfigured')
  : usage.status === 'auth_expired' ? t('status.consoleExpiredFull')
  : usage.status === 'forbidden' ? t('status.missingPermissionFull')
  : usage.status === 'unavailable' ? t('status.queryNotIntegrated')
  : t('status.queryFailedOrUnavailable');
function useServiceStatus(enabled = true) {
  const [data, setData] = useState<ServiceStatus>();
  const [error, setError] = useState(false);
  const [revision, setRevision] = useState(0);
  useEffect(() => {
    if (!enabled) return;
    const controller = new AbortController();
    const update = () => {
      fetch('/api/service-status', { signal:controller.signal }).then(response => {
        if (!response.ok) throw new Error('Query failed');
        return response.json() as Promise<ServiceStatus>;
      }).then(result => { setData(result); setError(false); }).catch(() => { if (!controller.signal.aborted) setError(true); });
    };
    setError(false); update();
    const timer = setInterval(update, 30000);
    return () => { controller.abort(); clearInterval(timer); };
  }, [enabled, revision]);
  return { data, error, refresh:() => setRevision(value => value + 1) };
}
function UsageProgress({ name, usage }: { name:string; usage:Usage }) {
  const { t } = useTr();
  const available = usage.status === 'ok' && typeof usage.remaining === 'number' && typeof usage.total === 'number' && usage.total > 0;
  if (!available) return <div className="sw-usage-progress is-empty" aria-label={t('status.noData', { name })} />;
  const percentage = Math.max(0, Math.min(100, usage.remaining! / usage.total! * 100));
  const level = lowBalance(usage) || percentage <= 20 ? 'low' : percentage <= 50 ? 'medium' : 'high';
  return <div className={`sw-usage-progress is-${level}`} role="progressbar" aria-label={t('status.remainingLabel', { name })} aria-valuemin={0} aria-valuemax={100} aria-valuenow={Math.round(percentage)} aria-valuetext={t('status.estRemainingText', { amount: formatAmount(usage.remaining), unit: displayUnit(usage.unit) })}><span style={{ width:`${percentage}%` }}/></div>;
}
function UsageDetails({ name, usage, queriedAt }: {name:string; usage:Usage; queriedAt?:string}) {
  const { t } = useTr();
  const supplier = usage.supplier;
  const unit = displayUnit(usage.unit);
  const supplierUnit = displayUnit(supplier?.unit || usage.unit);
  const usageEstimate = supplier?.kind === 'usage_estimate';
  const consoleQuota = supplier?.kind === 'console_quota';
  return <div className="sw-usage-details"><section><h4>{usageEstimate ? t('status.providerUsageSummary') : consoleQuota ? t('status.consoleFreeQuota') : t('status.providerQuota')}</h4><UsageProgress name={t('status.providerHeading', { name })} usage={supplier || {status:'unavailable'}}/>{supplier?.status === 'ok' || (usageEstimate && supplier?.status === 'partial') ? <dl>{supplier.remaining !== undefined && <><dt>{usageEstimate ? t('common.estRemainingLabel') : t('common.remaining')}</dt><dd>{formatAmount(supplier.remaining)} {supplierUnit}</dd><dt>{usageEstimate || consoleQuota ? t('common.estMonthlyQuota') : t('common.totalQuota')}</dt><dd>{formatAmount(supplier.total)} {supplierUnit}</dd></>}{supplier.used !== undefined && <><dt>{usageEstimate ? t('common.reportedUsed') : consoleQuota ? t('common.estUsed') : t('common.used')}</dt><dd>{formatAmount(supplier.used)} {supplierUnit}</dd></>}{supplier.packages !== undefined && <><dt>{t('status.activePackages')}</dt><dd>{t('status.activePackagesCount', { count: supplier.packages })}</dd></>}</dl> : <p className="sw-connection-empty">{usageMessage(supplier)}</p>}</section>
    <section><h4>{t('status.localEstimateGuardrail')}</h4><UsageProgress name={t('status.localHeading', { name })} usage={usage}/><dl><dt>{t('common.estAvailable')}</dt><dd>{formatAmount(usage.remaining)} {unit}</dd><dt>{t('common.localUsedMonth')}</dt><dd>{formatAmount(usage.localUsed)} {unit}</dd></dl><p className="sw-connection-empty">{usage.basis || t('common.waitingData')}</p>{lowBalance(usage) && <p className="sw-usage-warning">{t('status.lowBalanceLimit')}</p>}</section>
    <p className="sw-usage-note">{usageEstimate ? <>{t('status.supplierUsage')}{supplier.from && supplier.to && t('status.supplierRange', { from: supplier.from, to: supplier.to })}{supplier.delayHours !== undefined && t('status.supplierDelay', { hours: supplier.delayHours })}{t('status.estimateMonthSuffix')}{supplier.missingDays?.length ? t('status.supplierMissingDays', { days: supplier.missingDays.join(t('common.minUnit') === 'min' ? ', ' : '、') }) : ''}</> : consoleQuota ? t('status.zegoConsoleNote') : t('status.supplierUnavailable')}{queriedAt && t('status.supplierQueriedAt', { time: formatLocaleTime(queriedAt) })}</p></div>;
}
function ServiceStatusPage({ providers, ready, room }: {providers:RoomState['providers']; ready:boolean; room?:Room}) {
  const { t } = useTr();
  const { data, error, refresh } = useServiceStatus();
  const configured = providerKeys.filter(key => providers[key]);
  return <main className="lr-room sw-lobby"><header className="sw-lobby-heading"><div><h1>{t('header.serviceStatus')}</h1><p>{t('status.subtitle')}</p></div><div className="sw-status-actions"><a className="lr-btn" href={room ? `#room=${room.id}` : '#'}><Glyph name="chevron" size={14} className="lr-home-arrow"/><span className="lr-cap">{room ? t('status.backToRoom') : t('status.backToLobby')}</span></a><Action icon="refresh" onClick={refresh}>{t('common.refresh')}</Action></div></header>
    {(!ready || (!data && !error)) && <p>{t('common.loading')}</p>}{error && <p role="alert">{t('status.loadFailed')}</p>}{ready && !configured.length && <p>{t('provider.noneConfigured')}</p>}
    <div className="sw-connection-grid">{data && configured.map(key => <section className="sw-connection-card sw-usage-card" key={key}><h3>{providerLabel(key)}</h3><UsageDetails name={providerLabel(key)} usage={data[key]} queriedAt={data.updatedAt}/></section>)}</div>
    {configured.length > 0 && <p className="sw-settings-note">{t('status.footerExplainer')}{data && t('status.updatedAt', { time: formatLocaleTime(data.updatedAt), seconds: data.cacheSeconds })}</p>}</main>;
}

function Action({ icon, children, onClick, disabled, primary, danger, type = 'button', label }: {
  icon:GlyphName; children?:ReactNode; onClick?:() => void; disabled?:boolean; primary?:boolean; danger?:boolean; type?:'button'|'submit'; label?:string;
}) {
  return <button type={type} className={`lr-btn${primary ? ' is-primary' : ''}${danger ? ' is-danger' : ''}`} onClick={onClick} disabled={disabled} aria-label={label}><Glyph name={icon}/>{children && <span className="lr-cap">{children}</span>}</button>;
}
function Modal({ title, children, close, wide = false }: { title:string; children:ReactNode; close:() => void; wide?:boolean }) {
  const { t } = useTr();
  const ref = useRef<HTMLDialogElement>(null);
  useEffect(() => { ref.current?.showModal(); }, []);
  return <dialog ref={ref} className={`sw-dialog${wide ? ' is-wide' : ''}`} onCancel={event => { event.preventDefault(); close(); }} onClick={event => {
    if (event.target !== event.currentTarget) return;
    const box = event.currentTarget.getBoundingClientRect();
    if (event.clientX < box.left || event.clientX > box.right || event.clientY < box.top || event.clientY > box.bottom) close();
  }} aria-label={title}><header className="sw-dialog-heading"><h2>{title}</h2><Action icon="x" onClick={close} label={t('common.close')}/></header>{children}</dialog>;
}
function Header({ state, service, help }: { state:RoomState; service:RoomService; help:() => void }) {
  const theme = useSyncExternalStore(subscribeTheme, currentTheme);
  const { tv, t } = useTr();
  const activeProvider = providerLabel(state.room?.provider || 'agora');
  return <header className="lr-top"><button className="lr-brand" aria-label={state.view === 'room' ? t('header.backToLobby') : 'Piik-RTC'} onClick={() => { if (state.view === 'room') void service.leave(); }} disabled={state.busy}>
    {state.view === 'room' && <Glyph name="chevron" size={14} className="lr-home-arrow"/>}<BrandMark size={34} motion="once"/>
  </button><span className="lr-top-right">
    {state.view === 'room' && <span className="sw-header-provider" data-state={state.connecting || state.connectionKey === 'reconnecting' ? 'busy' : state.connected ? 'live' : 'warn'} role="status" aria-label={t('header.providerStatus', { provider: activeProvider, connection: state.connection })} title={state.connection}><span className="lr-connection-dots" aria-hidden="true"><i/><i/><i/></span>{activeProvider}</span>}
    {state.view !== 'welcome' && <button className="sw-header-name" onClick={() => void service.changeName()} disabled={state.busy} aria-label={t('header.changeUsername')}><NameTag name={state.name} identity={String(state.uid || state.name)}/></button>}
    <span className="lr-top-right lr-header-controls">{state.view !== 'room' && <a className="lr-btn is-compact sw-status-link" href="#status" aria-label={t('header.serviceStatus')}><Glyph name="gauge"/><span className="lr-cap">{t('header.statusShort')}</span></a>}<LanguageControl/><button className="lr-btn is-compact lr-theme-toggle" onClick={() => applyTheme(theme === 'dark' ? 'light' : 'dark')} aria-label={tv(theme === 'dark' ? 'theme.light' : 'theme.dark')}><Glyph name={theme === 'dark' ? 'sun' : 'moon'} size={16}/><span className="lr-cap">{tv(theme === 'dark' ? 'theme.light.short' : 'theme.dark.short')}</span></button><button className="lr-btn is-compact is-quiet" onClick={help} aria-label={t('header.help')}><Glyph name="help"/></button></span>
  </span></header>;
}
function Welcome({ state, service }: { state:RoomState; service:RoomService }) {
  const { t } = useTr();
  const [name, setName] = useState(state.name);
  const [error, setError] = useState<string | null>(() => state.name ? usernameError(state.name) : null);
  return <main className="lr-client-launch"><form className="lr-client-launch-panel" onSubmit={event => { event.preventDefault(); const invalid = usernameError(name); if (invalid) { setError(invalid); return; } void service.confirmName(name); }}>
    <header className="lr-client-launch-heading"><div className="lr-client-launch-brand"><BrandMark size={64} motion="once"/><h1 className="lr-client-launch-title">Piik-RTC<span className="lr-client-brand-dot">.</span><small>{t('room.screenShareTitle')}</small></h1></div><p className="lr-welcome is-still"><span className="lr-welcome-text">{t('welcome.tagline')}</span></p></header>
    <section className="lr-client-standby sw-name-entry"><Glyph name="couch" size={30}/><h2>{t('welcome.subtitle')}</h2><label className="lr-input"><Glyph name="users"/><input name="username" aria-label={t('welcome.placeholder')} autoComplete="nickname" autoFocus required maxLength={24} value={name} onChange={event => { setName(event.target.value); setError(null); }} placeholder={t('welcome.heading')} disabled={state.busy}/></label>{error && <p className="sw-field-error" role="alert">{error}</p>}<Action icon="arrowRight" primary type="submit" disabled={state.busy || !state.ready || !name.trim()}>{t('welcome.enterLobby')}</Action></section>
    <p className="sw-footnote">{t('welcome.footer')}</p>
  </form></main>;
}
function RoomGlyph() {
  return <svg className="lr-glyph" width={28} height={28} viewBox="0 0 24 24" fill="none" stroke="currentColor" strokeWidth="2" strokeLinecap="round" strokeLinejoin="round" aria-hidden="true" focusable="false"><rect pathLength={1} x="2" y="5" width="20" height="14" rx="2"/><path pathLength={1} d="M8 2l4 3 4-3"/><path d="M10 9.5v5l4.5-2.5Z" fill="currentColor" stroke="none"/></svg>;
}
function GitHubMark() {
  return <svg className="lr-glyph" width={18} height={18} viewBox="0 0 24 24" fill="currentColor" aria-hidden="true" focusable="false"><path d="M12 .5C5.73.5.5 5.73.5 12c0 5.08 3.29 9.39 7.86 10.91.58.11.79-.25.79-.56 0-.28-.01-1.02-.02-2-3.2.7-3.88-1.54-3.88-1.54-.53-1.34-1.3-1.7-1.3-1.7-1.06-.72.08-.71.08-.71 1.17.08 1.79 1.2 1.79 1.2 1.04 1.78 2.73 1.27 3.4.97.11-.75.41-1.27.74-1.56-2.55-.29-5.23-1.28-5.23-5.7 0-1.26.45-2.29 1.19-3.1-.12-.29-.52-1.46.11-3.05 0 0 .97-.31 3.18 1.18a11.1 11.1 0 0 1 2.9-.39c.98 0 1.97.13 2.9.39 2.2-1.49 3.17-1.18 3.17-1.18.63 1.59.23 2.76.11 3.05.74.81 1.19 1.84 1.19 3.1 0 4.43-2.69 5.41-5.25 5.7.42.36.79 1.08.79 2.18 0 1.57-.01 2.84-.01 3.23 0 .31.21.68.8.56A11.51 11.51 0 0 0 23.5 12C23.5 5.73 18.27.5 12 .5Z"/></svg>;
}
function Lobby({ state, service, create, join, remove }: { state:RoomState; service:RoomService; create:() => void; join:() => void; remove:(room:Room) => void }) {
  const { t } = useTr();
  const [query, setQuery] = useState('');
  const rooms = state.rooms.filter(room => `${room.name} ${room.description}`.toLocaleLowerCase().includes(query.toLocaleLowerCase()));
  return <main className="lr-room sw-lobby"><header className="sw-lobby-heading"><div><h1>{t('lobby.heading')}</h1><p>{t('lobby.subtitle')}</p></div><Action icon="plus" primary onClick={create} disabled={state.busy || !state.configured}>{t('lobby.createRoom')}</Action></header>
    {!state.configured && <div className="lr-notice is-bad"><span className="lr-pill"><Glyph name="alert"/>{t('provider.noneConfiguredSetup')}</span></div>}
    <Row><label className="lr-input sw-search"><Glyph name="eye"/><input type="search" placeholder={t('lobby.searchPlaceholder')} aria-label={t('lobby.searchPlaceholder')} value={query} onChange={event => setQuery(event.target.value)}/></label><span className="sw-count">{state.rooms.length === 1 ? t('lobby.openCountOne') : t('lobby.openCountMany', { count: state.rooms.length })}</span><span className="lr-spacer"/><Action icon="refresh" onClick={() => void service.refresh()} disabled={state.busy}>{t('common.refresh')}</Action><Action icon="link" onClick={join} disabled={state.busy}>{t('lobby.joinByLink')}</Action></Row>
    <div className="lr-viewer-overview-scroll sw-room-list" role="list" aria-label={t('lobby.openRoomsWord')}>{rooms.map(room => <article key={room.id} className="sw-room-row" role="listitem"><button className="sw-room-enter" disabled={state.busy} onClick={() => void service.join(room)} aria-label={room.joinable === false ? t('lobby.cannotJoinVersion', { name: room.name, version: room.minVersion || '' }) : t('lobby.joinRoomAria', { name: room.name })} title={room.joinable === false ? t('lobby.createdVersionRequire', { version: room.minVersion || '' }) : undefined}><span className="sw-room-icon"><RoomGlyph/></span><span className="sw-room-copy"><strong>{room.name}</strong><span>{providerLabel(room.provider || 'agora')} · {room.description || t('lobby.demoRoomDescWelcome')}</span></span><span className="sw-room-presence">{room.joinable === false ? t('lobby.requiresVersion', { version: room.minVersion || '' }) : room.onlineCount ? t('lobby.onlineCount', { count: room.onlineCount }) : t('lobby.emptyClosesIn', { minutes: Math.max(1, Math.ceil(((room.closesAt || Date.now()) - Date.now()) / 60000)) })}</span><Glyph name="arrowRight"/></button>{room.isOwner && <button className="lr-btn is-dense is-quiet" onClick={() => remove(room)} disabled={state.busy} aria-label={t('lobby.closeRoomTooltip', { name: room.name })}><Glyph name="x"/></button>}</article>)}
      {!rooms.length && <div className="sw-lobby-empty"><BrandMark size={64}/><h2>{query ? t('lobby.noMatchTitle') : t('lobby.emptyTitle')}</h2><p>{query ? t('lobby.noMatchDesc') : t('lobby.emptyDesc')}</p></div>}
    </div><p className="sw-footnote"><Glyph name="clock" size={14}/>{t('lobby.footer')}</p>
  </main>;
}
function VideoSurface({ state, paused, service }: { state:RoomState; paused:boolean; service:RoomService }) {
  const ref = useRef<HTMLDivElement>(null);
  const pausedRef = useRef(paused);
  useEffect(() => { pausedRef.current = paused; }, [paused]);
  useEffect(() => {
    const container = ref.current;
    if (!container) return;
    // Agora's Chromium player calls play() from its own pause handler, so a plain
    // video.pause() is immediately undone. Hold the event back while paused here.
    const holdPause = (event: Event) => { if (pausedRef.current) event.stopPropagation(); };
    container.addEventListener('pause', holdPause, true);
    return () => container.removeEventListener('pause', holdPause, true);
  }, []);
  useEffect(() => { if (!ref.current || !state.video) return; state.video.play(ref.current, { fit:state.preferences.fit, mirror:false }); return () => { state.video?.stop(); }; }, [state.video, state.preferences.fit]);
  useEffect(() => {
    let sampler = new PlaybackSampler(), previous: HTMLVideoElement | null = null;
    const timer = setInterval(() => {
      const video = ref.current?.querySelector('video') ?? null;
      if (video !== previous || !video || video.paused || video.readyState < 2) {
        sampler = new PlaybackSampler(); previous = video; service.reportPlayback(undefined);
      }
      if (!video || video.paused || video.readyState < 2 || typeof video.getVideoPlaybackQuality !== 'function') return;
      service.reportPlayback(sampler.sample(video.getVideoPlaybackQuality(), performance.now()));
    }, 2000);
    return () => { clearInterval(timer); service.reportPlayback(undefined); };
  }, [state.video, state.preferences.fit, service]);
  useEffect(() => {
    const video = ref.current?.querySelector('video');
    if (!video) return;
    if (paused) video.pause(); else void video.play().catch(() => {});
  }, [paused, state.video, state.preferences.fit]);
  return <div ref={ref} id="agora-player" className="sw-video" hidden={!state.video}/>;
}
function RoomPage({ state, service, settings, edit, members, connection, capture }: { state:RoomState; service:RoomService; settings:() => void; edit:() => void; members:() => void; connection:() => void; capture:() => void }) {
  const { tv, t } = useTr();
  const [paused, setPaused] = useState(false);
  const [fullscreenView, setFullscreenView] = useState(false);
  const [pipView, setPipView] = useState(false);
  const wide = state.preferences.wide;
  const native = useNativeComponent(state.room?.provider, () => service.activateNativeRtc());
  const [nativeSharePrompt, setNativeSharePrompt] = useState(false);
  const [nativeUpdated, setNativeUpdated] = useState(false);
  const [nativeUpdateDismissed, setNativeUpdateDismissed] = useState(false);
  const updateNative = async () => { if (await native.update()) setNativeUpdated(true); };
  const showNativeUpdate = (native.needsUpdate && !nativeUpdateDismissed) || nativeUpdated;
  const nativeProgressText = native.progress?.phase === 'downloading' ? t('native.downloadingPercent', { percent: native.progress.percent })
    : native.progress?.phase === 'verifying' ? t('native.verifyingSha')
    : native.progress?.phase === 'extracting' ? t('common.installing')
    : t('common.preparingDownload');
  const startShare = () => {
    if (!isDesktopApp) { void service.share(); return; }
    if (native.needsInstall) { setNativeSharePrompt(true); return; }
    capture();
  };
  const installAndShare = async () => {
    if (!(await native.install())) return;
    if (!service.getSnapshot().room) return;
    setNativeSharePrompt(false);
    capture();
  };
  const shareWithoutInstall = () => {
    setNativeSharePrompt(false);
    capture();
  };
  useEffect(() => { setPaused(false); service.setPlaybackPaused(false); }, [state.video, service]);
  useEffect(() => {
    const syncFullscreen = () => setFullscreenView(!!document.fullscreenElement);
    const syncPip = () => setPipView(!!document.pictureInPictureElement);
    document.addEventListener('fullscreenchange', syncFullscreen);
    document.addEventListener('enterpictureinpicture', syncPip);
    document.addEventListener('leavepictureinpicture', syncPip);
    return () => {
      document.removeEventListener('fullscreenchange', syncFullscreen);
      document.removeEventListener('enterpictureinpicture', syncPip);
      document.removeEventListener('leavepictureinpicture', syncPip);
    };
  }, []);
  useEffect(() => {
    if (!wide) return;
    const exitWide = (event: KeyboardEvent) => {
      if (event.key !== 'Escape' || document.fullscreenElement || document.querySelector('dialog[open]')) return;
      service.savePreferences({ ...service.getSnapshot().preferences, wide: false });
    };
    document.addEventListener('keydown', exitWide);
    return () => document.removeEventListener('keydown', exitWide);
  }, [wide, service]);
  const owner = state.members.find(person => person.isOwner);
  const selected = state.members.find(person => person.uid === state.selected);
  const entries:CouchEntry[] = state.members.filter(person => person !== owner).map(person => ({ key:String(person.uid), name:person.name, you:person.uid === state.uid, selectable:true, status:{ tone:person.sharing ? 'live' : 'off', labelKey:person.sharing ? 'state.peer.connected' : 'state.peer.present', icon:person.sharing ? 'share' : 'users', comic:'signal-connected' } }));
  const fitOptions = [
    ['contain', 'fitContain', 'playback.fit.contain'],
    ['cover', 'fitCover', 'playback.fit.cover'],
    ['fill', 'fitStretch', 'playback.fit.fill'],
  ] as const;
  const toggleFullscreen = () => { const element = document.querySelector<HTMLElement>('.lr-tv-screen'); const task = document.fullscreenElement ? document.exitFullscreen() : element?.requestFullscreen(); void task?.catch(() => {}); };
  const togglePip = async () => {
    const video = document.querySelector<HTMLVideoElement>('#agora-player video');
    if (!video) return;
    try { if (document.pictureInPictureElement) await document.exitPictureInPicture(); else await video.requestPictureInPicture(); }
    catch { /* picture-in-picture is unavailable in this browser */ }
  };
  return <><main className={`lr-room sw-room${wide ? ' is-wide' : ''}`}>{showNativeUpdate && <div className={`lr-notice sw-native-update${native.error ? ' is-bad' : nativeUpdated ? ' is-good' : ''}`} role="status">
    <span className="lr-pill"><Glyph name={native.error ? 'alert' : nativeUpdated ? 'check' : 'arrowDown'}/>{native.error ? t('native.updateNoticeError', { error: native.error }) : nativeUpdated ? t('native.updateNoticeDone', { version: native.status?.installedVersion || native.status?.latestVersion || '' }) : native.installing ? t('native.updateNoticeProgress', { percent: native.progress?.percent ?? 0 }) : t('native.updateNoticeAvailable', { version: native.status?.latestVersion || '' })}</span>
    {!native.installing && !nativeUpdated && <button className="lr-btn is-dense is-quiet" onClick={() => void updateNative()}>{t('common.update')}</button>}
    {!native.installing && <button className="lr-btn is-dense is-quiet" onClick={() => { setNativeUpdateDismissed(true); setNativeUpdated(false); }} aria-label={t('common.dismiss')}><Glyph name="x"/></button>}
  </div>}<div className="sw-room-heading"><div><h1>{state.room?.name}</h1><p>{state.room?.description || t('room.defaultDescription')}</p></div><span className="sw-count">{t('room.statsLine', { online: state.members.length, sharing: state.members.filter(person => person.sharing).length })}</span></div>
    <div className="lr-scene"><StageTv label={t('room.sharedScreen')} live={!!state.video} indicator={<span className={`sw-tv-lamp${state.connected ? ' is-live' : ''}`} aria-label={state.connection}/>}>
      <VideoSurface state={state} paused={paused} service={service}/>{!state.video && <StageOverlay icon={state.connecting ? 'loader' : 'tv'} comic={state.connecting ? 'signal-connecting' : 'waiting-for-host'} waiting={state.connecting} message={state.connecting ? t('room.connectingMedia') : selected ? t('room.memberNotSharing', { name: selected.name }) : t('room.waitingAnyone')}/>}
      <div className="sw-playback"><span className="sw-watching">{state.video ? `${paused ? t('room.paused') : t('room.watching')} · ${selected?.name || t('room.sharedScreen')}${state.selected === state.uid ? t('common.youSuffix') : ''}` : t('room.pickMemberToSwitch')}</span><div className="sw-playback-tools">
        <Btn icon={paused ? 'play' : 'pause'} title={paused ? 'playback.play' : 'playback.pause'} size="dense" quiet pressed={paused} disabled={!state.video} onClick={() => { const next = !paused; setPaused(next); service.setPlaybackPaused(next); }}/>
        <Btn icon={state.preferences.muted ? 'speakerOff' : 'speaker'} title={state.preferences.muted ? 'playback.unmute' : 'playback.mute'} size="dense" quiet onClick={() => service.savePreferences({ ...state.preferences,muted:!state.preferences.muted })}/>
        <label className="sw-volume"><input type="range" min={0} max={100} value={state.preferences.volume} onChange={event => service.savePreferences({ ...state.preferences,volume:Number(event.target.value) })} aria-label={tv('playback.volumeBasic')}/></label>
        <span className="sw-playback-sep" aria-hidden="true"/>
        <Btn icon="switchSource" title="playback.viewControls" size="dense" quiet onClick={members}/>
        <Btn icon="sliders" title="playback.more" size="dense" quiet onClick={settings}/>
        <Btn icon={pipView ? 'pipExit' : 'pip'} title={pipView ? 'playback.exitPip' : 'playback.pip'} size="dense" quiet disabled={!state.video} onClick={() => void togglePip()}/>
        <div className="sw-fit-group" role="group" aria-label={tv('playback.pictureFit')}>{fitOptions.map(([fit, icon, title]) => <Btn key={fit} icon={icon} title={title} size="dense" quiet pressed={state.preferences.fit === fit} onClick={() => service.savePreferences({ ...state.preferences,fit })}/>)}</div>
        {!fullscreenView && <span className="sw-wide-toggle"><Btn icon={wide ? 'theaterExit' : 'theater'} title={wide ? 'playback.exitWide' : 'playback.wide'} size="dense" quiet pressed={wide} onClick={() => service.savePreferences({ ...state.preferences, wide: !wide })}/></span>}
        <Btn icon={fullscreenView ? 'contract' : 'expand'} title={fullscreenView ? 'playback.exitFullscreen' : 'playback.fullscreen'} size="dense" quiet onClick={toggleFullscreen}/>
      </div></div>
    </StageTv><div className="lr-host-controls"><div className="lr-media-controls lr-host-share-controls"><div className="lr-host-action-dock">
      {state.sharing ? <Btn icon="stop" tone="danger" title="host.stop" cap="host.stop" disabled={state.busy} onClick={() => void service.stop()}/> : <Btn icon="share" tone="primary" title="host.start" cap="host.start" busy={state.connecting} disabled={state.busy || state.connecting} onClick={startShare}/>}
    </div><div className="lr-host-tool-dock"><Btn icon="sliders" title="host.settings.button" cap="host.settings.button" onClick={settings}/><Btn icon="link" title="host.invite.copy" cap="host.invite.copy" onClick={() => void service.copyInvite()}/><Action icon="refresh" onClick={() => void service.refresh()} disabled={state.busy}>{t('common.refresh')}</Action><Action icon="users" onClick={members}>{t('room.members')}</Action><Action icon="arrowLeft" onClick={() => void service.leave()} disabled={state.busy}>{t('room.leave')}</Action></div></div></div>
    <p className="sw-stage-caption">{state.caption}</p><div className="sw-roster"><Couch view="host" host={owner ? { key:String(owner.uid),name:owner.name,you:owner.uid === state.uid,selected:state.selected === owner.uid,onSelect:() => void service.select(owner.uid) } : undefined} entries={entries} selectedKey={state.selected === undefined ? undefined : String(state.selected)} onSelect={key => void service.select(Number(key))} footerAction={<><span className="lr-couch-count sw-total-count" aria-label={t('room.membersCountWeb', { count: state.members.length })}><Glyph name="users" size={14}/><b>{state.members.length}</b></span><button className="lr-btn is-dense is-quiet" onClick={members}><Glyph name="users" size={14}/><span className="lr-cap">{t('room.membersTitle')}</span></button></>}/></div></div>
    <div className="lr-deck"><Row><span className="sw-room-code"><Glyph name="tv"/><span>{state.room?.id.toUpperCase()}</span></span><NameTag name={state.name} identity={String(state.uid)}/><span className="lr-spacer"/><Action icon="gauge" onClick={connection}>{t('room.connection')}</Action>{state.room?.isOwner && <Action icon="pencil" onClick={edit}>{t('room.editRoomLower')}</Action>}<details className="sw-invite"><summary>{t('room.inviteShortLabel')}</summary><input className="lr-invite-url" readOnly value={state.room ? inviteUrl(state.room) : ''} aria-label={t('room.inviteUrlLabel')} onFocus={event => event.currentTarget.select()}/></details></Row></div>
  </main>
  {nativeSharePrompt && <Modal title={t('native.installVolcFull')} close={() => { if (!native.installing) setNativeSharePrompt(false); }}>
    <div className="sw-native-modal">
      <span className="sw-native-badge">{t('common.recommended')}</span>
      <p>{t('native.firstSharePromptBody')}</p>
      {native.installing && <div className="sw-native-download"><div className="sw-native-progress"><span style={{ width:`${Math.max(0, Math.min(100, native.progress?.percent || 0))}%` }}/></div><small>{nativeProgressText}</small></div>}
      {native.error && <p className="sw-native-error">{native.error}</p>}
    </div>
    <footer className="sw-dialog-footer">
      <Action icon="share" onClick={shareWithoutInstall} disabled={native.installing}>{t('native.shareAnyway')}</Action>
      <Action icon="arrowDown" primary onClick={() => void installAndShare()} disabled={native.installing || state.busy || state.connecting}>{native.installing ? t('common.installing') : t('native.installAndShare')}</Action>
    </footer>
  </Modal>}</>;
}
const qualityLabel = (q: number) => [
  t('common.unknown'),
  t('conn.qualityExcellent'),
  t('conn.qualityGood'),
  t('conn.qualityFair'),
  t('conn.qualityPoor'),
  t('conn.qualityBad'),
  t('conn.disconnected'),
][q] || t('common.unknown');
const formatSize = (width: number, height: number) => width > 0 && height > 0 ? `${width}×${height}` : '—';
const formatBitrate = (value?: number) => value && value > 0 ? `${(value / 1_000_000).toFixed(1)} Mbps` : '—';
const formatBandwidth = (kbps?: number) => kbps !== undefined && kbps > 0 ? (kbps >= 1000 ? `${(kbps / 1000).toFixed(1)} Mbps` : `${Math.round(kbps)} Kbps`) : '—';
const formatPercent = (value: number) => Number.isFinite(value) && value > 0 ? `${value.toFixed(value >= 10 ? 0 : 2)}%` : '0%';
const surfaceLabel = (surface: string) => surface === 'monitor' ? t('conn.surfaceMonitor') : surface === 'window' ? t('conn.surfaceWindow') : surface === 'browser' ? t('conn.surfaceTab') : t('conn.surfaceUnknown');
function ConnectionDetails({ state, service, close }: { state:RoomState; service:RoomService; close:() => void }) {
  const { t } = useTr();
  const [snapshot, setSnapshot] = useState<ConnectionSnapshot>(() => service.getConnectionSnapshot());
  useEffect(() => {
    const timer = setInterval(() => setSnapshot(service.getConnectionSnapshot()), 2000);
    return () => clearInterval(timer);
  }, [service]);
  const local = snapshot.local, remote = snapshot.remote, network = snapshot.network;
  return <Modal title={t('room.connectionTitle')} close={close} wide><div className="sw-connection">
    <div className="sw-connection-head"><span className="sw-room-code"><Glyph name="tv"/><span>{state.room?.id.toUpperCase()}</span></span><span className="sw-connection-state" data-state={snapshot.connected ? 'live' : snapshot.connecting ? 'busy' : 'idle'}>{snapshot.connected ? t('conn.mediaConnected') : snapshot.connecting ? t('setup.connecting') : t('conn.mediaDisconnected')}</span></div>
    <div className="sw-connection-grid">
      <section className="sw-connection-card"><h3><Glyph name="display"/>{t('conn.localCapture')}</h3>{local ? <dl>
        <dt>{t('conn.resolution')}</dt><dd>{formatSize(local.width, local.height)}</dd>
        <dt>{t('conn.captureFps')}</dt><dd>{formatFps(local.captureFrameRate)}</dd>
        <dt>{t('conn.sendFps')}</dt><dd>{formatFps(local.sendFrameRate)}</dd>
        <dt>{t('conn.codec')}</dt><dd>{local.codec || '—'}</dd>
        <dt>{t('conn.sendBitrate')}</dt><dd>{formatBitrate(local.sendBitrate)}{(local.targetBitrate ?? 0) > 0 ? ` / ${formatBitrate(local.targetBitrate)}` : ''}</dd>
        <dt>{t('conn.sourceAudio')}</dt><dd>{local.hasAudio ? t('conn.included') : t('conn.notIncluded')}</dd>
        <dt>{t('conn.captureSource')}</dt><dd>{surfaceLabel(local.surface)}</dd>
      </dl> : <p className="sw-connection-empty">{state.sharing ? t('conn.fetchingStats') : t('conn.notSharing')}</p>}</section>
      <section className="sw-connection-card"><h3><Glyph name="eye"/>{t('conn.remoteStream')}</h3>{remote ? <dl>
        <dt>{t('conn.member')}</dt><dd>{remote.name}</dd>
        <dt>{t('conn.resolution')}</dt><dd>{formatSize(remote.width, remote.height)}</dd>
        <dt>{t('conn.recvDecodeFps')}</dt><dd>{formatFps(remote.receiveFrameRate)} / {formatFps(remote.decodeFrameRate)}</dd>
        <dt>{t('conn.renderFps')}</dt><dd>{formatFps(snapshot.playback?.fps)}</dd>
        <dt>{t('conn.droppedFrames')}</dt><dd>{snapshot.playback ? `${snapshot.playback.dropped} / ${snapshot.playback.total} (${formatPercent(snapshot.playback.droppedPercent)})` : '—'}</dd>
        <dt>{t('conn.codec')}</dt><dd>{remote.codec || '—'}</dd>
        <dt>{t('conn.recvBitrate')}</dt><dd>{formatBitrate(remote.receiveBitrate)}</dd>
        <dt>{t('conn.packetLoss')}</dt><dd>{formatPercent(remote.packetLossRate)}</dd>
        <dt>{t('conn.e2eLatency')}</dt><dd>{remote.endToEndDelay > 0 ? `${remote.endToEndDelay} ms` : '—'}</dd>
      </dl> : <p className="sw-connection-empty">{state.video ? (state.selected === state.uid ? t('conn.previewingOwn') : t('conn.waitingRemoteStats')) : t('conn.notWatching')}</p>}</section>
      <section className="sw-connection-card"><h3><Glyph name="network"/>{t('conn.network')}</h3>{network ? <dl>
        <dt>{t('conn.rtt')}</dt><dd>{network.rtt !== undefined ? `${network.rtt} ms` : '—'}</dd>
        <dt>{t('conn.uplinkBandwidth')}</dt><dd>{formatBandwidth(network.uplinkKbps)}</dd>
        <dt>{t('conn.sendBitrate')}</dt><dd>{formatBitrate(network.sendBitrate)}</dd>
        <dt>{t('conn.recvBitrate')}</dt><dd>{formatBitrate(network.recvBitrate)}</dd>
        <dt>{t('conn.networkQuality')}</dt><dd>{qualityLabel(network.quality)}</dd>
      </dl> : <p className="sw-connection-empty">{t('conn.statsOnConnect')}</p>}</section>
    </div>
    <p className="sw-settings-note">{t('conn.statsRefreshNote')}</p>
  </div></Modal>;
}
function Choices<T extends string | number>({ label, options, value, onChange }: { label:string; options:[T,string][]; value:T; onChange:(value:T) => void }) {
  return <div className="lr-door-group"><strong className="lr-field-cap">{label}</strong><div className="lr-row-group" role="group" aria-label={label}>{options.map(([item,title]) => <Chip key={item} title={title} selected={value === item} onClick={() => onChange(item)}>{title}</Chip>)}</div></div>;
}
function NativeComponentSettings({ state, service }: { state:RoomState; service:RoomService }) {
  const { t } = useTr();
  const native = useNativeComponent(state.room?.provider, () => service.activateNativeRtc());
  const [updated, setUpdated] = useState(false);
  if (!native.enabled || !native.status?.supported) return null;
  const installed = !!native.status.available;
  if (installed && !native.status.updateAvailable && !updated) return null;
  const progressText = native.progress?.phase === 'downloading' ? t('native.downloadingPercent', { percent: native.progress.percent })
    : native.progress?.phase === 'verifying' ? t('native.verifyingSha')
    : native.progress?.phase === 'extracting' ? t('common.installing')
    : t('common.preparingDownload');
  const latest = native.status.latestVersion || t('common.newVersionWord');
  const update = async () => { if (await native.update()) setUpdated(true); };
  return <div className="lr-door-group sw-native-settings">
    <strong className="lr-field-cap">{t('native.volcAddon')} {!installed && <span className="sw-native-badge">{t('common.recommended')}</span>}</strong>
    {installed ? <>
      <p className="sw-settings-note">{updated ? t('native.updatedToRestart', { version: latest }) : t('native.currentUpdateAvailable', { current: native.status.installedVersion || t('native.installedState'), latest })}</p>
      {native.installing ? <div className="sw-native-download"><div className="sw-native-progress"><span style={{ width:`${Math.max(0, Math.min(100, native.progress?.percent || 0))}%` }}/></div><small>{progressText}</small></div>
        : <Action icon="arrowDown" primary onClick={() => void update()} disabled={state.busy || state.connecting || updated}>{updated ? t('native.updated') : t('native.updateTo', { version: latest })}</Action>}
    </> : <>
      <p className="sw-settings-note">{t('native.improveFpsShort')}</p>
      {native.installing ? <div className="sw-native-download"><div className="sw-native-progress"><span style={{ width:`${Math.max(0, Math.min(100, native.progress?.percent || 0))}%` }}/></div><small>{progressText}</small></div>
        : <Action icon="arrowDown" primary onClick={() => void native.install()} disabled={state.sharing || state.busy || state.connecting}>{state.sharing ? t('native.stopShareToInstall') : t('native.installVolc')}</Action>}
    </>}
    {native.error && <p className="sw-native-error">{native.error}</p>}
  </div>;
}
function Settings({ state, service, close }: { state:RoomState; service:RoomService; close:() => void }) {
  const { t } = useTr();
  const isZego = state.room?.provider === 'zego';
  const [draft, setDraft] = useState<Preferences>(() => {
    const value = state.preferences;
    return {
      ...value,
      ...(isZego && (value.resolution === '1440' || value.resolution === 'native') ? { resolution:'1080' as const } : {}),
      ...(isZego && value.bitrate > ZEGO_MAX_BITRATE ? { bitrate:ZEGO_MAX_BITRATE } : {}),
    };
  });
  const change = (patch:Partial<Preferences>, immediate = false) => { setDraft(previous => ({ ...previous,...patch })); if (immediate) service.savePreferences({ ...state.preferences,...patch }); };
  const presets:[string,Preferences['resolution'],Preferences['fps'],Preferences['bitrate']][] = [
    [t('settings.presetLight'),'720',30,3000],
    [t('settings.presetHd'),'1080',30,5000],
    [t('settings.presetHighFps'),'1080',60,16000],
  ];
  const presetNodes = <div className="lr-tiles">{presets.map(([title,resolution,fps,bitrate]) => <button type="button" key={title} className={`lr-tile${draft.bitrateMode === 'auto' && draft.resolution === resolution && draft.fps === fps ? ' is-selected' : ''}`} aria-pressed={draft.bitrateMode === 'auto' && draft.resolution === resolution && draft.fps === fps} onClick={() => change({ resolution,fps,bitrate,bitrateMode:'auto' })}><QualityTileGlyph resolution={`${resolution}p`} framerate={fps}/><strong>{title}</strong><small>{resolution}p {fps} {t('common.fpsUnit')}</small></button>)}</div>;
  const resolutionOptions = ([['480','480p'],['720','720p'],['1080','1080p'],['1440','1440p'],...(isDesktopApp ? [['native',t('settings.nativeResolution')] as [Preferences['resolution'],string]] : [])] as [Preferences['resolution'],string][]).filter(([value]) => !isZego || (value !== '1440' && value !== 'native'));
  const maxBitrateMbps = isZego ? ZEGO_MAX_BITRATE / 1000 : 16;
  const autoBitrate = Math.min(automaticBitrate(draft), isZego ? ZEGO_MAX_BITRATE : 16000);
  const bitrateMbps = draft.bitrateMode === 'auto' ? 0 : Math.max(1, Math.min(maxBitrateMbps, Math.round(draft.bitrate / 1000)));
  const bitrateFill = `${maxBitrateMbps > 0 ? (bitrateMbps / maxBitrateMbps) * 100 : 0}%`;
  const volumeFill = `${Math.max(0, Math.min(100, draft.volume))}%`;
  const resText = draft.resolution === 'native' ? t('settings.nativeResolution') : `${draft.resolution}p`;
  const brText = draft.bitrateMode === 'auto' ? t('common.autoRate', { rate: autoBitrate / 1000 }) : `${draft.bitrate / 1000} Mbps`;
  return <Modal title={t('room.sharingSettings')} close={close} wide><SharingSettings id="sharing-options" open presets={presetNodes} pictureSummary={<span className="lr-sharing-picture-summary"><span>{resText}</span><span>{draft.fps} fps</span><span>{brText}</span></span>} picture={<>
    <Choices label={t('settings.targetResolution')} options={resolutionOptions} value={draft.resolution} onChange={resolution => change({ resolution })}/>{isZego && <p className="sw-settings-note">{t('settings.zegoLimitNote')}</p>}
    <div className="lr-sharing-limits"><Choices label={t('settings.targetFps')} options={([15,24,30,60] as const).map(value => [value,`${value} fps`])} value={draft.fps} onChange={fps => change({ fps })}/><div className="lr-door-group"><strong className="lr-field-cap">{t('settings.maxBitrate')}</strong><label className="lr-slider"><input type="range" min={0} max={maxBitrateMbps} step={1} value={bitrateMbps} style={{ '--range-fill':bitrateFill } as CSSProperties} onChange={e => { const v = Number(e.target.value); change(v === 0 ? { bitrateMode:'auto',bitrate:autoBitrate } : { bitrateMode:'manual',bitrate:v * 1000 }); }}/><output>{bitrateMbps === 0 ? t('common.autoRate', { rate: autoBitrate / 1000 }) : `${bitrateMbps} Mbps`}</output></label></div></div>
    <Choices label={t('settings.networkPref')} options={[['detail',t('settings.optDetail')],['balanced',t('settings.optBalanced')],['motion',t('settings.optMotion')]]} value={draft.optimization} onChange={optimization => change({ optimization })}/>
    <Choices label={t('settings.videoFit')} options={[['contain',t('settings.fitContain')],['cover',t('settings.fitCover')],['fill',t('settings.fitFill')]]} value={draft.fit} onChange={fit => change({ fit },true)}/>
  </>} audio={<>
    <div className="lr-door-group"><SwitchItem checked={draft.audio} onChange={audio => change({ audio })} label={t('settings.shareSourceAudio')} icon="speaker"/><p className="sw-settings-note">{isDesktopApp ? t('settings.desktopAudioNote') : t('settings.browserAudioNote')}</p></div>
    {isDesktopApp && <SwitchItem checked={draft.filterVoice} onChange={filterVoice => change({ filterVoice })} label={t('settings.filterVoiceDefault')} icon="headphonesOff"/>}
    <SwitchItem checked={draft.includeSelf} onChange={includeSelf => change({ includeSelf })} label={t('settings.allowCurrentTab')} icon="window"/>
    <div className="lr-door-group"><strong className="lr-field-cap">{t('settings.playbackVolume')}</strong><label className="lr-slider"><Glyph name="speaker"/><input type="range" min={0} max={100} value={draft.volume} style={{ '--range-fill':volumeFill } as CSSProperties} onChange={event => change({ volume:Number(event.target.value) },true)} aria-label={t('settings.playbackVolume')}/><output>{draft.volume}%</output></label></div>
    <SwitchItem checked={draft.muted} onChange={muted => change({ muted },true)} label={t('settings.mutePlayback')} icon="speakerOff"/>
  </>}/><NativeComponentSettings state={state} service={service}/><footer className="sw-dialog-footer"><Action icon="refresh" onClick={() => { setDraft({ ...defaults }); service.savePreferences({ ...state.preferences,volume:defaults.volume,muted:defaults.muted,fit:defaults.fit }); }}>{t('settings.reset')}</Action><span className="sw-settings-note">{t('settings.footerNote')}</span><Action icon="check" primary onClick={() => { service.savePreferences(draft); close(); }}>{t('common.saveSettings')}</Action></footer></Modal>;
}
function RoomEditor({ room, state, service, close, busy }: { room?:Room; state:RoomState; service:RoomService; close:() => void; busy:boolean }) {
  const { t } = useTr();
  const { data:status, error:statusError } = useServiceStatus(!room);
  const [provider, setProvider] = useState<RtcProvider>(() => providerKeys.find(key => state.providers[key]) || 'agora');
  useEffect(() => {
    if (room || !status || !lowBalance(status[provider])) return;
    const available = providerKeys.find(key => state.providers[key] && !lowBalance(status[key]));
    if (available) setProvider(available);
  }, [room, status, provider, state.providers]);
  return <Modal title={room ? t('room.editRoom') : t('room.createRoomModalTitle')} close={close}><form className="sw-form" onSubmit={async event => { event.preventDefault(); const form = new FormData(event.currentTarget); if (await service.saveRoom({ name:String(form.get('name')),description:String(form.get('description')),provider },room)) close(); }}>
    <label>{t('room.roomName')} {!room && <small>{t('common.optional')}</small>}<span className="lr-input"><Glyph name="tv"/><input name="name" defaultValue={room?.name} placeholder={room ? t('room.enterRoomName') : t('room.leaveBlankForName', { name: state.name })} required={!!room} maxLength={40} autoFocus/></span></label><label>{t('room.roomDesc')} <small>{t('common.optional')}</small><textarea name="description" defaultValue={room?.description} placeholder={t('room.roomDescPlaceholder')} maxLength={160} rows={3}/></label>{!room && <fieldset className="sw-provider-list"><legend>{t('room.rtcProvider')}</legend>{providerKeys.filter(key => state.providers[key]).map(key => { const usage = status?.[key]; return <label key={key}><input type="radio" name="provider" checked={provider === key} onChange={() => setProvider(key)} disabled={!state.providers[key] || lowBalance(usage)}/><span className="sw-provider-content"><span className="sw-provider-heading"><strong>{providerLabel(key)}{recommendedProviders.has(key) && <em className="sw-provider-badge">{t('common.recommended')}</em>}</strong><small>{!state.providers[key] ? t('provider.notConfigured') : usage?.status === 'ok' ? t('room.providerBalance', { remaining: formatAmount(usage.remaining), total: formatAmount(usage.total), unit: displayUnit(usage.unit), limitNote: lowBalance(usage) ? t('room.limitReachedSuffix') : '' }) : statusError && !usage ? t('status.queryFailed') : usageMessage(usage)}</small></span><UsageProgress name={providerLabel(key)} usage={usage || {status:'loading'}}/></span></label>; })}<p className="sw-settings-note">{t('room.providerRuleNote')}</p></fieldset>}<p className="sw-settings-note">{t('room.appearInLobbyNote')}</p><Action icon="arrowRight" primary type="submit" disabled={busy || (!room && (!state.providers[provider] || lowBalance(status?.[provider])))}>{room ? t('common.saveChanges') : t('room.createAndEnter')}</Action>
  </form></Modal>;
}
function NativeEntryPrompt({ onDone }: { onDone:(proceed:boolean) => void }) {
  const { t } = useTr();
  const [installing, setInstalling] = useState(false);
  const [progress, setProgress] = useState<DesktopNativeComponentProgress>();
  const [error, setError] = useState<string>();
  useEffect(() => {
    const unsubscribe = desktopBridge?.onNativeComponentProgress?.(setProgress);
    return () => { unsubscribe?.(); };
  }, []);
  const progressText = progress?.phase === 'downloading' ? t('native.downloadingPercent', { percent: progress.percent })
    : progress?.phase === 'verifying' ? t('native.verifyingSha')
    : progress?.phase === 'extracting' ? t('common.installing')
    : t('common.preparingDownload');
  const install = async () => {
    if (!desktopBridge?.nativeComponent) { onDone(true); return; }
    setInstalling(true);
    setError(undefined);
    try {
      const result = await desktopBridge.nativeComponent({ operation: 'install' });
      if (!result.available) throw new Error(t('native.notFoundAfterInstall'));
      setNativeComponentStatus(result);
      onDone(true);
    } catch (reason) {
      setError(reason instanceof Error ? reason.message : String(reason));
      setInstalling(false);
    }
  };
  return <Modal title={t('native.installVolcFull')} close={() => { if (!installing) onDone(true); }}>
    <div className="sw-native-gate">
      <div className="sw-native-gate-head">
        <span className="sw-native-gate-icon"><Glyph name="tv"/></span>
        <div><span className="sw-native-badge">{t('common.recommended')}</span><h3>{t('native.notInstalledTitle')}</h3></div>
      </div>
      <p>{t('native.improveFpsOnce')}</p>
      {installing && <div className="sw-native-download"><div className="sw-native-progress"><span style={{ width:`${Math.max(0, Math.min(100, progress?.percent || 0))}%` }}/></div><small>{progressText}</small></div>}
      {error && <p className="sw-native-error">{error}</p>}
    </div>
    <footer className="sw-dialog-footer">
      <Action icon="share" onClick={() => onDone(true)} disabled={installing}>{t('native.skipAndJoin')}</Action>
      <Action icon="arrowDown" primary onClick={() => void install()} disabled={installing}>{installing ? t('common.installing') : t('native.installNow')}</Action>
    </footer>
  </Modal>;
}
type UpdateDialog =
  | { kind:'available'; status:DesktopUpdateStatus }
  | { kind:'installing'; status?:DesktopUpdateStatus }
  | { kind:'latest'; status:DesktopUpdateStatus; required?:string }
  | { kind:'manual'; currentVersion:string; latestVersion:string }
  | { kind:'error'; message:string; retry:'check'|'install' };
const majorVersion = (version?:string) => {
  const match = /^v?(\d+)/i.exec(String(version || '').trim());
  return match ? Number(match[1]) : Number.NaN;
};
const fallbackLatestVersion = () => (majorVersion(appVersion) >= 2 ? appVersion : '2.0.0');
const isLegacyDesktopUpdate = (current?:string, latest?:string) => {
  const cur = majorVersion(current);
  if (!Number.isFinite(cur) || cur >= 2) return false;
  const lat = majorVersion(latest || fallbackLatestVersion());
  return !Number.isFinite(lat) || lat >= 2;
};
const updateSpeed = (bytes:number) => bytes >= 1048576 ? `${(bytes / 1048576).toFixed(1)} MB/s` : bytes > 0 ? `${Math.max(1, Math.round(bytes / 1024))} KB/s` : '';
const updateProgressText = (progress?:DesktopUpdateProgress) => {
  if (!progress) return t('updater.preparing');
  if (progress.phase === 'native') return progress.percent >= 100 ? t('updater.nativeUpdated') : t('updater.nativeUpdating', { percent: Math.round(progress.percent) });
  if (progress.phase === 'starting' || progress.percent >= 100) return t('updater.restarting');
  if (progress.percent < 0) return t('updater.selectingMirror');
  const speed = updateSpeed(progress.bytesPerSecond);
  return speed
    ? t('updater.downloadingWithSpeed', { percent: Math.round(progress.percent), speed })
    : t('updater.downloadingNoSpeed', { percent: Math.round(progress.percent) });
};
function UpdatePrompt({ dialog, progress, onDismiss, onInstall }: { dialog:UpdateDialog; progress?:DesktopUpdateProgress; onDismiss:()=>void; onInstall:()=>void }) {
  const { t } = useTr();
  const installing = dialog.kind === 'installing';
  const manual = dialog.kind === 'manual';
  const status = dialog.kind === 'error' || dialog.kind === 'manual' ? undefined : dialog.status;
  const version = manual ? dialog.latestVersion : (status?.latestVersion || status?.currentVersion || '');
  const title = dialog.kind === 'error'
    ? (dialog.retry === 'install' ? t('updater.updateFailedTitle') : t('updater.checkUpdates'))
    : dialog.kind === 'latest'
      ? t('updater.checkUpdates')
      : installing
        ? t('updater.updatingTitle')
        : t('updater.newVersionTitle', { version });
  const heading = dialog.kind === 'error'
    ? (dialog.retry === 'install' ? t('updater.updateIncompleteHeading') : t('updater.checkFailedHeading'))
    : dialog.kind === 'latest'
      ? t('updater.latestHeading')
      : manual
        ? t('updater.manualHeading')
        : installing
          ? t('updater.downloadingHeading')
          : t('updater.availableHeading');
  const releasesUrl = 'https://github.com/Nth2Miss/Piik-RTC/releases/latest';
  const proxyDownloadUrl = `https://gh-proxy.org/https://github.com/Nth2Miss/Piik-RTC/releases/download/v${version}/Piik-RTC-v${version}.exe`;
  return <Modal title={title} close={onDismiss}>
    <div className="sw-native-gate">
      <div className="sw-native-gate-head">
        <span className="sw-native-gate-icon"><Glyph name={dialog.kind === 'error' ? 'alert' : 'arrowDown'}/></span>
        <div><span className="sw-native-badge">{t('updater.badge')}</span><h3>{heading}</h3></div>
      </div>
      {dialog.kind === 'error' ? <p>{dialog.message}</p> : dialog.kind === 'latest' ? <p>{dialog.required ? t('updater.belowRequired', { current: status?.currentVersion || '', latest: status?.latestVersion || '', required: dialog.required }) : t('updater.alreadyLatest', { current: status?.currentVersion || '' })}</p> : manual ? <>
        <p>{t('updater.legacyManualNote', { current: dialog.currentVersion, latest: version })}</p>
      </> : <>
        <p>{t('updater.availableNote', { current: status?.currentVersion || '', latest: version })}</p>
        {installing && <div className="sw-native-download"><div className="sw-native-progress"><span style={{ width:`${Math.max(0, Math.min(100, progress?.percent || 0))}%` }}/></div><small>{updateProgressText(progress)}</small></div>}
      </>}
    </div>
    <footer className="sw-dialog-footer">
      {!installing && <Action icon="x" onClick={onDismiss}>{dialog.kind === 'available' || manual ? t('common.later') : t('common.close')}</Action>}
      {manual && <>
        <a className="lr-btn" href={releasesUrl} target="_blank" rel="noreferrer"><Glyph name="link"/><span className="lr-cap">GitHub Releases</span></a>
        <a className="lr-btn is-primary" href={proxyDownloadUrl} target="_blank" rel="noreferrer"><Glyph name="arrowDown"/><span className="lr-cap">{t('updater.mirrorDownload')}</span></a>
      </>}
      {(dialog.kind === 'available' || dialog.kind === 'error') && <Action icon="arrowDown" primary onClick={onInstall}>{dialog.kind === 'error' ? (dialog.retry === 'install' ? t('updater.retryDownload') : t('updater.retryCheck')) : t('updater.updateNow')}</Action>}
    </footer>
  </Modal>;
}
function VersionEntryPrompt({ room, onDone, onUpdate }: { room:Room; onDone:() => void; onUpdate:() => void }) {
  const { t } = useTr();
  const directUpdate = !!desktopBridge?.checkUpdate && !!desktopBridge?.installUpdate;
  return <Modal title={t('updater.versionReqTitle')} close={onDone}>
    <div className="sw-native-gate">
      <div className="sw-native-gate-head">
        <span className="sw-native-gate-icon"><Glyph name="alert"/></span>
        <div><span className="sw-native-badge">{t('updater.versionReqBadge')}</span><h3>{t('updater.versionReqHeading')}</h3></div>
      </div>
      {directUpdate
        ? <p>{t('updater.versionReqBodyDirect', { version: room.minVersion || '' })}</p>
        : <p>{t('updater.versionReqBodyContext', { version: room.minVersion || '' })}</p>}
    </div>
    <footer className="sw-dialog-footer">
      {directUpdate
        ? <><Action icon="x" onClick={onDone}>{t('common.laterAlt')}</Action><Action icon="arrowDown" primary onClick={onUpdate}>{t('updater.updateNow')}</Action></>
        : <Action icon="check" primary onClick={onDone}>{t('common.ok')}</Action>}
    </footer>
  </Modal>;
}
function App({ service }: { service:RoomService }) {
  const { lang, t } = useTr();
  const state = useSyncExternalStore(service.subscribe, service.getSnapshot);
  useEffect(() => { service.syncLanguage(); }, [lang, service]);
  useEffect(() => {
    if (isDesktopApp || state.view !== 'room') return;
    const confirmLeave = (event: BeforeUnloadEvent) => {
      event.preventDefault();
      event.returnValue = true;
    };
    window.addEventListener('beforeunload', confirmLeave);
    return () => window.removeEventListener('beforeunload', confirmLeave);
  }, [state.view]);
  const [statusPage, setStatusPage] = useState(location.hash === '#status');
  useEffect(() => { const update = () => setStatusPage(location.hash === '#status'); window.addEventListener('hashchange', update); return () => window.removeEventListener('hashchange', update); }, []);
  const [dialog,setDialog] = useState<'create'|'edit'|'join'|'settings'|'help'|'members'|'connection'|'capture'|null>(null);
  const [removing,setRemoving] = useState<Room>();
  const [troubleshooting,setTroubleshooting] = useState(false);
  const [entryStatus,setEntryStatus] = useState<DesktopNativeComponentStatus>();
  const entryResolve = useRef<((proceed:boolean) => void) | null>(null);
  const [blockedRoom,setBlockedRoom] = useState<Room>();
  const versionResolve = useRef<((proceed:boolean) => void) | null>(null);
  const [updateDialog,setUpdateDialog] = useState<UpdateDialog>();
  const [updateProgress,setUpdateProgress] = useState<DesktopUpdateProgress>();
  const [checkingUpdate,setCheckingUpdate] = useState(false);
  const legacyDesktopVersion = useRef('');
  const legacyPromptShown = useRef(false);
  const close = () => { setDialog(null); setTroubleshooting(false); };
  useEffect(() => {
    service.setNativeEntryGate(async provider => {
      if (!isDesktopApp || (provider !== 'volc' && provider !== 'volc2') || !desktopBridge?.nativeComponent) return true;
      let status: DesktopNativeComponentStatus;
      // Local-only: room entry must not wait for the GitHub release manifest.
      try { status = await desktopBridge.nativeComponent({ operation: 'status', local: true }); }
      catch { return true; }
      setNativeComponentStatus(status);
      if (!status.supported || status.available) return true;
      return await new Promise<boolean>(resolve => {
        entryResolve.current = resolve;
        setEntryStatus(status);
      });
    });
    return () => service.setNativeEntryGate(undefined);
  }, [service]);
  const finishEntry = (proceed:boolean) => {
    const resolve = entryResolve.current;
    entryResolve.current = null;
    setEntryStatus(undefined);
    resolve?.(proceed);
  };
  useEffect(() => {
    service.setVersionEntryGate(async room => {
      if (room.joinable !== false) return true;
      return await new Promise<boolean>(resolve => {
        versionResolve.current = resolve;
        setBlockedRoom(room);
      });
    });
    return () => service.setVersionEntryGate(undefined);
  }, [service]);
  const finishVersionEntry = () => {
    const resolve = versionResolve.current;
    versionResolve.current = null;
    setBlockedRoom(undefined);
    resolve?.(false);
  };
  const startInstall = async (status?:DesktopUpdateStatus) => {
    const bridge = desktopBridge;
    if (!bridge?.installUpdate) return;
    setUpdateDialog({ kind:'installing', status });
    setUpdateProgress(undefined);
    try { await bridge.installUpdate(); }
    catch (error) { setUpdateDialog({ kind:'error', message:errorText(error), retry:'install' }); }
  };
  const checkForUpdate = useCallback(async (manual:boolean, requiredVersion?:string, autoInstall = false) => {
    const bridge = desktopBridge;
    if (!bridge?.checkUpdate) return;
    if (manual) setCheckingUpdate(true);
    try {
      const status = await bridge.checkUpdate({ manual });
      if (status.status === 'available') {
        if (isLegacyDesktopUpdate(status.currentVersion, status.latestVersion)) {
          legacyDesktopVersion.current = status.currentVersion;
          const target = status.latestVersion || fallbackLatestVersion();
          if (manual || !legacyPromptShown.current) {
            legacyPromptShown.current = true;
            setUpdateDialog({ kind:'manual', currentVersion:status.currentVersion, latestVersion:target });
          } else {
            setUpdateDialog(current => current?.kind === 'manual' ? { ...current, latestVersion:target } : current);
          }
          return;
        }
        setUpdateDialog({ kind:'available', status });
        if (autoInstall) void startInstall(status);
      }
      else if (manual && status.status === 'latest') {
        if (isLegacyDesktopUpdate(status.currentVersion, requiredVersion || fallbackLatestVersion())) {
          setUpdateDialog({ kind:'manual', currentVersion:status.currentVersion, latestVersion:requiredVersion || fallbackLatestVersion() });
        } else {
          setUpdateDialog({ kind:'latest', status, required:requiredVersion });
        }
      }
      else if (manual && status.status === 'error') {
        if (isLegacyDesktopUpdate(legacyDesktopVersion.current, requiredVersion || fallbackLatestVersion())) {
          setUpdateDialog({ kind:'manual', currentVersion:legacyDesktopVersion.current, latestVersion:requiredVersion || fallbackLatestVersion() });
        } else {
          setUpdateDialog({ kind:'error', message:status.error || t('updater.checkFailedLater'), retry:'check' });
        }
      }
      else if (manual && status.status === 'disabled') setUpdateDialog({ kind:'error', message:t('updater.disabledEnv'), retry:'check' });
    } catch (error) {
      if (manual) {
        if (isLegacyDesktopUpdate(legacyDesktopVersion.current, requiredVersion || fallbackLatestVersion())) {
          setUpdateDialog({ kind:'manual', currentVersion:legacyDesktopVersion.current, latestVersion:requiredVersion || fallbackLatestVersion() });
        } else {
          setUpdateDialog({ kind:'error', message:errorText(error), retry:'check' });
        }
      }
    } finally {
      if (manual) setCheckingUpdate(false);
    }
  }, []);
  useEffect(() => {
    const bridge = desktopBridge;
    if (!isDesktopApp || !bridge) return;
    let active = true;
    void bridge.getConfig?.().then(cfg => {
      if (!active || !cfg?.version) return;
      legacyDesktopVersion.current = cfg.version;
      if (isLegacyDesktopUpdate(cfg.version) && !legacyPromptShown.current) {
        legacyPromptShown.current = true;
        setUpdateDialog({ kind:'manual', currentVersion:cfg.version, latestVersion:fallbackLatestVersion() });
      }
    }).catch(() => {});
    const offProgress = bridge.onUpdateProgress?.(value => {
      setUpdateProgress(value);
      setUpdateDialog(current => current && (current.kind === 'available' || current.kind === 'error') ? { kind:'installing', status:current.kind === 'available' ? current.status : undefined } : current);
    });
    const offError = bridge.onUpdateError?.(info => setUpdateDialog({ kind:'error', message:info.message || t('updater.downloadFailedLater'), retry:'install' }));
    const offRequested = bridge.onUpdateRequested?.(() => { void checkForUpdate(true); });
    void checkForUpdate(false);
    return () => { active = false; offProgress?.(); offError?.(); offRequested?.(); };
  }, [checkForUpdate]);
  const installUpdate = async () => {
    const bridge = desktopBridge;
    if (!bridge?.installUpdate) return;
    await startInstall(updateDialog?.kind === 'available' ? updateDialog.status : undefined);
  };
  const handleUpdateAction = () => {
    if (updateDialog?.kind === 'error' && updateDialog.retry === 'check') { setUpdateDialog(undefined); void checkForUpdate(true); return; }
    void installUpdate();
  };
  const updateFromGate = () => {
    const required = blockedRoom?.minVersion || undefined;
    finishVersionEntry();
    setUpdateDialog(undefined);
    void checkForUpdate(true, required, true);
  };
  useEffect(() => { document.body.dataset.view = state.view; },[state.view]);
  return <div className={`lr-app sw-app${state.view === 'room' ? ' is-room' : ''}`}><Header state={state} service={service} help={() => setDialog('help')}/>
    {statusPage ? <ServiceStatusPage providers={state.providers} ready={state.ready} room={state.view === 'room' ? state.room : undefined}/> : state.view === 'welcome' ? <Welcome state={state} service={service}/> : state.view === 'lobby' ? <Lobby state={state} service={service} create={() => setDialog('create')} join={() => setDialog('join')} remove={setRemoving}/> : <RoomPage state={state} service={service} settings={() => setDialog('settings')} edit={() => setDialog('edit')} members={() => setDialog('members')} connection={() => setDialog('connection')} capture={() => setDialog('capture')}/>}
    {state.notice && <div className={`lr-notice sw-notice ${state.notice.error ? 'is-bad' : 'is-good'}`} role={state.notice.error ? 'alert' : 'status'}><span className="lr-pill"><Glyph name={state.notice.error ? 'alert' : 'check'}/>{state.notice.message}</span><button className="lr-btn is-dense is-quiet" onClick={service.dismissNotice} aria-label={t('common.dismissNotice')}><Glyph name="x"/></button></div>}
    {state.budgetAlert && <Modal title={t('status.insufficientQuota')} close={service.dismissBudgetAlert}><p>{state.budgetAlert}</p><footer className="sw-dialog-footer"><Action icon="check" primary onClick={service.dismissBudgetAlert}>{t('common.ok')}</Action></footer></Modal>}
    {entryStatus && <NativeEntryPrompt onDone={finishEntry}/>}
    {blockedRoom && <VersionEntryPrompt room={blockedRoom} onDone={finishVersionEntry} onUpdate={updateFromGate}/>}
    {checkingUpdate && <Modal title={t('updater.checkUpdates')} close={() => setCheckingUpdate(false)}><p>{t('updater.checkingUpdates')}</p></Modal>}
    {updateDialog && <UpdatePrompt dialog={updateDialog} progress={updateProgress} onDismiss={() => setUpdateDialog(undefined)} onInstall={handleUpdateAction}/>}
    {(dialog === 'create' || dialog === 'edit') && <RoomEditor key={dialog} room={dialog === 'edit' ? state.room : undefined} state={state} service={service} busy={state.busy} close={close}/>}
    {dialog === 'join' && <Modal title={t('lobby.inviteModalTitle')} close={close}><form className="sw-form" onSubmit={async event => { event.preventDefault(); const form = new FormData(event.currentTarget); if (await service.joinInvite(String(form.get('invite')))) close(); }}><label>{t('room.inviteUrlLabel')}<span className="lr-input"><Glyph name="link"/><input name="invite" type="url" placeholder={t('lobby.inviteModalSubtitle')} required autoFocus/></span></label><Action icon="arrowRight" primary type="submit" disabled={state.busy}>{t('lobby.joinRoomBtn')}</Action></form></Modal>}
    {dialog === 'settings' && <Settings state={state} service={service} close={close}/>}
    {dialog === 'capture' && <DesktopCapturePicker preferences={state.preferences} max1080={state.room?.provider === 'zego'} onClose={close} onConfirm={(selection:CaptureSelection, preferences:Preferences) => { service.savePreferences(preferences); void service.share(selection); close(); }}/>}
    {dialog === 'connection' && <ConnectionDetails state={state} service={service} close={close}/>}
    {dialog === 'help' && <Modal title={t('help.title')} close={close}><div className="sw-help"><div className="sw-help-brand"><BrandMark size={60}/><div className="sw-help-brand-line"><strong>Piik-RTC</strong><a className="sw-help-github" href="https://github.com/Nth2Miss/Piik-RTC" target="_blank" rel="noreferrer" aria-label={t('help.viewSourceAria')}><GitHubMark/></a></div></div><p>{t('help.intro1')}</p><p>{t('help.intro2')}</p>{isDesktopApp && <p><strong>{t('help.desktopSharingLabel')}</strong>{t('help.desktopSharingBody')}</p>}<p>{t('help.emptyRoomAutoClose')}</p><div className="sw-help-tools"><a className="lr-btn" href="#status" onClick={close}><Glyph name="gauge"/><span className="lr-cap">{t('header.serviceStatus')}</span></a><Action icon="help" onClick={() => setTroubleshooting(value => !value)}>{t('help.troubleshoot')}</Action><Action icon="network" onClick={() => service.exportDiagnostics()}>{t('help.diagnostics')}</Action></div>{troubleshooting && <div className="sw-troubleshoot">{isDesktopApp ? <><p><strong>{t('help.cannotShareLabel')}</strong>{t('help.cannotShareDesktop')}</p><p><strong>{t('help.noAudioLabel')}</strong>{t('help.noAudioDesktop')}</p></> : <><p><strong>{t('help.cannotShareLabel')}</strong>{t('help.cannotShareBrowser')}</p><p><strong>{t('help.noAudioLabel')}</strong>{t('help.noAudioBrowser')}</p></>}<p><strong>{t('help.stutterLabel')}</strong>{t('help.stutterBody')}</p><p><strong>{t('help.connFailedLabel')}</strong>{t('help.connFailedBody')}</p><p><strong>{t('help.diagLabel')}</strong>{t('help.diagBody')}</p></div>}<p className="sw-help-version">Piik-RTC v{appVersion}</p><a href="https://github.com/TNTcraftHIM/Piik" target="_blank" rel="noreferrer">{t('help.footerCredit')}</a></div></Modal>}
    {dialog === 'members' && <Modal title={t('room.membersCountBullet', { count: state.members.length })} close={close}><div className="sw-members" role="list">{state.members.map(person => <button key={person.uid} className={`lr-viewer-overview-row${state.selected === person.uid ? ' is-selected' : ''}`} onClick={() => { void service.select(person.uid); close(); }} aria-label={t('room.watchMemberAria', { name: person.name })}><NameTag name={`${person.name}${person.uid === state.uid ? t('common.youSuffix') : ''}`} identity={String(person.uid)}/><span>{person.sharing ? t('common.sharing') : t('common.online')}{person.isOwner ? t('room.memberStatusHost') : ''}</span></button>)}</div></Modal>}
    {removing && <Modal title={t('room.closeConfirmTitle')} close={() => setRemoving(undefined)}><p>{t('room.closeConfirmBody', { name: removing.name })}</p><footer className="sw-dialog-footer"><Action icon="x" onClick={() => setRemoving(undefined)}>{t('common.cancel')}</Action><Action icon="stop" danger disabled={state.busy} onClick={async () => { if (await service.removeRoom(removing)) setRemoving(undefined); }}>{t('room.closeConfirmBtn')}</Action></footer></Modal>}
  </div>;
}
export function mountApp(service:RoomService) { createRoot(document.getElementById('app')!).render(<App service={service}/>); }
