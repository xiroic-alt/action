import { fetchSSE, httpGet } from "@openfalcon/sdk";
import type { Provider } from "./store";

function rootUrl(p: Provider): string {
  let root = (p.baseUrl || "").trim();
  while (root.endsWith("/")) root = root.slice(0, -1);
  if (!root) throw new Error("请先配置 Provider 的 Base URL");
  for (const suffix of ["/chat/completions", "/responses"]) {
    if (root.endsWith(suffix)) root = root.slice(0, -suffix.length);
  }
  return root;
}

export function buildRequest(
  p: Provider,
  history: { role: string; text: string }[],
  opts: { effort?: string; systemPrompt?: string; webSearch?: boolean }
): { url: string; body: Record<string, unknown>; headers: Record<string, string> } {
  const base = rootUrl(p);
  const headers: Record<string, string> = {
    "Content-Type": "application/json",
    Accept: "text/event-stream",
    Authorization: "Bearer " + p.apiKey,
  };
  if (p.api === "responses") {
    const input: any[] = [];
    if (opts.systemPrompt) input.push({ role: "system", content: [{ type: "input_text", text: opts.systemPrompt }] });
    for (const m of history) input.push({ role: m.role, content: [{ type: "input_text", text: m.text }] });
    const body: Record<string, unknown> = { model: p.activeModel, stream: true, store: false, input };
    if (opts.effort) body.reasoning = { effort: opts.effort, summary: "auto" };
    else body.reasoning = { summary: "auto" };
    if (opts.webSearch) body.tools = [{ type: "web_search" }];
    return { url: base + "/responses", body, headers };
  }
  const messages: any[] = [];
  if (opts.systemPrompt) messages.push({ role: "system", content: opts.systemPrompt });
  for (const m of history) messages.push({ role: m.role, content: m.text });
  const body: Record<string, unknown> = {
    model: p.activeModel, stream: true,
    stream_options: { include_usage: true },
    messages,
  };
  if (opts.effort) body.reasoning_effort = opts.effort;
  if (opts.webSearch) body.web_search_options = {};
  return { url: base + "/chat/completions", body, headers };
}

export interface StreamCallbacks {
  onText: (delta: string) => void;
  onReasoning?: (delta: string) => void;
  onDone: () => void;
  onError: (err: Error) => void;
}

export function streamChat(
  p: Provider,
  history: { role: string; text: string }[],
  opts: { effort?: string; systemPrompt?: string; webSearch?: boolean; signal?: any },
  cb: StreamCallbacks
): void {
  const req = buildRequest(p, history, opts);
  let done = false;
  let gotText = false;
  const finish = () => {
    if (done) return;
    done = true;
    cb.onDone();
  };
  const fail = (err: Error) => {
    if (done) return;
    done = true;
    cb.onError(err);
  };

  fetchSSE({
    url: req.url,
    method: "POST",
    headers: req.headers,
    body: req.body,
    timeout: 600000,
    signal: opts.signal,
    onOpen: (status) => {
      if (status < 200 || status >= 300) fail(new Error("HTTP " + status + " 请求失败"));
    },
    onEvent: (ev) => {
      if (done || !ev.data) return;
      let j: any;
      try { j = JSON.parse(ev.data); } catch { return; }
      if (j.error) {
        const msg = typeof j.error.message === "string" ? j.error.message : JSON.stringify(j.error);
        fail(new Error("API 错误: " + msg));
        return;
      }
      const type = String(j.type || ev.event || "");
      if (type === "response.output_text.delta") {
        if (typeof j.delta === "string") { gotText = true; cb.onText(j.delta); }
      } else if (type === "response.reasoning_text.delta" || type === "response.reasoning_summary_text.delta") {
        if (typeof j.delta === "string") cb.onReasoning?.(j.delta);
      } else if (type === "response.completed") {
        if (!gotText) {
          const out = j.response?.output;
          if (Array.isArray(out)) {
            for (const item of out) {
              if (item && item.type === "message" && Array.isArray(item.content)) {
                for (const c of item.content) {
                  if (c && c.type === "output_text" && typeof c.text === "string") cb.onText(c.text);
                }
              }
            }
          }
        }
        finish();
      } else if (Array.isArray(j.choices) && j.choices.length > 0) {
        const delta = j.choices[0].delta || {};
        if (typeof delta.content === "string" && delta.content) { gotText = true; cb.onText(delta.content); }
        if (typeof delta.reasoning_content === "string") cb.onReasoning?.(delta.reasoning_content);
        if (j.choices[0].finish_reason) finish();
      }
    },
    onDone: finish,
    onError: fail,
  }).catch((err) => fail(err instanceof Error ? err : new Error(String(err))));
}

export async function listModels(p: Provider): Promise<string[]> {
  const base = rootUrl(p);
  const res = await httpGet<any>(base + "/models", {
    headers: { Authorization: "Bearer " + p.apiKey },
    responseType: "json",
    timeout: 20000,
  } as any);
  let raw: any = res.data;
  if (typeof raw === "string") {
    try { raw = JSON.parse(raw); } catch { raw = null; }
  }
  const data: any[] = Array.isArray(raw) ? raw : Array.isArray(raw?.data) ? raw.data : [];
  return data.map((m: any) => String(m.id || m.name || "")).filter(Boolean);
}
