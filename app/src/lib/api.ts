import { httpStream, httpGet, httpPost } from "@openfalcon/sdk";
import type { Provider, ModelConfig, Msg } from "./types";

export interface ChatImage { uri: string; mimeType?: string }
export interface ApiMessage { role: string; text: string; images?: ChatImage[] }

export interface ToolDef {
  name: string; description: string; parameters: Record<string, any>;
}

function stripEndpoint(url: string): string {
  let root = (url || "").trim();
  while (root.endsWith("/")) root = root.slice(0, -1);
  for (const suffix of ["/chat/completions", "/responses", "/v1/messages"]) {
    if (root.endsWith(suffix)) root = root.slice(0, -suffix.length);
  }
  return root;
}
export function apiRoot(p: Provider): string {
  const root = stripEndpoint(p.baseUrl);
  if (!root) throw new Error("Base URL 为空");
  return root;
}

function b64Encode(bytes: Uint8Array): string {
  const chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=";
  let out = "", i = 0;
  while (i < bytes.length) {
    const c1 = bytes[i++], c2 = i < bytes.length ? bytes[i++] : NaN, c3 = i < bytes.length ? bytes[i++] : NaN;
    const e1 = c1 >> 2, e2 = ((c1 & 3) << 4) | (c2 >> 4), e3 = isNaN(c2) ? 64 : ((c2 & 15) << 2) | (c3 >> 6), e4 = isNaN(c3) ? 64 : (c3 & 63);
    out += chars.charAt(e1) + chars.charAt(e2) + chars.charAt(e3) + chars.charAt(e4);
  }
  return out;
}

