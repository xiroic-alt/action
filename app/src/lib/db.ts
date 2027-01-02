import { getNativeModule } from "@openfalcon/sdk";
import type { ChatSession, Msg, Provider, Preset, ModelConfig, Settings } from "./types";
import { defaultSettings } from "./types";

// 自带安全包装：直接使用原生 sqlite3 模块的 prepare/bind/step/row，
// 规避 OpenFalcon SDK sqlite.ts 中调用不存在的 nativeStmt.get() 的缺陷。
interface NativeStmt {
  bind(p: any): void; step(): boolean; row(): any;
  run?(p: any): any; finalize(): void; reset(): void;
}
interface SafeDb {
  exec(sql: string): void;
  run(sql: string, params?: any[]): { changes: number };
  get(sql: string, params?: any[]): any;
  all(sql: string, params?: any[]): any[];
  transaction<T>(fn: () => T): T;
  close(): void;
}

function wrapDb(nativeDb: any): SafeDb {
  let depth = 0;
  const api: SafeDb = {
    exec(sql: string) { nativeDb.exec(sql); },
    run(sql: string, params: any[] = []) {
      const st: NativeStmt = nativeDb.prepare(sql);
      try {
        st.bind(params);
        st.step();
        return { changes: 1 };
      } finally { st.finalize(); }
    },
    get(sql: string, params: any[] = []) {
      const st: NativeStmt = nativeDb.prepare(sql);
      try {
        st.bind(params);
        return st.step() ? st.row() : null;
      } finally { st.finalize(); }
    },
    all(sql: string, params: any[] = []) {
      const st: NativeStmt = nativeDb.prepare(sql);
      const out: any[] = [];
      try {
        st.bind(params);
        while (st.step()) { const r = st.row(); if (r) out.push(r); }
        return out;
      } finally { st.finalize(); }
    },
    transaction<T>(fn: () => T): T {
      const sp = depth > 0 ? `sp_${depth}` : "";
      depth++;
      try {
        api.exec(sp ? `SAVEPOINT ${sp}` : "BEGIN IMMEDIATE");
        const res = fn();
        api.exec(sp ? `RELEASE SAVEPOINT ${sp}` : "COMMIT");
        return res;
      } catch (e) {
        try { api.exec(sp ? `ROLLBACK TO SAVEPOINT ${sp}` : "ROLLBACK"); } catch {}
        throw e;
      } finally { depth--; }
    },
    close() { try { nativeDb.close?.(); } catch {} },
  };
  return api;
}

