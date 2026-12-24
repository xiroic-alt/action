import raw from "./catalog-data.json";
interface Rule {
  id: string; pattern: string; priority: number;
  ctx: number; reasoning: boolean; images: boolean;
  profiles: Record<string, any>;
}
const rules = (raw as any).rules as Rule[];

export interface ModelFacts {
  contextTokens: number; reasoning: boolean; images: boolean;
  efforts: string[]; disableSupported: boolean; summary: boolean; wire: string;
}
export function matchModelFacts(modelId: string, api: "chat" | "responses" | "anthropic"): ModelFacts | null {
  const lower = modelId.toLowerCase();
  let best: Rule | null = null;
  for (const r of rules) {
    if (!r.pattern) continue;
    let ok = false;
    try { ok = new RegExp(r.pattern, "i").test(lower); } catch { ok = false; }
    if (ok && (!best || r.priority >= best.priority)) best = r;
  }
  if (!best) return null;
  const prof = best.profiles[api] || best.profiles.chat || {};
  const efforts: string[] = [];
  if (prof.levels) for (const k of ["low", "medium", "high", "xhigh", "max", "minimal", "none"]) if (prof.levels[k] !== undefined) efforts.push(k);
  return {
    contextTokens: best.ctx || 16384,
    reasoning: best.reasoning || efforts.length > 0,
    images: best.images,
    efforts: efforts.length ? efforts : ["low", "medium", "high"],
    disableSupported: Boolean(prof.disable),
    summary: prof.summary !== undefined ? Boolean(prof.summary) : false,
    wire: String(prof.wire || "standard"),
  };
}
