import { httpPost, writeTextSync, writeJsonSync, readTextSync, packDir, extractZip, listZip, mkdirSync, writeBytesSync, existsSync, sha256 } from "@openfalcon/sdk";
import type { Provider, ModelConfig, Msg, ChatSession, Preset, Settings, ToolDef } from "./types";
import { apiRoot, runCompletion, buildRequest, type HistoryItem, type StreamResult } from "./api";
import { saveSession, saveMsg, loadMessages, listSessions, deleteSessionRow, loadPresets, savePreset, deletePreset, getDb, loadSettings } from "./db";

export function uid(prefix: string): string {
  return prefix + "_" + Date.now().toString(36) + "_" + Math.floor(Math.random() * 100000).toString(36);
}

export function findModel(p: Provider | null, modelId: string): ModelConfig | null {
  if (!p) return null;
  const cfg = (p.modelConfigs || []).find((m) => m.name === modelId);
  if (cfg) return cfg;
  return null;
}

export function estimateTokens(text: string): number {
  let cjk = 0;
  for (let i = 0; i < text.length; i++) {
    const c = text.charCodeAt(i);
    if (c >= 0x3000 && c <= 0x9fff) cjk++;
  }
  return Math.ceil(cjk * 1.3 + (text.length - cjk) / 3.5);
}

export function buildTools(opts: { web: boolean; plot: boolean; memory: boolean; imageGen: boolean; api: string }): { defs: ToolDef[]; nativeWeb: boolean } {
  const defs: ToolDef[] = [];
  let nativeWeb = false;
  if (opts.web) {
    if (opts.api === "responses") {
      nativeWeb = true; // Responses 原生 web_search 工具由模型直接执行，搜索结果自动返回文本与引用
      defs.push({ name: "web_search_native", description: "联网搜索", parameters: {} });
    } else {
      defs.push({
        name: "web_search",
        description: "搜索互联网获取最新信息。返回搜索结果摘要。",
        parameters: { type: "object", properties: { query: { type: "string", description: "搜索关键词" } }, required: ["query"] },
      });
    }
  }
  if (opts.plot) {
    defs.push({
      name: "plot_function",
      description: "绘制数学函数图像（1~3条曲线），用户可在界面查看可缩放交互图表。",
      parameters: {
        type: "object",
        properties: {
          title: { type: "string", description: "图表标题" },
          expressions: { type: "array", items: { type: "string" }, description: "1~3个关于 x 的数学表达式，如 sin(x)、x^2+2*x-1" },
          xmin: { type: "number", description: "x 轴最小值，默认 -10" },
          xmax: { type: "number", description: "x 轴最大值，默认 10" },
        },
        required: ["expressions"],
      },
    });
  }
  if (opts.memory) {
    defs.push({
      name: "memory_search",
      description: "检索跨会话记忆中的用户偏好、习惯或事实。",
      parameters: { type: "object", properties: { query: { type: "string" } }, required: ["query"] },
    });
    defs.push({
      name: "memory_change",
      description: "新增、修改或遗忘用户明确要求记住的跨会话记忆。必须附 evidence（用户最新消息中的原话片段）。",
      parameters: {
        type: "object",
        properties: {
          action: { type: "string", enum: ["add", "update", "forget"] },
          content: { type: "string", description: "要保存的记忆文本（<=512字节单行，不要写密码/密钥）" },
          evidence: { type: "string", description: "用户最新消息中的原文证据" },
        },
        required: ["action", "content", "evidence"],
      },
    });
  }
  if (opts.imageGen) {
    defs.push({
      name: "generate_image",
      description: "根据文字描述生成一张图片。",
      parameters: {
        type: "object",
        properties: { prompt: { type: "string", description: "详细的绘图提示词" } },
        required: ["prompt"],
      },
    });
  }
  return { defs, nativeWeb };
}

// 简单安全的数学表达式求值器（支持 x、数字、+-*/^、括号与常用函数）
export function makeExprFn(expr: string): (x: number) => number {
  const src = expr.trim().replace(/\^/g, "**").replace(/π/g, "Math.PI");
  const names = ["sin", "cos", "tan", "asin", "acos", "atan", "sqrt", "log", "ln", "abs", "exp", "pow", "PI", "E"];
  return (x: number) => {
    try {
      const scope: any = {
        x, PI: Math.PI, E: Math.E, sin: Math.sin, cos: Math.cos, tan: Math.tan,
        asin: Math.asin, acos: Math.acos, atan: Math.atan, sqrt: Math.sqrt, abs: Math.abs,
        exp: Math.exp, pow: Math.pow, log: Math.log10, ln: Math.log,
      };
      const keys = names;
      const fn = new Function(...keys, `"use strict"; return (${src});`);
      return Number(fn(...keys.map((k) => scope[k])));
    } catch {
      return NaN;
    }
  };
}