let db: SafeDb | null = null;
export function getDb(): SafeDb {
  if (db) return db;
  const mod: any = getNativeModule("sqlite3");
  const nativeDb = mod.open("data://penchat-of.db", 6);
  db = wrapDb(nativeDb);
  db.exec(`
    CREATE TABLE IF NOT EXISTS sessions (
      id TEXT PRIMARY KEY, title TEXT NOT NULL, status TEXT NOT NULL DEFAULT 'active',
      created_at INTEGER NOT NULL, updated_at INTEGER NOT NULL, last_message_at INTEGER NOT NULL,
      default_provider_id TEXT NOT NULL DEFAULT '', default_model_id TEXT NOT NULL DEFAULT '',
      message_count INTEGER NOT NULL DEFAULT 0, preview_text TEXT NOT NULL DEFAULT '',
      metadata_json TEXT NOT NULL DEFAULT '{}', pinned_at INTEGER NOT NULL DEFAULT 0
    );
    CREATE TABLE IF NOT EXISTS messages (
      id TEXT PRIMARY KEY, session_id TEXT NOT NULL, seq INTEGER NOT NULL, role TEXT NOT NULL,
      status TEXT NOT NULL DEFAULT 'ok', created_at INTEGER NOT NULL, provider_id TEXT NOT NULL DEFAULT '',
      model_id TEXT NOT NULL DEFAULT '', output_text TEXT NOT NULL DEFAULT '', reasoning_text TEXT NOT NULL DEFAULT '',
      metadata_json TEXT NOT NULL DEFAULT '{}', parent_id TEXT NOT NULL DEFAULT '', active_branch INTEGER NOT NULL DEFAULT 1
    );
    CREATE INDEX IF NOT EXISTS idx_msg_sess ON messages(session_id, seq);
    CREATE TABLE IF NOT EXISTS providers (
      id TEXT PRIMARY KEY, name TEXT NOT NULL, api TEXT NOT NULL, base_url TEXT NOT NULL,
      api_key TEXT NOT NULL DEFAULT '', enabled INTEGER NOT NULL DEFAULT 1, is_default INTEGER NOT NULL DEFAULT 0,
      metadata_json TEXT NOT NULL DEFAULT '{}'
    );
    CREATE TABLE IF NOT EXISTS models (
      id TEXT PRIMARY KEY, provider_id TEXT NOT NULL, name TEXT NOT NULL, display_name TEXT NOT NULL,
      context_budget INTEGER NOT NULL DEFAULT 16384, max_input_tokens INTEGER, vision INTEGER NOT NULL DEFAULT 0,
      reasoning INTEGER NOT NULL DEFAULT 0, efforts_json TEXT NOT NULL DEFAULT '["low","medium","high"]',
      summary INTEGER NOT NULL DEFAULT 0, disable_reasoning INTEGER NOT NULL DEFAULT 1,
      tool_support TEXT NOT NULL DEFAULT 'auto', max_output_tokens INTEGER,
      enabled INTEGER NOT NULL DEFAULT 1, is_default INTEGER NOT NULL DEFAULT 0, metadata_json TEXT NOT NULL DEFAULT '{}'
    );
    CREATE TABLE IF NOT EXISTS presets (
      id TEXT PRIMARY KEY, name TEXT NOT NULL, prompt_mode TEXT NOT NULL DEFAULT 'inherit',
      prompt TEXT NOT NULL DEFAULT '', model_id TEXT NOT NULL DEFAULT '', model_when TEXT NOT NULL DEFAULT 'empty',
      effort TEXT NOT NULL DEFAULT '', effort_when TEXT NOT NULL DEFAULT 'empty', compression_model_id TEXT NOT NULL DEFAULT ''
    );
    CREATE TABLE IF NOT EXISTS settings (key TEXT PRIMARY KEY, value_json TEXT NOT NULL);
    CREATE TABLE IF NOT EXISTS memories (id TEXT PRIMARY KEY, content TEXT NOT NULL, created_at INTEGER NOT NULL);
    CREATE TABLE IF NOT EXISTS retry_groups (
      id TEXT PRIMARY KEY, session_id TEXT NOT NULL, message_id TEXT NOT NULL,
      candidates_json TEXT NOT NULL DEFAULT '[]', selected INTEGER NOT NULL DEFAULT 0, created_at INTEGER NOT NULL
    );
  `);
  try { seedDefaults(db); } catch (e) { console.log("seed warn", e); }
  return db;
}

function seedDefaults(d: SafeDb) {
  // 默认设置
  const row = d.get("SELECT value_json FROM settings WHERE key='app'") as any;
  if (!row) {
    d.run("INSERT OR IGNORE INTO settings(key,value_json) VALUES('app',?)", [JSON.stringify(defaultSettings())]);
  }
  // 默认预设
  const pCount = (d.get("SELECT COUNT(*) as c FROM presets") as any)?.c || 0;
  if (!pCount) {
    const def = [
      { id: "default", name: "默认预设", prompt_mode: "inherit", prompt: "", model_id: "", model_when: "empty", effort: "", effort_when: "empty", compression_model_id: "" },
      { id: "study", name: "学习", prompt_mode: "custom", prompt: "你是一个老师，学生正在高考复习阶段。你可以解决学生任何问题。回答问题要有完整过程，并且需要总结做题方法，并且需要你使用圆括号写出关键步骤给予充足的动机与理由，并且询问是否需要发散思考。如你解答的题目，你必须要准确的，答案不能编造答案，实在拿不准可以联网搜索。", model_id: "", model_when: "empty", effort: "", effort_when: "empty", compression_model_id: "" },
    ];
    for (const p of def) {
      d.run("INSERT OR IGNORE INTO presets(id,name,prompt_mode,prompt,model_id,model_when,effort,effort_when,compression_model_id) VALUES(?,?,?,?,?,?,?,?,?)",
        [p.id, p.name, p.prompt_mode, p.prompt, p.model_id, p.model_when, p.effort, p.effort_when, p.compression_model_id]);
    }
  }
  // 导入原应用 Preset 种子（含“喵”）
  try {
    const req = (globalThis as any).require;
    if (req) {
      const fs = req("fs");
      const path = "/userdisk/openfalcon/penchat-of-presets.json";
      if (fs.existsSync(path)) {
        const list = JSON.parse(fs.readFileSync(path, "utf8"));
        for (const it of list || []) {
          if (!it || !it.name) continue;
          const id = String(it.id || ("p_" + Math.random().toString(36).slice(2, 8)));
          const exist = d.get("SELECT id FROM presets WHERE id=?", [id]);
          if (!exist) {
            d.run("INSERT OR IGNORE INTO presets(id,name,prompt_mode,prompt,model_id,model_when,effort,effort_when,compression_model_id) VALUES(?,?,?,?,?,?,?,?,?)",
              [id, it.name, it.prompt ? "custom" : "inherit", it.prompt || "", "", "empty", "", "empty", ""]);
          }
        }
      }
    }
  } catch { /* ignore */ }
}

