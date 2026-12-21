import { en, zh, type I18nKey } from './locales.generated.ts';
import type { RtcProvider } from './types.ts';

export type { I18nKey } from './locales.generated.ts';
export type TranslateParams = Record<string, string | number | boolean | null | undefined>;

let uiLang: 'zh' | 'en' = 'zh';

export function setUiLang(lang: string | null | undefined): void {
  uiLang = lang === 'en' ? 'en' : 'zh';
}

export function isEn(): boolean {
  if (typeof window === 'undefined') return false;
  return uiLang === 'en';
}

export function formatMessage(template: string, params?: TranslateParams): string {
  if (!params) return template;
  return template.replace(/\{([a-zA-Z0-9_]+)\}/g, (match, name: string) => {
    const val = params[name];
    return val === undefined || val === null ? match : String(val);
  });
}

export function tForLang(lang: 'zh' | 'en', key: I18nKey, params?: TranslateParams): string {
  const catalog = lang === 'en' ? en : zh;
  return formatMessage(catalog[key], params);
}

export function t(key: I18nKey, params?: TranslateParams): string {
  return tForLang(isEn() ? 'en' : 'zh', key, params);
}

export function providerLabel(provider: RtcProvider): string {
  const keys: Record<RtcProvider, I18nKey> = {
    volc: 'provider.volc',
    volc2: 'provider.volc2',
    agora: 'provider.agora',
    zego: 'provider.zego',
  };
  return t(keys[provider]);
}

export function formatLocaleTime(value: string | number): string {
  return new Date(value).toLocaleString(isEn() ? 'en-US' : 'zh-CN');
}

export function formatLocaleNumber(value: number): string {
  return value.toLocaleString(isEn() ? 'en-US' : 'zh-CN', { maximumFractionDigits: 2 });
}
