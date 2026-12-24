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

export interface Msg {
  id: string;
  role: "user" | "assistant";
  text: string;
  imageUri?: string;
  status?: "ok" | "error";
  at: number;
}

export interface ChatSession {
  id: string;
  title: string;
  updatedAt: number;
  messages: Msg[];
}

const KEY_PROVIDERS = "ofpc.providers.v1";
const KEY_ACTIVE = "ofpc.activeProvider.v1";
const KEY_SESSION_IDS = "ofpc.sessionIds.v1";
const KEY_SETTINGS = "ofpc.settings.v1";

const SEED_PATH = "/userdisk/openfalcon/penchat-of-seed.json";

function readSeed(): Provider[] | null {
  try {
    const fs = (globalThis as any).require ? (globalThis as any).require("fs") : null;
    if (!fs) return null;
    const raw = fs.readFileSync(SEED_PATH, "utf8");
    const list = JSON.parse(raw);
    return Array.isArray(list) && list.length ? list : null;
  } catch {
    return null;
  }
}
function writeSeed(list: Provider[]): void {
  try {
    const fs = (globalThis as any).require ? (globalThis as any).require("fs") : null;
    if (fs) fs.writeFileSync(SEED_PATH, JSON.stringify(list));
  } catch {
    // 忽略外部 seed 写入失败
  }
}
export function loadProviders(): Provider[] {
  const local = kvGetJson<Provider[]>(KEY_PROVIDERS, []);
  if (local.length) return local;
  const seed = readSeed();
  if (seed) {
    kvSetJson(KEY_PROVIDERS, seed);
    if (!loadActiveProviderId()) saveActiveProviderId(seed[0].id);
    return seed;
  }
  return [];
}
export function saveProviders(list: Provider[]): void {
  kvSetJson(KEY_PROVIDERS, list);
  writeSeed(list);
}
export function loadActiveProviderId(): string {
  return kvGetJson<string>(KEY_ACTIVE, "");
}
export function saveActiveProviderId(id: string): void {
  kvSetJson(KEY_ACTIVE, id);
}
export function loadSettings(): { autoSendImage: boolean; effort: string } {
  return kvGetJson(KEY_SETTINGS, { autoSendImage: true, effort: "" });
}
export function saveSettings(s: { autoSendImage: boolean; effort: string }): void {
  kvSetJson(KEY_SETTINGS, s);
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
  // 仅保留最近 30 轮对话文本，避免 KV 写入过大
  const trimmed: ChatSession = { ...s, messages: s.messages.slice(-30) };
  kvSetJson("ofpc.session." + s.id, trimmed);
  const ids = kvGetJson<string[]>(KEY_SESSION_IDS, []).filter((x) => x !== s.id);
  ids.unshift(s.id);
  kvSetJson(KEY_SESSION_IDS, ids.slice(0, 60));
}
export function deleteSession(id: string): void {
  kvRemove("ofpc.session." + id);
  kvSetJson(KEY_SESSION_IDS, kvGetJson<string[]>(KEY_SESSION_IDS, []).filter((x) => x !== id));
}
