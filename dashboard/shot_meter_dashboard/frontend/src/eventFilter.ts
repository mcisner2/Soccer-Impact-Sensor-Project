import { useCallback, useEffect, useState } from "react";

/**
 * Display-only filter: hide PASS events below a confidence cutoff (0 to 100, 0 = off).
 * Live tests on 11/29 showed the false PASS events (plants, general movement) all had low confidence.
 * KICK and HARD_IMPACT are never hidden: a near-floor hard impact always has a low confidence.
 * The setting lives in localStorage, so the dashboard and the /live page (same origin) share it.
 * Keep the key, default and rule in sync with backend/live_test.html.
 */
export const MIN_PASS_CONF_KEY = "minPassConfidence";
export const DEFAULT_MIN_PASS_CONF = 40;
const LOCAL_EVENT = "minPassConfidenceChange";

export function readMinPassConfidence(): number {
  const raw = window.localStorage.getItem(MIN_PASS_CONF_KEY);
  const n = raw == null ? NaN : Number(raw);
  return Number.isFinite(n) ? Math.min(100, Math.max(0, Math.round(n))) : DEFAULT_MIN_PASS_CONF;
}

export function isHiddenEvent(e: { name: string; confidence: number }, minPassConf: number): boolean {
  return e.name === "PASS" && e.confidence < minPassConf;
}

export function useMinPassConfidence(): [number, (value: number) => void] {
  const [value, setValue] = useState<number>(readMinPassConfidence);

  useEffect(() => {
    // another tab (e.g. /live) changed it
    const onStorage = (e: StorageEvent) => {
      if (e.key === MIN_PASS_CONF_KEY) setValue(readMinPassConfidence());
    };
    // another component in this tab changed it
    const onLocal = () => setValue(readMinPassConfidence());
    window.addEventListener("storage", onStorage);
    window.addEventListener(LOCAL_EVENT, onLocal);
    return () => {
      window.removeEventListener("storage", onStorage);
      window.removeEventListener(LOCAL_EVENT, onLocal);
    };
  }, []);

  const update = useCallback((next: number) => {
    const clean = Number.isFinite(next) ? Math.min(100, Math.max(0, Math.round(next))) : DEFAULT_MIN_PASS_CONF;
    window.localStorage.setItem(MIN_PASS_CONF_KEY, String(clean));
    setValue(clean);
    window.dispatchEvent(new Event(LOCAL_EVENT));
  }, []);

  return [value, update];
}