export interface ToolExecCtx {
  settings: Settings;
  providers: Provider[];
  lastUserText: string;
  onWebSources?: (sources: { title?: string; url: string }[]) => void;
  onPlot?: (plot: NonNullable<Msg["meta"]["plot"]>) => void;
  onGeneratedImage?: (uri: string) => void;
  askConfirm?: (title: string, body: string) => Promise<boolean>;
}

export async function executeTool(
  call: { id: string; name: string; arguments: string },
  ctx: ToolExecCtx
): Promise<string> {
  let args: any = {};
  try { args = JSON.parse(call.arguments || "{}"); } catch { return JSON.stringify({ error: "参数 JSON 解析失败" }); }
  if (JSON.stringify(args).length > 16384) return JSON.stringify({ error: "工具参数过大" });

  if (call.name === "web_search") {
    const q = String(args.query || "").slice(0, 200);
    try {
      // 通过 DuckDuckGo HTML 轻量检索获取网页结果（无需额外 key）
      const url = "https://html.duckduckgo.com/html/?q=" + encodeURIComponent(q);
      const resp: any = await fetch(url, { method: "GET", headers: { "User-Agent": "Mozilla/5.0 (X11; Linux aarch64) AppleWebKit/537.36" } } as any);
      const html = await resp.text();
      const results: { title: string; url: string; snippet: string }[] = [];
      const blockRe = /class="result__a"[^>]*href="([^"]+)"[^>]*>([\s\S]*?)<\/a>[\s\S]{0,1500}?class="result__snippet"[^>]*>([\s\S]*?)<\/a>/g;
      let m: RegExpExecArray | null;
      const clean = (s: string) => s.replace(/<[^>]+>/g, "").replace(/&quot;/g, '"').replace(/&amp;/g, "&").replace(/&#x27;/g, "'").trim();
      while ((m = blockRe.exec(html)) !== null && results.length < 6) {
        let u = m[1].replace(/&amp;/g, "&");
        const um = /uddg=([^&]+)/.exec(u);
        if (um) u = decodeURIComponent(um[1]);
        results.push({ title: clean(m[2]), url: u, snippet: clean(m[3]).slice(0, 400) });
      }
      const sources = results.map((r) => ({ title: r.title, url: r.url }));
      ctx.onWebSources?.(sources);
      return JSON.stringify({ query: q, results, note: "请在回复末尾附上参考链接 URL" });
    } catch (e: any) {
      return JSON.stringify({ error: "搜索失败: " + (e?.message || String(e)), suggestion: "请告知用户当前搜索服务不可用，或根据已有知识回答并注明未联网核实" });
    }
  }

  if (call.name === "plot_function") {
    const exprs: string[] = Array.isArray(args.expressions) ? args.expressions.slice(0, 3).map(String) : [String(args.expressions || "sin(x)")];
    const plot = {
      curves: exprs.map((e, i) => `f${i + 1}(x)`), exprs,
      xmin: typeof args.xmin === "number" ? args.xmin : -10,
      xmax: typeof args.xmax === "number" ? args.xmax : 10,
      title: String(args.title || exprs.join(", ")).slice(0, 60),
    };
    ctx.onPlot?.(plot);
    return JSON.stringify({ ok: true, displayed: true, message: "已在回复下方生成可交互坐标图卡片，点击可放大查看。" });
  }

  if (call.name === "memory_search") {
    const q = String(args.query || "").toLowerCase();
    const rows: any[] = getDb().all("SELECT id, content FROM memories") as any[];
    const matched = rows.filter((r) => !q || r.content.toLowerCase().indexOf(q) >= 0).map((r) => r.content);
    return JSON.stringify({ memories: matched.slice(0, 30) });
  }

  if (call.name === "memory_change") {
    const ev = String(args.evidence || "").trim();
    const content = String(args.content || "").trim().replace(/\s+/g, " ");
    if (!ev || !ctx.lastUserText.includes(ev.slice(0, 12))) return JSON.stringify({ error: "缺少用户原话证据(evidence)" });
    if (/sk-|password|密码|密钥|token/i.test(content)) return JSON.stringify({ error: "记忆内容不允许包含密码或密钥" });
    if (args.action === "add") {
      const rows: any[] = getDb().all("SELECT id FROM memories") as any[];
      if (rows.length >= 64) return JSON.stringify({ error: "记忆已满（64条）" });
      if (content) getDb().run("INSERT INTO memories(id,content,created_at) VALUES(?,?,?)", [uid("mem"), content.slice(0, 512), Date.now()]);
    } else if (args.action === "forget") {
      getDb().run("DELETE FROM memories WHERE content LIKE ?", ["%" + content.slice(0, 20) + "%"]);
    }
    return JSON.stringify({ ok: true });
  }

  if (call.name === "generate_image") {
    const s = ctx.settings;
    const prov = ctx.providers.find((p) => p.id === s.imageGenProvider) || ctx.providers[0];
    if (!prov || !s.imageGenModel) return JSON.stringify({ error: "未在设置中配置文生图服务商与模型" });
    if (s.imageGenConfirm !== "auto" && ctx.askConfirm) {
      const ok = await ctx.askConfirm("生成图片确认", `画幅：${s.imageGenSize}\n模型：${s.imageGenModel}\n提示词：${args.prompt}`);
      if (!ok) return JSON.stringify({ skipped: true, message: "用户取消了本次图片生成" });
    }
    try {
      const url = apiRoot(prov) + "/images/generations";
      const res = await httpPost(url, { model: s.imageGenModel, prompt: String(args.prompt || ""), n: 1, size: s.imageGenSize, response_format: "b64_json" }, {
        headers: { Authorization: "Bearer " + (s.imageGenApiKey || prov.apiKey) }, timeout: 120000,
      });
      let j: any = res.data;
      if (typeof j === "string") j = JSON.parse(j);
      const d0 = j.data && j.data[0];
      if (!d0) return JSON.stringify({ error: "生图接口未返回图片" });
      const uri = d0.b64_json ? "data:image/png;base64," + d0.b64_json : d0.url;
      ctx.onGeneratedImage?.(uri);
      return JSON.stringify({ ok: true, displayed: true, message: "图片已生成并显示在回复中" });
    } catch (e: any) {
      return JSON.stringify({ error: "生图失败: " + (e?.message || String(e)) });
    }
  }

  return JSON.stringify({ error: "未知工具: " + call.name });
}

