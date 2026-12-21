import { useEffect, useMemo, useRef, useState } from 'react';
import { Glyph } from '../vendor/piik/src/client/ui/icons.tsx';
import { useTr } from '../use-tr.ts';
import type { Preferences } from '../preferences.ts';
import {
  desktopBridge,
  type CaptureSelection,
  type DesktopApp,
  type DesktopSource,
  type DesktopSourceList,
} from './bridge.ts';

interface Props {
  preferences: Preferences;
  max1080?: boolean;
  onClose: () => void;
  onConfirm: (selection: CaptureSelection, preferences: Preferences) => void;
}

type Tab = 'window' | 'screen';

interface ResolvedSource {
  pid: number | null;
  appName: string | null;
  voice: boolean;
}

const RESOLUTIONS: { value: Preferences['resolution']; label: string; enLabel?: string }[] = [
  { value: '720', label: '720p' },
  { value: '1080', label: '1080p' },
  { value: '1440', label: '1440p' },
  { value: 'native', label: '原画', enLabel: 'Native' },
];
const FRAME_RATES: Preferences['fps'][] = [15, 24, 30, 60];

function uniqueApps(apps: DesktopApp[]): DesktopApp[] {
  const byApp = new Map<string, DesktopApp>();
  for (const app of apps) {
    const key = (app.exe || app.name).toLowerCase();
    const existing = byApp.get(key);
    if (!existing
      || app.windows > existing.windows
      || (app.windows === existing.windows && app.pid < existing.pid)) {
      byApp.set(key, app);
    }
  }
  return [...byApp.values()].sort((left, right) => {
    if (left.voice !== right.voice) return left.voice ? -1 : 1;
    return left.name.localeCompare(right.name);
  });
}

