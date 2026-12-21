import { useCopy } from './vendor/piik/src/client/ui/copy';
import { setUiLang, tForLang, type I18nKey, type TranslateParams } from './i18n';

export function useTr() {
  const copy = useCopy();
  setUiLang(copy.lang);
  const lang = copy.lang === 'en' ? 'en' : 'zh';
  return {
    lang: copy.lang,
    vis: copy.vis,
    isEn: lang === 'en',
    tv: copy.t,
    t: (key: I18nKey, params?: TranslateParams) => tForLang(lang, key, params),
  };
}