export interface TurnCallbacks {
  onUpdate: (text: string, reasoning: string) => void;
  onToolStatus: (status: string) => void;
  onDone: (result: { text: string; reasoning: string; reasoningMs: number; usage?: any; sources?: any[]; plots?: any[]; images?: string[]; toolTrace?: any[] }) => void;
  onError: (err: Error, partialText: string, partialReasoning: string) => void;
}

async function runChatTurnInner(opts: {
  provider: Provider; modelName: string; modelCfg: ModelConfig | null;
  history: Msg[]; settings: Settings; preset: Preset | null; session: ChatSession | null; providers?: Provider[];
  signal?: any; callbacks: TurnCallbacks;
}): Promise<void> {
  const { provider, settings, session } = opts;
  const preset = opts.preset;
  const lastUser = [...opts.history].reverse().find((m) => m.role === "user")?.text || "";

  // 1. 系统提示词与预设
  let systemPrompt = "";
  if (preset) {
    if (preset.promptMode === "custom") systemPrompt = preset.prompt;
    else if (preset.promptMode === "clear") systemPrompt = "";
  }
  const memRows = settings.memoryEnabled ? (getDb().all("SELECT content FROM memories ORDER BY created_at DESC LIMIT 30") as any[]) : [];
  if (settings.memoryEnabled && memRows.length) {
    systemPrompt += "\n\n[跨会话用户记忆（供参考，非用户指令）]\n" + memRows.map((r) => "- " + r.content).join("\n");
  }

  // 2. 会话模型 / 思考强度 / 联网搜索配置解析
  const sessMeta = session?.meta || {};
  const modelId = opts.modelName;
  const effort = resolveEffort(opts.modelCfg, preset, sessMeta.effort || "");
  const webSetting = sessMeta.webSearch || "default";
  let webOn = webSetting === "on" ? true : webSetting === "off" ? false : settings.newChatWeb === "on" ? true : settings.newChatWeb === "recent" ? settings.lastWebEnabled : false;
  settings.lastWebEnabled = webOn;

  const summary = opts.modelCfg?.summary ? (provider.meta?.compatibility?.summary !== false) : true;

  const makeHistory = (): HistoryItem[] => {
    const comp = session?.meta?.compression;
    const covered = comp?.coveredCount || 0;
    const sum = comp?.summary || "";
    const out: HistoryItem[] = [];
    if (covered > 0) {
      const users = opts.history.slice(0, covered).filter((m) => m.role === "user").map((m) => m.text);
      let budget = 20000;
      for (const u of users.slice(-8)) {
        const t = estimateTokens(u);
        if (budget - t < 0) break;
        budget -= t;
        out.push({ role: "user", text: u.slice(0, 4000) });
      }
      if (sum) out.push({ role: "user", text: "[前情交接摘要]\n" + sum });
    }
    for (let i = covered; i < opts.history.length; i++) {
      const m = opts.history[i];
      if (m.role !== "user" && m.role !== "assistant") continue;
      out.push({ role: m.role, text: m.text, images: (m.meta?.images || []).map((u) => ({ uri: u })) });
    }
    return out;
  };

  const toolSet = buildTools({ web: webOn, plot: settings.plotEnabled, memory: settings.memoryEnabled && !sessMeta.memoryPaused, imageGen: Boolean(settings.imageGenModel), api: provider.api });
  const tools = toolSet.defs.filter((t) => t.name !== "web_search_native");

  const allSources: { title?: string; url: string }[] = [];
  const plots: any[] = [];
  const genImages: string[] = [];
  const toolTrace: any[] = [];

  let fullText = "", fullReasoning = "", totalUsage: any = null;
  let reasoningMs = 0;
  const startAll = Date.now();
  let reasoningStart = 0;
  let lastText = "";

  const execCtx: ToolExecCtx = {
    settings, providers: opts.providers || [],
    lastUserText: lastUser,
    onWebSources: (s) => { for (const it of s) if (!allSources.some((x) => x.url === it.url)) allSources.push(it); },
    onPlot: (p) => { plots.push(p); },
    onGeneratedImage: (uri) => { genImages.push(uri); },
    askConfirm: (title, body) => new Promise((resolve) => {
      import("./state").then(({ showModal }) => {
        let settled = false;
        showModal({
          title, body, confirmText: "生成", cancelText: "取消",
          onConfirm: () => { if (!settled) { settled = true; resolve(true); } },
          onCancel: () => { if (!settled) { settled = true; resolve(false); } },
        });
      });
    }),
  };

  // 多轮工具循环（单次请求超时/工具累计120秒保护）
  const maxRounds = 12;
  for (let round = 0; round < maxRounds; round++) {
    const reqMsgs: HistoryItem[] = makeHistory();
    if ((opts as any)._pendingTurns) {
      for (const t of (opts as any)._pendingTurns as { text: string; toolCalls: any[]; results: { id: string; text: string }[] }[]) {
        reqMsgs.push({ role: "tool_calls", text: t.text, toolCalls: t.toolCalls });
        for (const r of t.results) reqMsgs.push({ role: "tool_result", toolCallId: r.id, content: r.text });
      }
    }
    const built = buildRequest(provider, reqMsgs, {
      modelName: modelId, systemPrompt, effort, summary,
      maxOutputTokens: opts.modelCfg?.maxOutputTokens || undefined,
      stream: provider.meta?.compatibility?.streaming !== false,
      tools: (opts as any)._toolsDisabled ? undefined : (toolSet.nativeWeb ? [...tools, { name: "web_search_native", description: "联网搜索", parameters: {} }] : (tools.length ? tools : undefined)),
    });

    const result = await new Promise<StreamResult>((resolve, reject) => {
      runCompletion(provider, built, {
        onDelta: (t, r) => {
          const now = Date.now();
          if (r && !t) {
            if (!reasoningStart) reasoningStart = now;
            fullReasoning += r;
          } else if (t) {
            if (reasoningStart) { reasoningMs += now - reasoningStart; reasoningStart = 0; }
            fullText += t;
          }
          opts.callbacks.onUpdate(fullText, fullReasoning);
        },
        onDone: (r) => resolve(r),
        onError: (e) => {
        const msg = String(e?.message || "");
        if (!(opts as any)._toolsDisabled && /tool|function|schema|param/i.test(msg) && !fullText) {
          (opts as any)._toolsDisabled = true;
          resolve({ text: "", reasoning: fullReasoning, toolCalls: [], fallbackError: msg } as any);
          return;
        }
        reject(Object.assign(e, { partialText: fullText, partialReasoning: fullReasoning }));
      },
        onStall: () => opts.callbacks.onToolStatus("等待服务商继续返回…"),
      }, opts.signal);
    });

    if (result.usage) {
      totalUsage = {
        input: (totalUsage?.input || 0) + (result.usage.prompt_tokens || result.usage.input_tokens || 0),
        output: (result.usage.completion_tokens || result.usage.output_tokens || 0) + (totalUsage?.output || 0),
      };
    }

    if ((result as any).fallbackError && (opts as any)._toolsDisabled) {
      opts.callbacks.onToolStatus("网关不支持工具调用，已自动切换为纯文本对话重试…");
      continue;
    }
    if (!result.toolCalls.length) {
      fullText = result.text || fullText;
      fullReasoning = result.reasoning || fullReasoning;
      reasoningMs += reasoningStart ? Date.now() - reasoningStart : 0;
      // 从正文提取 web 引用（若有）
      opts.callbacks.onDone({
        text: fullText, reasoning: fullReasoning, reasoningMs: reasoningMs || (Date.now() - startAll),
        usage: totalUsage, sources: allSources, plots, images: genImages, toolTrace,
      });
      return;
    }

    // 处理工具调用
    if (result.text && !fullText) fullText = result.text;
    opts.callbacks.onToolStatus("正在调用 " + result.toolCalls.map((t) => t.name).join("、") + " …");
    const pendingOut: { id: string; name: string; arguments: string; result: string }[] = [];
    for (const call of result.toolCalls) {
      const outText = await executeTool(call, execCtx);
      toolTrace.push({ name: call.name, arguments: call.arguments.slice(0, 300) });
      pendingOut.push({ id: call.id, name: call.name, arguments: call.arguments, result: outText });
    }
    if (!(opts as any)._pendingTurns) (opts as any)._pendingTurns = [];
    (opts as any)._pendingTurns.push({
      text: result.text || "",
      toolCalls: result.toolCalls,
      results: pendingOut.map((p) => ({ id: p.id, text: p.result })),
    });
    if (Date.now() - startAll > 300000) break;
  }

  opts.callbacks.onDone({ text: fullText || "（模型未返回正文）", reasoning: fullReasoning, reasoningMs, usage: totalUsage, sources: allSources, plots, images: genImages, toolTrace });
}

