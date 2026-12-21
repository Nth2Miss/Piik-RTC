import { t } from './i18n';

// Keep this in sync with server/rooms/username.js.
const weakNames = new Set([
  'admin', 'root', 'test', 'guest', 'user', 'password',
  'qwerty', 'asdf', 'zxcv', 'qazwsx', 'abc', 'abcd', 'abcde',
]);

export function usernameError(value: string): string | null {
  const name = value.trim();
  if (!name) return t('username.empty');
  if (name.length < 2 || name.length > 24) return t('username.lengthRange');
  if (/^\d+$/.test(name)) return t('username.allDigits');
  if (/^([a-z0-9])\1+$/i.test(name)) return t('username.repeated');
  const lower = name.toLocaleLowerCase();
  if (weakNames.has(lower)) return t('username.tooCommon');
  if (/^[a-z]+$/i.test(name)) {
    const codes = [...lower].map(character => character.codePointAt(0)!);
    const step = codes[1] - codes[0];
    if (codes.length >= 3 && (step === 1 || step === -1)
      && codes.every((code, index) => index === 0 || code - codes[index - 1] === step)) {
      return t('username.sequential');
    }
  }
  return null;
}
