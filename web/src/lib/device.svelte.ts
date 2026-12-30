// Live device state: the JSON snapshot the server pushes on GET /events
// (components/airprint/events.c) whenever something changes.

import {
  canScan,
  scannerOwner,
  parseState,
  pickPrinter,
  printable,
  visible,
  type PrinterState,
  type ScanState,
} from './devicestate';

export type { Job, Paper, PrinterState, ScanState, Supply } from './devicestate';

// the chosen printer by its IPP path, which follows the printer's model (its
// USB slot depends on the order the hub reports the printers); v1 kept the
// slot number and is ignored
const CHOICE = 'printer.v2';

function savedChoice(): string | null {
  try {
    return localStorage.getItem(CHOICE);
  } catch {
    return null;
  }
}

export const device = $state({
  online: false,
  checkedAt: 0,
  unavailable: false,
  loaded: false,
  wifiSetup: false,
  firmwareUpdate: false,
  healthCheck: false,
  dav: null as { enabled: number; auto: number; busy: number; last: number } | null,
  printers: [] as PrinterState[],
  scan: null as ScanState | null,
  chosen: savedChoice(), // the printer picked in the print dialog
});

// the printers worth showing (queues, unsupported devices) and those that print
export const visiblePrinters = () => visible(device.printers);
export const printablePrinters = () => device.printers.filter(printable);
// the print dialog's printer: the chosen one, else the first ready one
export const currentPrinter = () => pickPrinter(device.printers, device.chosen);
// the one with the scanner (scans and prints exclude each other on it)
export const scannerPrinter = () => scannerOwner(device.printers);

// a scanner is attached and belongs to a known printer
export const scanAvailable = () => canScan(device);

export function selectPrinter(path: string) {
  device.chosen = path;
  try {
    localStorage.setItem(CHOICE, path);
  } catch {
    /* private mode */
  }
}

type Listener = (prev: { printers: PrinterState[]; scan: ScanState | null }) => void;
const listeners: Listener[] = [];

// called after every snapshot with the previous one
export function onState(fn: Listener): () => void {
  listeners.push(fn);
  return () => listeners.splice(listeners.indexOf(fn), 1);
}

function apply(js: unknown) {
  if (!js || typeof js !== 'object' || !Array.isArray((js as { printers?: unknown }).printers)) {
    throw new Error('Invalid device state');
  }
  const prev = { printers: device.printers, scan: device.scan };
  const st = parseState(js as Parameters<typeof parseState>[0]);
  device.printers = st.printers;
  device.scan = st.scan;
  const features = js as { webdav?: typeof device.dav; wifiSetup?: boolean; firmwareUpdate?: boolean; healthCheck?: boolean };
  device.dav = features.webdav ?? null;
  device.wifiSetup = features.wifiSetup === true;
  device.firmwareUpdate = features.firmwareUpdate === true;
  device.healthCheck = features.healthCheck === true;
  device.loaded = true;
  device.online = true;
  device.unavailable = false;
  device.checkedAt = Date.now();
  for (const fn of [...listeners]) fn(prev);
}

let es: EventSource | null = null;
let retry: ReturnType<typeof setTimeout> | undefined;
let checking = false;

export function connect() {
  clearTimeout(retry);
  es?.close();
  es = new EventSource('/events');
  es.addEventListener('state', (e) => {
    try {
      apply(JSON.parse((e as MessageEvent).data));
    } catch {
      /* a corrupt event: the next one fixes it */
    }
  });
  es.onerror = () => {
    void refresh();
    // EventSource retries by itself unless the server refused the stream
    if (es?.readyState === EventSource.CLOSED) retry = setTimeout(connect, 3000);
  };
}

// a phone page coming back from the background may have lost the stream
document.addEventListener('visibilitychange', () => {
  if (document.visibilityState !== 'visible') return;
  if (!es || es.readyState === EventSource.CLOSED) connect();
  void refresh();
});

export async function refresh() {
  if (checking) return;
  checking = true;
  const before = device.checkedAt;
  const abort = new AbortController();
  const timeout = setTimeout(() => abort.abort(), 4000);
  try {
    const r = await fetch('/api/state', { cache: 'no-store', signal: abort.signal });
    if (!r.ok) throw new Error('Device status unavailable');
    const snapshot: unknown = await r.json();
    if (device.checkedAt === before) apply(snapshot);
  } catch {
    if (device.checkedAt === before) {
      device.online = false;
      device.unavailable = true;
    }
  } finally {
    clearTimeout(timeout);
    checking = false;
  }
}

export function inkSummary(p: PrinterState | null): string {
  if (!p || !p.supplies.length) return '';
  return p.supplies.map((s) => `${s.name} ${s.level >= 0 ? s.level + '%' : '?'}`).join(' · ');
}