export function loadSettings(): Settings {
  const d = getDb();
  const r = d.get("SELECT value_json FROM settings WHERE key='app'") as any;
  try { return { ...defaultSettings(), ...(r ? JSON.parse(r.value_json) : {}) }; } catch { return defaultSettings(); }
}
export function saveSettings(s: Settings): void {
  getDb().run("INSERT OR REPLACE INTO settings(key,value_json) VALUES('app',?)", [JSON.stringify(s)]);
}

export function loadProviders(): Provider[] {
  const d = getDb();
  const rows = d.all("SELECT * FROM providers WHERE enabled=1 ORDER BY rowid") as any[];
  let out: Provider[] = rows.map((r) => ({
    id: r.id, name: r.name, api: r.api as any, baseUrl: r.base_url, apiKey: r.api_key, enabled: Boolean(r.enabled),
    models: [],
    meta: JSON.parse(r.metadata_json || "{}"),
  }));
  const mRows = d.all("SELECT * FROM models ORDER BY rowid") as any[];
  const mMap: Record<string, ModelConfig[]> = {};
  for (const m of mRows) {
    const mc: ModelConfig = {
      id: m.id, providerId: m.provider_id, name: m.name, displayName: m.display_name,
      contextBudget: m.context_budget, maxInputTokens: m.max_input_tokens, vision: Boolean(m.vision),
      reasoning: Boolean(m.reasoning), efforts: safeArr(m.efforts_json, ["low", "medium", "high"]),
      summary: Boolean(m.summary), disableReasoning: Boolean(m.disable_reasoning),
      toolSupport: m.tool_support, maxOutputTokens: m.max_output_tokens, enabled: Boolean(m.enabled),
      isDefault: Boolean(m.is_default), meta: safeObj(m.metadata_json),
    };
    (mMap[mc.providerId] = mMap[mc.providerId] || []).push(mc);
  }
  for (const p of out) {
    p.modelConfigs = mMap[p.id] || [];
    p.models = p.modelConfigs.map((m) => m.name);
  }
  return out;
}
function safeArr(s: string, def: string[]): string[] { try { const a = JSON.parse(s); return Array.isArray(a) ? a : def; } catch { return def; } }
function safeObj(s: string): any { try { return JSON.parse(s || "{}"); } catch { return {}; } }

export function saveProviderFull(p: Provider): void {
  const d = getDb();
  d.transaction(() => {
    d.run("INSERT OR REPLACE INTO providers(id,name,api,base_url,api_key,enabled,is_default,metadata_json) VALUES(?,?,?,?,?,?,?,?)",
      [p.id, p.name, p.api, p.baseUrl, p.apiKey, p.enabled === false ? 0 : 1, 0, JSON.stringify(p.meta || {})]);
    d.run("DELETE FROM models WHERE provider_id=?", [p.id]);
    for (const m of p.modelConfigs || []) {
      saveModelRow(m);
    }
  });
}

export function saveModelRow(m: ModelConfig): void {
  getDb().run(`INSERT OR REPLACE INTO models(id,provider_id,name,display_name,context_budget,max_input_tokens,vision,reasoning,efforts_json,summary,disable_reasoning,tool_support,max_output_tokens,enabled,is_default,metadata_json)
    VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)`,
    [m.id, m.providerId, m.name, m.displayName, m.contextBudget, m.maxInputTokens ?? null, m.vision ? 1 : 0, m.reasoning ? 1 : 0,
     JSON.stringify(m.efforts), m.summary ? 1 : 0, m.disableReasoning ? 1 : 0, m.toolSupport, m.maxOutputTokens ?? null, m.enabled ? 1 : 0, m.isDefault ? 1 : 0, JSON.stringify(m.meta || {})]);
}

export function deleteProvider(id: string): void {
  const d = getDb();
  d.run("DELETE FROM providers WHERE id=?", [id]);
  d.run("DELETE FROM models WHERE provider_id=?", [id]);
}

