import type { CapturePipelineStats } from '../capture.ts';
import { t } from '../i18n.ts';

export class CaptureProgress {
  private stopped = false;
  private listeners = new Set<() => void>();
  readonly stats: CapturePipelineStats;
  constructor(stats: CapturePipelineStats) { this.stats = stats; }
  received() {
    this.stats.received++; this.stats.lastInputAt = Date.now(); this.stats.firstInputAt ??= this.stats.lastInputAt;
    this.listeners.forEach(listener => listener());
  }
  written() {
    if (this.stopped) return;
    this.stats.written++; this.stats.lastOutputAt = Date.now(); this.stats.firstOutputAt ??= this.stats.lastOutputAt;
    this.listeners.forEach(listener => listener());
  }
  failed(error: unknown) { this.stats.errors++; this.stats.lastError = String(error instanceof Error ? error.message : error).slice(0, 200); }
  stop() { this.stopped = true; this.listeners.forEach(listener => listener()); }
  wait(stage: 'received' | 'written', timeout = 5000): Promise<void> {
    return new Promise((resolve, reject) => {
      const finish = (error?: Error) => { clearTimeout(timer); this.listeners.delete(check); if (error) reject(error); else resolve(); };
      const check = () => {
        if (this.stopped) finish(new Error(t('capture.stoppedReselect')));
        else if (this.stats[stage] > 0) finish();
      };
      const timer = setTimeout(() => finish(new Error(stage === 'received'
        ? t('capture.nativeNoFrame')
        : t('capture.noOutputReselect'))), timeout);
      this.listeners.add(check); check();
    });
  }
}