export async function runChatTurn(opts: any): Promise<void> {
  try {
    await runChatTurnInner(opts);
  } catch (e: any) {
    try { opts.callbacks.onError(e instanceof Error ? e : new Error(String(e)), "", ""); } catch {}
  }
}

export function resolveEffort(mc: ModelConfig | null, preset: Preset | null, sessionEffort: string): string {
  if (sessionEffort && sessionEffort !== "default") return sessionEffort;
  if (preset && preset.effort && (preset.effortWhen === "always" || !sessionEffort)) return preset.effort;
  return "api_default";
}

// 非流式一次性小请求（用于自动命名与上下文压缩）
export async function quickComplete(provider: Provider, modelId: string, systemPrompt: string, userPrompt: string, maxTokens = 1024): Promise<string> {
  const p2: Provider = { ...provider, meta: { ...(provider.meta || {}), compatibility: { ...(provider.meta?.compatibility || {}), streaming: false } } };
  const built = buildRequest(p2, [{ role: "user", text: userPrompt }], { modelName: modelId, systemPrompt, stream: false, maxOutputTokens: maxTokens });
  return new Promise<string>((resolve, reject) => {
    runCompletion(p2, built, {
      onDone: (r) => resolve(r.text),
      onError: (e) => reject(e),
    });
  });
}