export function uriToDataUrl(uri: string): string {
  if (!uri) return "";
  // 真正的 data URL 直接使用；注意 data:// 是 OpenFalcon 虚拟路径，不是 data URL！
  if (/^data:image\//i.test(uri) || uri.startsWith("http")) return uri;
  try {
    const req = (globalThis as any).require;
    const fs = req ? req("fs") : null;
    if (fs) {
      const path = uri.startsWith("file://") ? uri.slice(7) : uri;
      const buf = fs.readFileSync(path, "buffer");
      const bytes = buf instanceof Uint8Array ? buf : new Uint8Array(buf);
      if (!bytes.length) throw new Error("empty image file");
      const lower = path.toLowerCase();
      const ext = lower.endsWith(".png") ? "png" : lower.endsWith(".webp") ? "webp" : lower.endsWith(".gif") ? "gif" : "jpeg";
      return `data:image/${ext};base64,` + b64Encode(bytes);
    }
  } catch (e: any) {
    throw new Error("图片文件已失效或无法读取（" + uri.slice(0, 48) + "），请重新扫描或重新选图");
  }
  return uri;
}

// 统一内部历史格式：role 为 user/assistant，tool 消息包含 {toolCallId, content}
export interface HistoryItem {
  role: "user" | "assistant" | "tool_calls" | "tool_result";
  text?: string; images?: ChatImage[];
  toolCalls?: { id: string; name: string; arguments: string }[];
  toolCallId?: string; content?: string;
}

export function buildRequest(
  p: Provider,
  history: HistoryItem[],
  opts: {
    modelName: string; systemPrompt?: string; effort?: string; summary?: boolean;
    maxOutputTokens?: number; stream?: boolean; tools?: ToolDef[];
  }
): { url: string; body: any; headers: Record<string, string> } {
  const base = apiRoot(p);
  const stream = opts.stream !== false;

  if (p.api === "anthropic") {
    const m = p.meta?.anthropic || {};
    const headers: Record<string, string> = {
      "Content-Type": "application/json", "anthropic-version": m.version || "2023-06-01", Accept: "text/event-stream",
      ...(m.authHeader === "bearer" ? { Authorization: "Bearer " + p.apiKey } : { "x-api-key": p.apiKey }),
    };
    const msgs: any[] = [];
    let pendingToolResults: any[] = [];
    const flushToolResults = () => {
      if (pendingToolResults.length) { msgs.push({ role: "user", content: pendingToolResults }); pendingToolResults = []; }
    };
    for (const h of history) {
      if (h.role === "tool_result") {
        pendingToolResults.push({ type: "tool_result", tool_use_id: h.toolCallId, content: h.content || "" });
        continue;
      }
      flushToolResults();
      if (h.role === "tool_calls") {
        const content: any[] = [];
        if (h.text) content.push({ type: "text", text: h.text });
        for (const tc of h.toolCalls || []) content.push({ type: "tool_use", id: tc.id, name: tc.name, input: safeParse(tc.arguments) });
        msgs.push({ role: "assistant", content });
      } else {
        const content: any[] = [];
        for (const img of h.images || []) {
          const url = uriToDataUrl(img.uri);
          if (/^https?:\/\//i.test(url)) content.push({ type: "image", source: { type: "url", url } });
          else {
            const prefix = /^data:(image\/[^;,]+);base64,/i.exec(url);
            if (!prefix || url.length === prefix[0].length) throw new Error("图片格式无效，请重新选图");
            content.push({ type: "image", source: { type: "base64", media_type: prefix[1], data: url.slice(prefix[0].length) } });
          }
        }
        if (h.text) content.push({ type: "text", text: h.text });
        msgs.push({ role: h.role === "assistant" ? "assistant" : "user", content });
      }
    }
    flushToolResults();
    const body: any = {
      model: opts.modelName, max_tokens: opts.maxOutputTokens || m.maxTokens || 16384, stream, messages: msgs,
    };
    if (opts.systemPrompt) body.system = opts.systemPrompt;
    if (opts.effort && opts.effort !== "api_default") {
      const budgetMap: Record<string, number> = { none: 0, minimal: 1024, low: 1024, medium: 4096, high: 8192, xhigh: 12288, max: 14336 };
      const bt = budgetMap[opts.effort] || 0;
      if (bt > 0) body.thinking = { type: "enabled", budget_tokens: Math.min(bt, Math.max(1024, (body.max_tokens - 1024))) };
      else if (opts.effort === "none") body.thinking = { type: "disabled" };
    }
    if (opts.tools && opts.tools.length) body.tools = opts.tools.map((t) => ({ name: t.name, description: t.description, input_schema: t.parameters }));
    return { url: base.endsWith("/v1") ? base + "/messages" : base + "/v1/messages", body, headers };
  }

  if (p.api === "responses") {
    const input: any[] = [];
    if (opts.systemPrompt) input.push({ role: "system", content: [{ type: "input_text", text: opts.systemPrompt }] });
    for (const h of history) {
      if (h.role === "tool_result") {
        input.push({ type: "function_call_output", call_id: h.toolCallId, output: h.content || "" });
      } else if (h.role === "tool_calls") {
        if (h.text) input.push({ role: "assistant", content: [{ type: "input_text", text: h.text }] });
        for (const tc of h.toolCalls || []) input.push({ type: "function_call", call_id: tc.id, name: tc.name, arguments: tc.arguments || "{}" });
      } else {
        const content: any[] = [];
        for (const img of h.images || []) content.push({ type: "input_image", image_url: uriToDataUrl(img.uri) });
        content.push({ type: "input_text", text: h.text || "" }); // input_text 兼容所有网关
        input.push({ role: h.role, content });
      }
    }
    const headers: Record<string, string> = { "Content-Type": "application/json", Accept: "text/event-stream", Authorization: "Bearer " + p.apiKey };
    const body: any = { model: opts.modelName, stream, store: false, input };
    if (opts.effort && opts.effort !== "api_default") {
      body.reasoning = { effort: opts.effort === "none" ? "none" : opts.effort };
    }
    if (opts.summary) body.reasoning = { ...(body.reasoning || {}), summary: "auto" };
    if (opts.maxOutputTokens) body.max_output_tokens = opts.maxOutputTokens;
    if (opts.tools && opts.tools.length) {
      body.tools = opts.tools.map((t) => t.name === "web_search_native" ? { type: "web_search" } : { type: "function", name: t.name, description: t.description, parameters: t.parameters });
    }
    return { url: base.endsWith("/v1") ? base + "/responses" : base + "/v1/responses", body, headers };
  }

  // Chat Completions
  const headers: Record<string, string> = { "Content-Type": "application/json", Accept: "text/event-stream", Authorization: "Bearer " + p.apiKey };
  const msgs: any[] = [];
  if (opts.systemPrompt) msgs.push({ role: "system", content: opts.systemPrompt });
  for (const h of history) {
    if (h.role === "tool_result") {
      msgs.push({ role: "tool", tool_call_id: h.toolCallId, content: h.content || "" });
    } else if (h.role === "tool_calls") {
      msgs.push({
        role: "assistant", content: h.text || null,
        tool_calls: (h.toolCalls || []).map((tc) => ({ id: tc.id, type: "function", function: { name: tc.name, arguments: tc.arguments || "{}" } })),
      });
    } else if (h.images && h.images.length) {
      const content: any[] = h.images.map((img) => ({ type: "image_url", image_url: { url: uriToDataUrl(img.uri) } }));
      if (h.text) content.push({ type: "text", text: h.text });
      msgs.push({ role: h.role, content });
    } else {
      msgs.push({ role: h.role, content: h.text || "" });
    }
  }
  const body: any = { model: opts.modelName, stream, messages: msgs };
  if (opts.stream !== false) body.stream_options = { include_usage: true };
  if (opts.maxOutputTokens) body.max_tokens = opts.maxOutputTokens;
  if (opts.effort && opts.effort !== "api_default") body.reasoning_effort = opts.effort === "none" ? "none" : opts.effort;
  if (opts.tools && opts.tools.length) {
    body.tools = opts.tools.map((t) => t.name === "web_search_native"
      ? { type: "web_search" }
      : { type: "function", function: { name: t.name, description: t.description, parameters: t.parameters } });
  }
  return { url: base.endsWith("/v1") ? base + "/chat/completions" : base + "/v1/chat/completions", body, headers };
}

function safeParse(s: string): any { try { return JSON.parse(s || "{}"); } catch { return {}; } }

export interface StreamResult {
  text: string; reasoning: string;
  toolCalls: { id: string; name: string; arguments: string }[];
  usage?: any; responseId?: string; sources?: { title?: string; url: string }[];
  reasoningMs?: number;
}

export function runCompletion(
  p: Provider, req: { url: string; body: any; headers: Record<string, string> },
  cb: {
    onDelta?: (text: string, reasoning: string) => void;
    onDone: (r: StreamResult) => void;
    onError: (e: Error) => void;
    onStall?: () => void;
  }, signal?: any
): void {
  const out: StreamResult = { text: "", reasoning: "", toolCalls: [], sources: [] };
  let done = false, openedOk = false, httpStatus = 0, rawErrBody = "";
  let lastActivity = Date.now();
  const stallTimer = setInterval(() => {
    if (done) return;
    const idle = Date.now() - lastActivity;
    if (idle > 15000 && idle < 17500) cb.onStall?.();
    if (idle > 120000) fail(new Error("服务商 120 秒未返回新内容，连接已断开"));
  }, 5000);

  const finish = () => {
    if (done) return;
    done = true;
    clearInterval(stallTimer);
    if (!openedOk && httpStatus >= 400) {
      fail(extractHttpErr(httpStatus, rawErrBody));
      return;
    }
    if (!out.text && !out.reasoning && !out.toolCalls.length && !rawErrBody) {
      // 允许纯思考结束后有 content，若两者都空且无错误则视为空响应
    }
    cb.onDone(out);
  };
  const fail = (e: Error) => {
    if (done) return;
    done = true;
    clearInterval(stallTimer);
    cb.onError(e);
  };

  if (signal && signal.aborted) { fail(new Error("已取消")); return; }
  if (signal && typeof signal.addEventListener === "function") {
    try { signal.addEventListener("abort", () => { handle && handle.abort(); fail(new Error("已取消")); }); } catch { }
  }

  const processObj = (j: any) => {
    lastActivity = Date.now();
    if (!j) return;
    if (j.error) {
      const m = typeof j.error === "string" ? j.error : (j.error.message || JSON.stringify(j.error));
      fail(new Error("API 错误：" + m)); return;
    }
    if (j.usage) out.usage = j.usage;
    if (j.id) out.responseId = j.id;
    const type = String(j.type || "");
    if (type === "response.output_text.delta") {
      if (typeof j.delta === "string") { out.text += j.delta; cb.onDelta?.(j.delta, ""); }
    } else if (type === "response.reasoning_text.delta" || type === "response.reasoning_summary_text.delta") {
      if (typeof j.delta === "string") { out.reasoning += j.delta; cb.onDelta?.("", j.delta); }
    } else if (type === "response.output_item.added") {
      const item = j.item;
      if (item && item.type === "function_call") {
        out.toolCalls.push({ id: item.call_id || item.id || ("tc_" + Date.now()), name: item.name, arguments: item.arguments || "" });
      }
    } else if (type === "response.function_call_arguments.delta") {
      const last = out.toolCalls[out.toolCalls.length - 1];
      if (last && typeof j.delta === "string") last.arguments += j.delta;
    } else if (type === "response.completed") {
      const r = j.response || {};
      if (r.usage) out.usage = r.usage;
      if (!out.text && Array.isArray(r.output)) {
        for (const item of r.output) {
          if (item.type === "message" && Array.isArray(item.content)) {
            for (const c of item.content) {
              if (c.type === "output_text" && typeof c.text === "string") { out.text += c.text; cb.onDelta?.(c.text, ""); }
              for (const a of c.annotations || []) if (a.url) out.sources!.push({ title: a.title || a.url, url: a.url });
            }
          }
        }
      }
      finish(); return;
    }
    if (type === "content_block_start" && j.content_block && j.content_block.type === "tool_use") {
      const b = j.content_block;
      out.toolCalls.push({ id: b.id || ("tc_" + Date.now()), name: b.name, arguments: b.input && Object.keys(b.input).length ? JSON.stringify(b.input) : "" });
    } else if (type === "content_block_delta" && j.delta) {
      const d = j.delta;
      if (d.type === "text_delta" && d.text) { out.text += d.text; cb.onDelta?.(d.text, ""); }
      else if (d.type === "thinking_delta" && d.thinking) { out.reasoning += d.thinking; cb.onDelta?.("", d.thinking); }
      else if (d.type === "input_json_delta" && d.partial_json) {
        const last = out.toolCalls[out.toolCalls.length - 1];
        if (last) last.arguments += d.partial_json;
      }
    } else if (type === "message_stop") { finish(); return; }
    if (Array.isArray(j.choices) && j.choices.length) {
      const ch = j.choices[0];
      if (ch.message && !out.text && !ch.delta) {
        if (ch.message.content) { out.text += ch.message.content; cb.onDelta?.(ch.message.content, ""); }
      }
      const delta = ch.delta || {};
      if (typeof delta.content === "string" && delta.content) { out.text += delta.content; cb.onDelta?.(delta.content, ""); }
      if (typeof delta.reasoning_content === "string" && delta.reasoning_content) { out.reasoning += delta.reasoning_content; cb.onDelta?.("", delta.reasoning_content); }
      if (Array.isArray(delta.tool_calls)) {
        for (const tc of delta.tool_calls) {
          const idx = Number(tc.index || 0);
          while (out.toolCalls.length <= idx) out.toolCalls.push({ id: "", name: "", arguments: "" });
          const cur = out.toolCalls[idx];
          if (tc.id) cur.id = tc.id;
          if (tc.function?.name) cur.name += tc.function.name;
          if (tc.function?.arguments) cur.arguments += tc.function.arguments;
        }
      }
    }
  };

  const TD = (globalThis as any).TextDecoder;
  const decoder = TD ? new TD("utf-8") : null;
  let buf = "";

  const consumeLine = (line: string) => {
    const t = line.replace(/\r$/, "").trim();
    if (!t || t.startsWith(":")) return;
    if (t.startsWith("event:")) return;
    if (!t.startsWith("data:")) return;
    const data = t.slice(5).trim();
    if (data === "[DONE]") { finish(); return; }
    try { processObj(JSON.parse(data)); } catch { /* ignore */ }
  };

  const feedText = (text: string, flush = false) => {
    buf += text;
    let idx = 0;
    while (idx < buf.length) {
      const nl = buf.indexOf("\n", idx);
      if (nl < 0) break;
      const line = buf.slice(idx, nl);
      idx = nl + 1;
      consumeLine(line);
      if (done) break;
    }
    buf = done ? "" : buf.slice(idx);
    if (flush && buf.trim()) { consumeLine(buf); buf = ""; }
  };

  let handle: any = null;
  const useStream = req.body.stream !== false;
  if (!useStream) {
    httpPost(req.url, req.body, { headers: req.headers, timeout: (p.meta?.timeoutSeconds || 600) * 1000 })
      .then((res) => {
        openedOk = res.status >= 200 && res.status < 300;
        httpStatus = res.status;
        let raw: any = (res as any).data ?? (res as any).body;
        if (typeof raw === "string") {
          try { raw = JSON.parse(raw); } catch { rawErrBody = raw; }
        }
        if (!openedOk) {
          rawErrBody = typeof raw === "string" ? raw : JSON.stringify(raw);
          fail(extractHttpErr(res.status, rawErrBody)); return;
        }
        processObj(raw);
        finish();
      })
      .catch((e) => fail(e instanceof Error ? e : new Error(String(e))));
    return;
  }

  handle = httpStream({
    url: req.url, method: "POST", headers: req.headers, body: JSON.stringify(req.body),
    timeout: (p.meta?.timeoutSeconds || 600) * 1000, binary: true,
  }, {
    onHeaders: (status) => {
      httpStatus = status;
      openedOk = status >= 200 && status < 300;
      if (!openedOk) lastActivity = Date.now();
    },
    onChunk: (chunk) => {
      if (done) return;
      lastActivity = Date.now();
      let text = "";
      if (typeof chunk === "string") text = chunk;
      else if (decoder) text = decoder.decode(chunk, { stream: true });
      else {
        const bytes = new Uint8Array(chunk);
        for (let i = 0; i < bytes.length; i++) text += String.fromCharCode(bytes[i]);
      }
      if (!openedOk) rawErrBody = (rawErrBody + text).slice(0, 4000);
      else feedText(text);
    },
    onComplete: () => {
      if (!done) { if (openedOk) feedText("", true); finish(); }
    },
    onError: (errObj) => {
      const msg = errObj?.error || `HTTP ${httpStatus || errObj?.status || 0} 网络错误`;
      fail(new Error(String(msg)));
    },
  });
}

function extractHttpErr(status: number, body: string): Error {
  try {
    const j = JSON.parse(body || "{}");
    const msg = j.error?.message || j.message || j.error;
    if (msg) return new Error(`HTTP ${status}：${String(msg).slice(0, 240)}`);
  } catch { }
  return new Error(`HTTP ${status}${body ? "：" + body.slice(0, 160) : " 请求失败"}`);
}

export async function listModels(p: Provider): Promise<string[]> {
  const base = apiRoot(p);
  const headers: Record<string, string> = { Authorization: "Bearer " + p.apiKey };
  if (p.api === "anthropic") { headers["x-api-key"] = p.apiKey; headers["anthropic-version"] = "2023-06-01"; }
  const res = await httpGet<any>(base + "/models", { headers, timeout: 20000 });
  let raw: any = res.data;
  if (typeof raw === "string") { try { raw = JSON.parse(raw); } catch { raw = null; } }
  const data: any[] = Array.isArray(raw) ? raw : Array.isArray(raw?.data) ? raw.data : [];
  return data.map((m: any) => String(m.id || m.name || "")).filter(Boolean);
}

export interface BalanceInfo { vendor: string; items: string[]; time: number; error?: string }
export async function queryBalance(p: Provider): Promise<BalanceInfo> {
  const vendor = p.meta?.balanceVendor || "";
  if (!vendor) return { vendor, items: ["未启用余额查询"], time: Date.now() };
  const base = stripEndpoint(p.baseUrl).replace(/\/v1$/, "");
  const headers = { Authorization: "Bearer " + p.apiKey };
  const urls: Record<string, { path: string; parse: (j: any) => string[] }> = {
    deepseek: {
      path: "/user/balance",
      parse: (j) => (j.balance_infos || []).map((b: any) => `${b.currency || "CNY"} 总余额 ${b.total_balance}（赠送 ${b.granted_balance} / 充值 ${b.topped_up_balance}）`),
    },
    kimi: {
      path: "/v1/users/me/balance",
      parse: (j) => { const d = j.data || {}; return [`可用余额 ${d.available_balance ?? d.balance ?? "?"} CNY（现金 ${d.cash_balance ?? "?"} / 代金券 ${d.voucher_balance ?? "?"}）`]; },
    },
    siliconflow: {
      path: "/v1/user/info",
      parse: (j) => { const d = j.data || {}; return [`总余额 ${d.totalBalance ?? d.balance ?? "?"} CNY（充值 ${d.chargeBalance ?? "?"} / 赠送 ${d.balance ?? "?"}）`]; },
    },
    "302ai": {
      path: "/dashboard/balance",
      parse: (j) => [`账户余额 ${j.balance ?? (j.data && j.data.balance) ?? "?"}（平台单位）`],
    },
  };
  const cfg = urls[vendor];
  if (!cfg) return { vendor, items: ["未知厂商"], time: Date.now() };
  try {
    const res = await httpGet(cfg.path.startsWith("/v1/") ? stripEndpoint(p.baseUrl) + cfg.path.slice(3) : base + cfg.path, { headers, timeout: 15000 });
    let j: any = res.data;
    if (typeof j === "string") j = JSON.parse(j);
    return { vendor, items: cfg.parse(j), time: Date.now() };
  } catch (e: any) {
    return { vendor, items: [], time: Date.now(), error: e?.message || "查询失败" };
  }
}

export async function generateImage(
  baseUrl: string, apiKey: string, model: string, prompt: string, size: string
): Promise<string> {
  const base = stripEndpoint(baseUrl);
  const res = await httpPost(base + "/images/generations", { model, prompt, n: 1, size, response_format: "b64_json" }, {
    headers: { Authorization: "Bearer " + apiKey }, timeout: 120000,
  });
  let j: any = res.data;
  if (typeof j === "string") j = JSON.parse(j);
  const d0 = j.data && j.data[0];
  if (!d0) throw new Error("未返回图片数据");
  if (d0.b64_json) return "data:image/png;base64," + d0.b64_json;
  if (d0.url) return d0.url;
  throw new Error("图片格式不支持");
}