export function loadPresets(): Preset[] {
  const rows = getDb().all("SELECT * FROM presets ORDER BY rowid") as any[];
  return rows.map((r) => ({
    id: r.id, name: r.name, promptMode: r.prompt_mode as any, prompt: r.prompt, modelId: r.model_id,
    modelWhen: r.model_when as any, effort: r.effort, effortWhen: r.effort_when as any, compressionModelId: r.compression_model_id,
  }));
}
export function savePreset(p: Preset): void {
  getDb().run("INSERT OR REPLACE INTO presets(id,name,prompt_mode,prompt,model_id,model_when,effort,effort_when,compression_model_id) VALUES(?,?,?,?,?,?,?,?,?)",
    [p.id, p.name, p.promptMode, p.prompt, p.modelId, p.modelWhen, p.effort, p.effortWhen, p.compressionModelId]);
}
export function deletePreset(id: string): void {
  getDb().run("DELETE FROM presets WHERE id=?", [id]);
}

export function listSessions(includeArchived = false): ChatSession[] {
  const rows = getDb().all(includeArchived ? "SELECT * FROM sessions ORDER BY pinned_at DESC, updated_at DESC" : "SELECT * FROM sessions WHERE status='active' ORDER BY pinned_at DESC, updated_at DESC") as any[];
  return rows.map(rowToSession);
}
function rowToSession(r: any): ChatSession {
  return {
    id: r.id, title: r.title, status: r.status, createdAt: r.created_at, updatedAt: r.updated_at,
    lastMessageAt: r.last_message_at, defaultProviderId: r.default_provider_id, defaultModelId: r.default_model_id,
    messageCount: r.message_count, previewText: r.preview_text, pinnedAt: r.pinned_at || 0, meta: safeObj(r.metadata_json),
  };
}
export function loadSession(id: string): ChatSession | null {
  const r = getDb().get("SELECT * FROM sessions WHERE id=?", [id]) as any;
  return r ? rowToSession(r) : null;
}
export function saveSession(s: ChatSession): void {
  getDb().run(`INSERT OR REPLACE INTO sessions(id,title,status,created_at,updated_at,last_message_at,default_provider_id,default_model_id,message_count,preview_text,metadata_json,pinned_at)
    VALUES(?,?,?,?,?,?,?,?,?,?,?,?)`,
    [s.id, s.title, s.status, s.createdAt, s.updatedAt, s.lastMessageAt, s.defaultProviderId, s.defaultModelId, s.messageCount, s.previewText || "", JSON.stringify(s.meta || {}), s.pinnedAt || 0]);
}
export function deleteSessionRow(id: string): void {
  const d = getDb();
  d.run("DELETE FROM messages WHERE session_id=?", [id]);
  d.run("DELETE FROM retry_groups WHERE session_id=?", [id]);
  d.run("DELETE FROM sessions WHERE id=?", [id]);
}

export function loadMessages(sessionId: string): Msg[] {
  const rows = getDb().all("SELECT * FROM messages WHERE session_id=? ORDER BY seq, created_at", [sessionId]) as any[];
  return rows.map((r) => ({
    id: r.id, sessionId: r.session_id, seq: r.seq, role: r.role as any, status: r.status as any,
    createdAt: r.created_at, providerId: r.provider_id, modelId: r.model_id,
    text: r.output_text, reasoning: r.reasoning_text, parentId: r.parent_id || "", activeBranch: r.active_branch !== 0,
    meta: safeObj(r.metadata_json),
  }));
}
export function saveMsg(m: Msg): void {
  getDb().run(`INSERT OR REPLACE INTO messages(id,session_id,seq,role,status,created_at,provider_id,model_id,output_text,reasoning_text,metadata_json,parent_id,active_branch)
    VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)`,
    [m.id, m.sessionId, m.seq, m.role, m.status || "ok", m.createdAt, m.providerId || "", m.modelId || "", m.text, m.reasoning || "",
     JSON.stringify(m.meta || {}), m.parentId || "", m.activeBranch === false ? 0 : 1]);
}
export function deleteMessagesFrom(sessionId: string, seqFrom: number): void {
  getDb().run("DELETE FROM messages WHERE session_id=? AND seq>=?", [sessionId, seqFrom]);
}

export function loadMemories(): { id: string; content: string; createdAt: number }[] {
  return getDb().all("SELECT * FROM memories ORDER BY created_at DESC") as any[];
}
export function addMemory(content: string): void {
  getDb().run("INSERT INTO memories(id,content,created_at) VALUES(?,?,?)", ["m_" + Date.now(), content.slice(0, 512), Date.now()]);
}
export function removeMemory(id: string): void {
  getDb().run("DELETE FROM memories WHERE id=?", [id]);
}
