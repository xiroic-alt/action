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

export function loadProviders(): Provider[] {
  return kvGetJson<Provider[]>(KEY_PROVIDERS, []);
}
export function saveProviders(list: Provider[]): void {
  kvSetJson(KEY_PROVIDERS, list);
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
