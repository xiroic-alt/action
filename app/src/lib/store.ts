import { kvGetJson, kvSetJson, kvRemove } from "@openfalcon/sdk";

export interface Provider {
  id: string;
  name: string;
  baseUrl: string;
  apiKey: string;
  api: "chat" | "responses";
  models: string[];
  activeModel: string;
}

export interface Preset {
  id: string;
  name: string;
  prompt: string;
}

export interface Msg {
  id: string;
  role: "user" | "assistant";
  text: string;
  reasoning?: string;
  model?: string;
  status?: "ok" | "error";
  at: number;
}

export interface ChatSession {
  id: string;
  title: string;
  updatedAt: number;
  presetId?: string;
  model?: string;
  messages: Msg[];
}

const KEY_PROVIDERS = "ofpc.providers.v1";
const KEY_ACTIVE = "ofpc.activeProvider.v1";
const KEY_SESSION_IDS = "ofpc.sessionIds.v1";
const KEY_SETTINGS = "ofpc.settings.v1";
const KEY_PRESETS = "ofpc.presets.v1";
const KEY_PRESET_ACTIVE = "ofpc.presetActive.v1";
const SEED_PATH = "/userdisk/openfalcon/penchat-of-seed.json";
const PRESET_SEED_PATH = "/userdisk/openfalcon/penchat-of-presets.json";

interface SeedBundle {
  providers: Provider[];
  presets?: Preset[];
}

function readJsonFile(path: string): any | null {
  try {
    const req = (globalThis as any).require;
    if (!req) return null;
    const fs = req("fs");
    if (!fs || !fs.readFileSync) return null;
    return JSON.parse(fs.readFileSync(path, "utf8"));
  } catch {
    return null;
  }
}

function writeJsonFile(path: string, value: unknown): void {
  try {
    const req = (globalThis as any).require;
    if (!req) return;
    const fs = req("fs");
    if (fs && fs.writeFileSync) fs.writeFileSync(path, JSON.stringify(value));
  } catch {
    // 忽略外部文件写入异常
  }
}

function readSeedBundle(): SeedBundle | null {
  const raw = readJsonFile(SEED_PATH);
  if (Array.isArray(raw)) return { providers: raw };
  if (raw && Array.isArray(raw.providers)) return raw as SeedBundle;
  return null;
}

function writeSeedBundle(bundle: SeedBundle): void {
  writeJsonFile(SEED_PATH, bundle);
}

export function loadProviders(): Provider[] {
  const local = kvGetJson<Provider[]>(KEY_PROVIDERS, []);
  if (local.length) return local;
  const seed = readSeedBundle();
  if (seed && seed.providers.length) {
    kvSetJson(KEY_PROVIDERS, seed.providers);
    if (!loadActiveProviderId()) saveActiveProviderId(seed.providers[0].id);
    return seed.providers;
  }
  return [];
}

export function saveProviders(list: Provider[]): void {
  kvSetJson(KEY_PROVIDERS, list);
  const bundle = readSeedBundle() || { providers: list };
  bundle.providers = list;
  writeSeedBundle(bundle);
}

export function loadActiveProviderId(): string {
  return kvGetJson<string>(KEY_ACTIVE, "");
}
export function saveActiveProviderId(id: string): void {
  kvSetJson(KEY_ACTIVE, id);
}

export function loadSettings(): { autoSendImage: boolean; effort: string; webSearch: boolean } {
  return kvGetJson(KEY_SETTINGS, { autoSendImage: true, effort: "", webSearch: false });
}
export function saveSettings(s: { autoSendImage: boolean; effort: string; webSearch?: boolean }): void {
  kvSetJson(KEY_SETTINGS, s);
}

export function defaultPresets(): Preset[] {
  return [{ id: "default", name: "默认预设", prompt: "" }];
}

export function loadPresets(): Preset[] {
  const local = kvGetJson<Preset[]>(KEY_PRESETS, []);
  if (local.length) return local;
  const external = readJsonFile(PRESET_SEED_PATH);
  if (Array.isArray(external) && external.length) {
    kvSetJson(KEY_PRESETS, external);
    return external;
  }
  const bundle = readSeedBundle();
  if (bundle && bundle.presets && bundle.presets.length) {
    kvSetJson(KEY_PRESETS, bundle.presets);
    return bundle.presets;
  }
  return defaultPresets();
}

export function savePresets(list: Preset[]): void {
  kvSetJson(KEY_PRESETS, list.length ? list : defaultPresets());
  writeJsonFile(PRESET_SEED_PATH, list);
  const bundle = readSeedBundle();
  if (bundle) {
    bundle.presets = list;
    writeSeedBundle(bundle);
  }
}

export function loadActivePresetId(): string {
  return kvGetJson<string>(KEY_PRESET_ACTIVE, "default");
}
export function saveActivePresetId(id: string): void {
  kvSetJson(KEY_PRESET_ACTIVE, id);
}

export function loadSessions(): ChatSession[] {
  const ids = kvGetJson<string[]>(KEY_SESSION_IDS, []);
  const out: ChatSession[] = [];
  for (const id of ids) {
    const s = kvGetJson<ChatSession | null>("ofpc.session." + id, null);
    if (s) out.push(s);
  }
  return out;
}

export function saveSession(s: ChatSession): void {
  // 完整保留消息与思考内容，不做截断；仅限制单条会话体积防止超大 KV
  let json = JSON.stringify(s);
  if (json.length > 900000) {
    const half = Math.max(2, Math.floor(s.messages.length / 2));
    const compact: ChatSession = { ...s, messages: s.messages.slice(half) };
    json = JSON.stringify(compact);
    kvSetJson("ofpc.session." + s.id, JSON.parse(json));
  } else {
    kvSetJson("ofpc.session." + s.id, s);
  }
  const ids = kvGetJson<string[]>(KEY_SESSION_IDS, []).filter((x) => x !== s.id);
  ids.unshift(s.id);
  kvSetJson(KEY_SESSION_IDS, ids.slice(0, 80));
}

export function deleteSession(id: string): void {
  kvRemove("ofpc.session." + id);
  kvSetJson(KEY_SESSION_IDS, kvGetJson<string[]>(KEY_SESSION_IDS, []).filter((x) => x !== id));
}
