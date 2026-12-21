import type { IAgoraRTC } from 'agora-rtc-sdk-ng';
import { t } from './i18n.ts';

let sdk: IAgoraRTC | undefined;
let pending: Promise<IAgoraRTC> | undefined;
export function loadAgoraSdk(): Promise<IAgoraRTC> {
  if (sdk) return Promise.resolve(sdk);
  return pending ??= import('agora-rtc-sdk-ng').then(module => {
    sdk = module.default; sdk.setLogLevel(3); return sdk;
  }).catch(error => { pending = undefined; throw error; });
}
export function getAgoraSdk(): IAgoraRTC {
  if (!sdk) throw new Error(t('rtc.sdkNotInitializedRejoin'));
  return sdk;
}