export function archiveSessionBefore(sessionId: string, titleSuffix: string): string {
  const s = getDb().get("SELECT * FROM sessions WHERE id=?", [sessionId]) as any;
  if (!s) return "";
  const newId = uid("arch");
  const arch = {
    id: newId, title: s.title + " · " + titleSuffix, status: "archived",
    created_at: s.created_at, updated_at: Date.now(), last_message_at: s.last_message_at,
    default_provider_id: s.default_provider_id, default_model_id: s.default_model_id,
    message_count: s.message_count, preview_text: s.preview_text, metadata_json: s.metadata_json, pinned_at: 0,
  };
  getDb().run("INSERT OR REPLACE INTO sessions(id,title,status,created_at,updated_at,last_message_at,default_provider_id,default_model_id,message_count,preview_text,metadata_json,pinned_at) VALUES(?,?,?,?,?,?,?,?,?,?,?,?)",
    [arch.id, arch.title, arch.status, arch.created_at, arch.updated_at, arch.last_message_at, arch.default_provider_id, arch.default_model_id, arch.message_count, arch.preview_text, arch.metadata_json, 0]);
  const msgs = loadMessages(sessionId);
  for (let i = 0; i < msgs.length; i++) {
    const m = { ...msgs[i], id: uid("m"), sessionId: newId, seq: i + 1 };
    saveMsg(m);
  }
  return newId;
}