export function DesktopCapturePicker({ preferences, max1080 = false, onClose, onConfirm }: Props) {
  const { isEn, t } = useTr();
  const dialogRef = useRef<HTMLDialogElement>(null);
  const confirmed = useRef(false);
  const refreshing = useRef(false);
  const resolutions = useMemo(() => RESOLUTIONS.filter(option => !max1080 || (option.value !== '1440' && option.value !== 'native')), [max1080]);
  const [tab, setTab] = useState<Tab>('window');
  const [data, setData] = useState<DesktopSourceList | null>(null);
  const [loading, setLoading] = useState(true);
  const [error, setError] = useState('');
  const [selected, setSelected] = useState<Partial<Record<Tab, string>>>({});
  const [resolved, setResolved] = useState<Record<string, ResolvedSource>>({});
  const [resolving, setResolving] = useState<Record<string, boolean>>({});
  const [resolution, setResolution] = useState<Preferences['resolution']>(() => max1080 && (preferences.resolution === '1440' || preferences.resolution === 'native') ? '1080' : preferences.resolution);
  const [fps, setFps] = useState<Preferences['fps']>(preferences.fps);
  const [audio, setAudio] = useState(preferences.audio);
  const [filterVoice, setFilterVoice] = useState(preferences.filterVoice);
  const [filterPid, setFilterPid] = useState<number | null>(null);

  useEffect(() => {
    const dialog = dialogRef.current;
    if (dialog && !dialog.open) dialog.showModal();
    void desktopBridge?.clearSource();
    return () => {
      if (dialog?.open) dialog.close();
      if (!confirmed.current) void desktopBridge?.clearSource();
    };
  }, []);

  const apps = useMemo(() => uniqueApps(data?.apps ?? []), [data]);
  const voiceApps = useMemo(() => apps.filter(app => app.voice), [apps]);
  const otherApps = useMemo(() => apps.filter(app => !app.voice && app.windows > 0), [apps]);

  async function refresh(initial = true) {
    if (refreshing.current) return;
    const bridge = desktopBridge;
    if (!bridge) {
      setError(t('capture.pickerUnavailable'));
      setLoading(false);
      return;
    }
    refreshing.current = true;
    if (initial) { setLoading(true); setError(''); }
    try {
      const next = await bridge.listSources();
      setData(next);
      setSelected(previous => {
        // Background refreshes keep the id so a minimized window becomes
        // selected again once it is restored; explicit refreshes drop stale ids.
        const keep = (id?: string) => id && (initial || next.sources.some(source => source.id === id)) ? id : initial ? undefined : id;
        return { window: keep(previous.window), screen: keep(previous.screen) };
      });
      if (initial && !next.sources.some(source => source.kind === 'window') && next.sources.some(source => source.kind === 'screen')) {
        setTab('screen');
      }
    } catch (cause) {
      if (initial) setError(cause instanceof Error ? cause.message : String(cause));
    } finally {
      refreshing.current = false;
      if (initial) setLoading(false);
    }
  }

  useEffect(() => {
    void refresh(true);
  }, []);

  // Window thumbnails and availability change while the dialog is open:
  // refresh in the background so minimizing/restoring does not need a click.
  useEffect(() => {
    const timer = setInterval(() => { void refresh(false); }, 2000);
    return () => clearInterval(timer);
  }, []);

  useEffect(() => {
    if (filterPid !== null && apps.some(app => app.pid === filterPid)) return;
    setFilterPid(voiceApps[0]?.pid ?? null);
  }, [apps, voiceApps, filterPid]);

  const capabilities = data?.capabilities;
  const canProcessAudio = capabilities?.available === true && capabilities.processLoopback === true;
  const sources = (data?.sources ?? []).filter(source => source.kind === tab);
  const currentId = selected[tab];
  const currentSource = sources.find(source => source.id === currentId);
  const currentResolved = currentId ? resolved[currentId] : undefined;
  const currentPid = currentResolved?.pid ?? currentSource?.pid ?? null;
  const currentResolving = currentId ? resolving[currentId] === true : false;
  const appAudioReady = canProcessAudio && currentPid !== null;
  const filterReady = canProcessAudio && (voiceApps.length > 0 || otherApps.length > 0);
  const filterEnabled = filterVoice && filterReady;
  const filterApp = apps.find(app => app.pid === filterPid) ?? null;

  async function pick(source: DesktopSource) {
    setSelected(previous => ({ ...previous, [source.kind]: source.id }));
    if (resolved[source.id] || resolving[source.id]) return;
    const bridge = desktopBridge;
    if (!bridge) return;
    setResolving(previous => ({ ...previous, [source.id]: true }));
    try {
      const result = await bridge.selectSource(source.id);
      if (result.ok) {
        setResolved(previous => ({
          ...previous,
          [source.id]: {
            pid: result.pid ?? source.pid ?? null,
            appName: result.appName ?? source.appName ?? null,
            voice: result.voice ?? source.voice,
          },
        }));
      }
    } catch {
      /* fall back to the process id from the source list */
    } finally {
      setResolving(previous => {
        const next = { ...previous };
        delete next[source.id];
        return next;
      });
    }
  }

  function confirm() {
    if (!currentSource) return;
    const pid = currentResolved?.pid ?? currentSource.pid ?? null;
    let mode: CaptureSelection['audio'] = 'none';
    let filter: number | null = null;
    if (audio) {
      if (currentSource.kind === 'screen') {
        mode = 'system';
        filter = filterEnabled ? filterPid : null;
      } else if (appAudioReady) {
        mode = 'app';
      }
    }
    confirmed.current = true;
    onConfirm({
      sourceId: currentSource.id,
      kind: currentSource.kind,
      name: currentSource.name,
      pid,
      audio: mode,
      filterPid: filter,
      filterName: filterApp?.title || filterApp?.name || null,
    }, {
      ...preferences,
      resolution,
      fps,
      audio,
      filterVoice: filterVoice,
    });
  }

  const screenIndex = currentSource?.kind === 'screen'
    ? (data?.sources.filter(source => source.kind === 'screen').findIndex(source => source.id === currentSource.id) ?? -1)
    : -1;
  const currentTitle = currentSource
    ? currentSource.kind === 'screen' ? t('capture.displayN', { index: screenIndex >= 0 ? screenIndex + 1 : 1 }) : currentSource.name
    : '';

  return <dialog
    ref={dialogRef}
    className="sw-dialog sw-capture-dialog"
    aria-label={t('capture.title')}
    onCancel={event => { event.preventDefault(); onClose(); }}
    onClick={event => {
      if (event.target !== event.currentTarget) return;
      const box = event.currentTarget.getBoundingClientRect();
      if (event.clientX < box.left || event.clientX > box.right || event.clientY < box.top || event.clientY > box.bottom) onClose();
    }}
  >
    <header className="dsc-head">
      <div className="dsc-title"><h2>{t('capture.title')}</h2><small>{t('capture.subtitle')}</small></div>
      <button type="button" className="lr-btn is-compact is-quiet" onClick={onClose} aria-label={t('common.close')}><Glyph name="x"/></button>
    </header>

    <div className="dsc-body">
      <main className="dsc-main">
        <div className="dsc-toolbar">
          <div className="dsc-tabs" role="tablist" aria-label={t('capture.sourceLabel')}>
            <button type="button" role="tab" aria-selected={tab === 'window'} className={`dsc-tab${tab === 'window' ? ' is-active' : ''}`} onClick={() => setTab('window')}>{t('capture.tabApps')}<span>{data?.sources.filter(source => source.kind === 'window').length ?? 0}</span></button>
            <button type="button" role="tab" aria-selected={tab === 'screen'} className={`dsc-tab${tab === 'screen' ? ' is-active' : ''}`} onClick={() => setTab('screen')}>{t('capture.tabDisplays')}<span>{data?.sources.filter(source => source.kind === 'screen').length ?? 0}</span></button>
          </div>
          <button type="button" className="lr-btn is-dense is-quiet" onClick={() => void refresh()} disabled={loading}><Glyph name="refresh" size={14}/><span className="lr-cap">{t('common.refresh')}</span></button>
        </div>

        {loading ? <div className="dsc-loading"><Glyph name="loader" size={22}/><span>{t('capture.loading')}</span></div>
          : error ? <div className="dsc-loading dsc-error"><Glyph name="alert" size={22}/><span>{error}</span><button type="button" className="lr-btn is-dense" onClick={() => void refresh()}>{t('common.retry')}</button></div>
            : !sources.length ? <div className="dsc-empty"><Glyph name={tab === 'window' ? 'window' : 'display'} size={30}/><h3>{tab === 'window' ? t('capture.noApps') : t('capture.noDisplays')}</h3><p>{tab === 'window' ? t('capture.minimizedHint') : t('capture.checkDisplays')}</p></div>
              : <div className="dsc-grid" role="listbox" aria-label={tab === 'window' ? t('capture.listApps') : t('capture.listDisplays')}>
                {sources.map((source, index) => {
                  const selectedNow = source.id === currentId;
                  const title = source.kind === 'screen' ? t('capture.displayN', { index: index + 1 }) : source.name;
                  return <button
                    type="button"
                    role="option"
                    aria-selected={selectedNow}
                    key={source.id}
                    className={`dsc-card${selectedNow ? ' is-selected' : ''}`}
                    onClick={() => void pick(source)}
                  >
                    <span className="dsc-thumb">
                      {source.thumbnail
                        ? <img src={source.thumbnail} alt="" draggable={false}/>
                        : <span className="dsc-thumb-empty"><Glyph name={source.kind === 'screen' ? 'display' : 'window'} size={28}/></span>}
                    </span>
                    <span className="dsc-name">{source.icon && <img className="dsc-app-icon" src={source.icon} alt=""/>}<span title={title}>{title}</span>{source.minimized && <small className="dsc-minimized">{t('capture.minimizedBadge')}</small>}</span>
                  </button>;
                })}
              </div>}
      </main>

      <aside className="dsc-side">
        <section className="dsc-section">
          <strong className="dsc-label">{t('conn.resolution')}</strong>
          <div className="dsc-chips">{resolutions.map(option => <button type="button" key={option.value} className={`dsc-chip${resolution === option.value ? ' is-selected' : ''}`} aria-pressed={resolution === option.value} onClick={() => setResolution(option.value)}>{isEn && option.enLabel ? option.enLabel : option.label}</button>)}</div>
          {max1080 && <p className="dsc-note">{t('capture.zego1080Limit')}</p>}
        </section>

        <section className="dsc-section">
          <strong className="dsc-label">{t('capture.fpsLabel')}</strong>
          <div className="dsc-chips">{FRAME_RATES.map(value => <button type="button" key={value} className={`dsc-chip${fps === value ? ' is-selected' : ''}`} aria-pressed={fps === value} onClick={() => setFps(value)}>{value} fps</button>)}</div>
        </section>

        <section className="dsc-section">
          <strong className="dsc-label">{t('capture.audioSection')}</strong>
          {tab === 'window' ? <>
            <label className="dsc-check"><input type="checkbox" checked={audio && appAudioReady} disabled={!appAudioReady} onChange={event => setAudio(event.target.checked)}/><span>{t('capture.shareAppAudio')}</span></label>
            <p className="dsc-note">{!capabilities?.available ? t('capture.audioUnavailableVideoOnly') : !capabilities.processLoopback ? t('capture.appAudioReqWin10') : currentSource && !appAudioReady ? t('capture.unknownProcessVideoOnly') : t('capture.appAudioTip')}</p>
          </> : <>
            <label className="dsc-check"><input type="checkbox" checked={audio} onChange={event => setAudio(event.target.checked)}/><span>{t('capture.shareSystemAudio')}</span></label>
            {audio && <div className="dsc-filter">
              <label className="dsc-check"><input type="checkbox" checked={filterEnabled} disabled={!filterReady} onChange={event => setFilterVoice(event.target.checked)}/><span>{t('capture.filterVoice')}</span></label>
              {filterEnabled && <select className="dsc-select" value={filterPid ?? ''} onChange={event => setFilterPid(event.target.value ? Number(event.target.value) : null)} aria-label={t('capture.appToExclude')}>
                {voiceApps.length === 0 && otherApps.length === 0 && <option value="">{t('capture.noExcludableApps')}</option>}
                {voiceApps.length > 0 && <optgroup label={t('capture.voiceApps')}>{voiceApps.map(app => <option key={app.pid} value={app.pid}>{app.title || app.name}{app.pid === filterPid ? '' : ` · ${app.pid}`}</option>)}</optgroup>}
                {otherApps.length > 0 && <optgroup label={t('capture.otherApps')}>{otherApps.map(app => <option key={app.pid} value={app.pid}>{app.title || app.name}{app.pid === filterPid ? '' : ` · ${app.pid}`}</option>)}</optgroup>}
              </select>}
            </div>}
            <p className="dsc-note">{!capabilities?.available ? t('capture.audioUnavailableVideoOnly') : !capabilities.processLoopback ? t('capture.filterVoiceReqWin10') : filterEnabled ? t('capture.filterVoiceTip') : t('capture.systemAudioTip')}</p>
          </>}
          {capabilities?.available === false && <p className="dsc-warn"><Glyph name="alert" size={14}/><span>{capabilities.message || t('capture.audioUnavailable')}</span></p>}
        </section>

        <span className="dsc-spacer"/>
        {currentSource && <p className="dsc-note">{t('capture.selectedPrefix', { title: currentTitle })}{tab === 'window' && currentPid ? ` · PID ${currentPid}` : ''}</p>}
        <button type="button" className="lr-btn is-primary dsc-start" disabled={!currentSource || currentResolving} onClick={confirm}><Glyph name="share"/><span className="lr-cap">{currentResolving ? t('common.preparingShort') : t('room.startShare')}</span></button>
      </aside>
    </div>
  </dialog>;
}
