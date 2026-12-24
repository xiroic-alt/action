import { MdBlock } from "@openfalcon/ui";
// 面向 Strip-CSS 的轻量 Markdown 解析器：输出可渲染的块数组
export interface MdBlock {
  kind: "h1" | "h2" | "h3" | "p" | "code" | "quote" | "ul" | "table" | "hr" | "math";
  text?: string;
  lang?: string;
  items?: string[];
  headers?: string[];
  rows?: string[][];
}

function inlineClean(s: string): string {
  // 保留可读文本，去掉图片/链接修饰（图片链接单独保留 URL）
  return s
    .replace(/!\[([^\]]*)\]\(([^)]+)\)/g, "[$1]")
    .replace(/\[([^\]]+)\]\(([^)]+)\)/g, "$1")
    .replace(/\*\*([^*]+)\*\*/g, "$1")
    .replace(/`([^`]+)`/g, "$1")
    .replace(/<br\s*\/?>/g, "\n");
}

export function parseMarkdown(md: string): MdBlock[] {
  const out: MdBlock[] = [];
  const lines = String(md || "").replace(/\r\n/g, "\n").split("\n");
  let i = 0;
  let para: string[] = [];
  const flush = () => {
    if (para.length) {
      const text = para.join(" ").trim();
      if (text) out.push({ kind: "p", text });
      para = [];
    }
  };
  while (i < lines.length) {
    const line = lines[i];
    const trimmed = line.trim();
    if (!trimmed) { flush(); i++; continue; }
    if (trimmed.startsWith("```")) {
      flush();
      const lang = trimmed.slice(3).trim();
      const buf: string[] = [];
      i++;
      while (i < lines.length && !lines[i].trim().startsWith("```")) { buf.push(lines[i]); i++; }
      i++;
      out.push({ kind: "code", lang, text: buf.join("\n") });
      continue;
    }
    if (trimmed.startsWith("$$")) {
      flush();
      if (trimmed.length > 4 && trimmed.endsWith("$$")) { out.push({ kind: "math", text: trimmed.slice(2, -2).trim() }); i++; continue; }
      const buf: string[] = [];
      const rest = trimmed.slice(2);
      if (rest) buf.push(rest);
      i++;
      while (i < lines.length && !lines[i].includes("$$")) { buf.push(lines[i]); i++; }
      if (i < lines.length) {
        const endPart = lines[i].slice(0, lines[i].indexOf("$$")).trim();
        if (endPart) buf.push(endPart);
        i++;
      }
      out.push({ kind: "math", text: buf.join(" ") });
      continue;
    }
    if (/^\|.*\|/.test(trimmed) && i + 1 < lines.length && /^\|?[\s:-]+\|/.test(lines[i + 1].trim())) {
      flush();
      const parseRow = (s: string) => s.trim().replace(/^\||\|$/g, "").split("|").map((c) => inlineClean(c.trim()));
      const headers = parseRow(trimmed);
      i += 2;
      const rows: string[][] = [];
      while (i < lines.length && /^\|.*\|/.test(lines[i].trim())) {
        rows.push(parseRow(lines[i])); i++;
      }
      out.push({ kind: "table", headers, rows });
      continue;
    }
    const h = /^(#{1,3})\s+(.*)$/.exec(trimmed);
    if (h) {
      flush();
      const level = h[1].length;
      out.push({ kind: level === 1 ? "h1" : level === 2 ? "h2" : "h3", text: inlineClean(h[2]) });
      i++;
      continue;
    }
    if (trimmed.startsWith(">")) {
      flush();
      out.push({ kind: "quote", text: inlineClean(trimmed.replace(/^>\s?/, "")) });
      i++;
      continue;
    }
    if (/^([-*_]\s*){3,}$/.test(trimmed)) {
      flush(); out.push({ kind: "hr" }); i++; continue;
    }
    if (/^([-*+]|\d+\.)\s+/.test(trimmed)) {
      flush();
      const items: string[] = [];
      while (i < lines.length && /^([-*+]|\d+\.)\s+/.test(lines[i].trim())) {
        items.push(inlineClean(lines[i].trim().replace(/^([-*+]|\d+\.)\s+/, "")));
        i++;
      }
      out.push({ kind: "ul", items });
      continue;
    }
    para.push(inlineClean(trimmed));
    i++;
  }
  flush();
  return out;
}

export interface InlineSpan { text: string; bold?: boolean; code?: boolean }
export function inlineSpans(s: string): InlineSpan[] {
  const spans: InlineSpan[] = [];
  const re = /(\*\*[^*]+\*\*|`[^`]+`)/g;
  let last = 0, m: RegExpExecArray | null;
  while ((m = re.exec(s)) !== null) {
    if (m.index > last) spans.push({ text: s.slice(last, m.index) });
    const tok = m[0];
    if (tok.startsWith("**")) spans.push({ text: tok.slice(2, -2), bold: true });
    else spans.push({ text: tok.slice(1, -1), code: true });
    last = m.index + tok.length;
  }
  if (last < s.length) spans.push({ text: s.slice(last) });
  return spans;
}