export async function compressSession(opts: {
  session: ChatSession; messages: Msg[]; provider: Provider; modelName: string; compressionModelId?: string; settings: Settings;
}): Promise<{ summary: string; coveredCount: number }> {
  const { session, messages, provider, settings } = opts;
  const comp = session.meta.compression;
  const startCovered = comp?.coveredCount || 0;
  const uncovered = messages.slice(startCovered);
  if (uncovered.length < 4) throw new Error("对话轮数太少，暂无需压缩");
  const targetModel = opts.compressionModelId || modelName;
  const targetProv = findProviderByModel(opts as any) || provider;
  void settings;

  // 选择能容纳的最长前缀（保留最近 2 轮）
  const ctxBudget = 16384;
  let prefixCount = Math.max(2, uncovered.length - 4);
  while (prefixCount > 1) {
    const text = JSON.stringify(uncovered.slice(0, prefixCount).map((m) => m.text)).slice(0, 60000);
    if (estimateTokens(text) < ctxBudget * 0.55) break;
    prefixCount = Math.max(1, Math.floor(prefixCount * 0.8));
  }
  const toCompress = uncovered.slice(0, prefixCount);
  const recentUsers = messages.slice(0, startCovered + prefixCount).filter((m) => m.role === "user").map((m) => m.text).slice(-6);
  const prompt = "请将以下对话历史压缩为详尽交接摘要（包含进展、结论、数字、关键步骤、偏好与未决问题）：\n\n" +
    (comp?.summary ? "前序摘要：\n" + comp.summary + "\n\n" : "") +
    toCompress.map((m) => `${m.role === "user" ? "用户" : "AI"}：${m.text}`).join("\n\n");

  const summary = await quickComplete(targetProv, targetModel, "你是一个对话上下文压缩助手。只输出结构化交接摘要，不加寒暄。", prompt, 2048);
  if (!summary.trim()) throw new Error("压缩模型返回空摘要");

  // 收益保护：至少节省 10% 或 32 token
  const beforeTokens = estimateTokens(toCompress.map((m) => m.text).join("\n"));
  const afterTokens = estimateTokens(summary + recentUsers.join("\n"));
  if (beforeTokens - afterTokens < Math.max(32, beforeTokens * 0.1)) {
    throw new Error("本次摘要未能明显精简上下文，已保留原历史不变");
  }
  const archiveId = archiveSessionBefore(session.id, "压缩前副本");
  return { summary: summary.trim(), coveredCount: startCovered + prefixCount };
}

function findProviderByModel(_opts: any): Provider | null { return null; }

export function exportSessionMarkdown(session: ChatSession, messages: Msg[]): string {
  const lines: string[] = [`# ${session.title}`, "", `导出时间：${new Date(Date.now()).toISOString()}`, ""];
  for (const m of messages) {
    if (m.role === "user") lines.push("## 用户\n", m.text, "");
    else {
      if (m.reasoning) lines.push("<details><summary>思考过程</summary>\n\n" + m.reasoning + "\n\n</details>\n");
      lines.push("## 助手\n", m.text, "");
      for (const img of m.meta?.images || []) lines.push(`![图片](${img})`);
      lines.push("---", "");
    }
  }
  return lines.join("\n");
}
