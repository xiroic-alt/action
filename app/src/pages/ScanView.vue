<template>
  <div class="scanRoot" :style="tBg">
    <div class="header" :style="{ backgroundColor: t.bg, borderColor: t.border }">
      <div class="iconBtn" :style="tCard" @click="stopAndBack"><text class="iconText" :style="tText">‹</text></div>
      <text class="title" :style="tText">{{ title }}</text>
      <text class="statusTxt" :style="tSub">{{ (queued ? '已选 ' + queued + ' 张  ·  ' : '') + statusLabel }}</text>
      <template v-if="imagePath">
        <text class="hdrBtn" :style="{ backgroundColor: t.accentSoft, color: t.accent }" @click="saveToAlbum">保存</text>
        <text class="hdrBtn" :style="{ backgroundColor: t.accentSoft, color: t.accent }" @click="appendImage">＋ 再扫一张</text>
        <text class="hdrBtn" :style="{ backgroundColor: t.accentSoft, color: t.accent }" style="color:#FFFFFF;background-color:#514CC4;" @click="useImage">用图</text>
        <text class="hdrBtn" :style="{ backgroundColor: t.accentSoft, color: t.accent }" @click="discardImage">重扫</text>
      </template>
      <template v-else>
        <text class="hdrBtn" :style="{ backgroundColor: t.accentSoft, color: t.accent }" @click="startWorker">{{ ready ? '已就绪' : '准备' }}</text>
        <text class="hdrBtn" :style="{ backgroundColor: t.accentSoft, color: t.accent }" @click="disarm">取消</text>
        <text class="hdrBtn" :style="{ backgroundColor: t.accentSoft, color: t.accent }" @click="useOcrMode = true">OCR</text>
      </template>
    </div>

    <!-- 扫描预览/结果显示区 -->
    <div class="body">
      <div v-if="!imagePath" class="previewBox" :style="{ backgroundColor: t.surface, borderColor: t.border }">
        <image v-if="previewSrc" :src="previewSrc" style="width: 928px; height: 188px;" resize="contain" />
        <div v-if="!previewSrc" class="hintBox">
          <text class="hintTitle" :style="tText">{{ statusText }}</text>
          <text class="hintSub" :style="tSub">多张拼图：每行扫完点「再扫一张」，最后点「用图」回到聊天页拼图</text>
        </div>
      </div>
      <div v-else class="resultBox" :style="{ backgroundColor: t.surface, borderColor: t.border }" @click="zoomed = !zoomed">
        <image :src="fileSrc(imagePath)" :style="zoomed ? {width:'936px',height:'204px'} : {width:'936px',height:'166px'}" resize="contain" />
      </div>
    </div>

    <!-- 笔尖 OCR 连续文字模式浮层 -->
    <div v-if="useOcrMode" class="ocrOverlay" :style="{ backgroundColor: t.scrim }">
      <div class="ocrCard" :style="{ backgroundColor: t.surface, borderColor: t.border }">
        <text class="ocrTitle" :style="tText">笔尖 OCR 文字模式</text>
        <text class="hintSub" :style="tSub">笔头靠近纸面划动即可识别文字（受系统输入法状态影响）。</text>
        <div class="inputBox" :style="{ backgroundColor: t.card }" @click="editOcrText"><text class="inputText" :style="tText">{{ ocrText || '识别结果会显示在这里，可编辑后插入聊天' }}</text></div>
        <div class="btnRow">
          <div class="pillBtn" :style="tCard" @click="multiline = !multiline"><text class="pillBtnText" :style="tText">{{ multiline ? '多行' : '单行' }}</text></div>
          <div class="pillBtn" :style="tCard" @click="startOcrListen"><text class="pillBtnText" :style="tText">开始监听</text></div>
          <div class="pillBtn" :style="primary" @click="useOcrText"><text class="pillBtnText" :style="{ color: t.onAccent }">插入到输入框</text></div>
          <div class="pillBtn" :style="tCard" @click="stopOcr"><text class="pillBtnText" :style="tText">关闭</text></div>
        </div>
      </div>
    </div>
  </div>
</template>


<script lang="ts">

import { saveScan } from "../lib/collage";
import { themeMixin } from "../lib/theme";
import { toast, onScanResult, recognizeImageFile } from "@openfalcon/sdk";
import { openIme } from "@openfalcon/sdk";

function b64GrayToPngDataUrl(w: number, h: number, gray: Uint8Array): string {
  // 构造最小 PNG（灰度 8-bit + zlib 不压缩块 + CRC32）
  const crcTable = new Uint32Array(256);
  for (let n = 0; n < 256; n++) {
    let c = n;
    for (let k = 0; k < 8; k++) c = (c & 1) ? (0xedb88320 ^ (c >>> 1)) : (c >>> 1);
    crcTable[n] = c >>> 0;
  }
  const crc32 = (buf: Uint8Array) => {
    let c = 0xffffffff;
    for (let i = 0; i < buf.length; i++) c = crcTable[(c ^ buf[i]) & 0xff] ^ (c >>> 8);
    return (c ^ 0xffffffff) >>> 0;
  };
  const u32be = (arr: number[], v: number) => { arr.push((v >>> 24) & 255, (v >>> 16) & 255, (v >>> 8) & 255, v & 255); };
  const raw = new Uint8Array((w + 1) * h);
  for (let y = 0; y < h; y++) { raw[y * (w + 1)] = 0; raw.set(gray.subarray(y * w, (y + 1) * w), y * (w + 1) + 1); }
  // zlib stream with stored blocks
  const blocks: number[] = [0x78, 0x01];
  let pos = 0;
  while (pos < raw.length) {
    const len = Math.min(65535, raw.length - pos);
    const fin = pos + len >= raw.length ? 1 : 0;
    blocks.push(fin, len & 255, (len >>> 8) & 255, (~len) & 255, ((~len) >>> 8) & 255);
    for (let i = 0; i < len; i++) blocks.push(raw[pos + i]);
    pos += len;
  }
  // adler32
  let a = 1, b = 0;
  for (let i = 0; i < raw.length; i++) { a = (a + raw[i]) % 65521; b = (b + a) % 65521; }
  u32be(blocks, ((b << 16) | a) >>> 0);
  const chunk = (type: string, data: number[]) => {
    const out: number[] = []; u32be(out, data.length);
    const td: number[] = [];
    for (let i = 0; i < 4; i++) td.push(type.charCodeAt(i));
    out.push(...td, ...data);
    u32be(out, crc32(new Uint8Array(td.concat(data))));
    return out;
  };
  const ihdr: number[] = []; u32be(ihdr, w); u32be(ihdr, h); ihdr.push(8, 0, 0, 0, 0);
  const png: number[] = [137, 80, 78, 71, 13, 10, 26, 10, ...chunk("IHDR", ihdr), ...chunk("IDAT", blocks), ...chunk("IEND", [])];
  let bin = "";
  for (let i = 0; i < png.length; i++) bin += String.fromCharCode(png[i]);
  // base64 编码字节
  const chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=";
  let b64 = "";
  const bytes = new Uint8Array(png);
  for (let i = 0; i < bytes.length; i += 3) {
    const a = bytes[i], b2 = i + 1 < bytes.length ? bytes[i + 1] : 0, c = i + 2 < bytes.length ? bytes[i + 2] : 0;
    b64 += chars[a >> 2] + chars[((a & 3) << 4) | (b2 >> 4)] + (i + 1 < bytes.length ? chars[((b2 & 15) << 2) | (c >> 6)] : "=") + (i + 2 < bytes.length ? chars[c & 63] : "=");
  }
  void bin;
  return "data:image/png;base64," + b64;
}

function decodeB64(s: string): Uint8Array {
  const chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  const clean = s.replace(/=+$/, "");
  const out: number[] = [];
  let buf = 0, bits = 0;
  for (let i = 0; i < clean.length; i++) {
    const v = chars.indexOf(clean[i]);
    if (v < 0) continue;
    buf = (buf << 6) | v; bits += 6;
    if (bits >= 8) { bits -= 8; out.push((buf >> bits) & 0xff); }
  }
  return new Uint8Array(out);
}

export default {
  name: "ScanView",
  components: {},
  mixins: [themeMixin],
  props: { queued: {type:Number, default:0}, theme: { type: String, default: "light" } },
  data() {
    return {
      mod: null as any, ready: false, statusLabel: "未连接", statusText: "正在初始化扫描引擎…",
      previewSrc: "", previewW: 0, previewH: 0, imagePath: "", generation: 1, zoomed: false,
      timer: null as any, previewTimer: null as any,
      useOcrMode: false, ocrText: "", multiline: false, offScan: null as null | (() => void),
      mountTime: Date.now(),
      sessionStart: Date.now(),
      scanGen: 1, outputDir: "/tmp/penchat-of-scan",
    };
  },
  computed: {
    title(): string { return this.useOcrMode ? "笔尖文字扫描" : "划扫拼接成图"; },
    dark(): boolean { return this.theme === "dark"; },
  },
  mounted() {
    (this as any).scanEpoch = ((globalThis as any).__ofScanEpoch || 0) + 1;
    (globalThis as any).__ofScanEpoch = (this as any).scanEpoch;
    try {
      const req = (globalThis as any).require;
      this.mod = req ? req("penchatscan") : null;
      if (!this.mod || typeof this.mod.start !== "function") {
        this.statusText = "原生扫描插件未加载（penchatscan 模块不可用）";
        this.statusLabel = "无插件";
        return;
      }
      this.multiline = false;
      this.startWorker();
    } catch (e: any) {
      this.statusText = "加载扫描模块异常：" + (e?.message || e);
    }
  },
  beforeDestroy() { this.cleanup(); },
  methods: {
    startPolling() {
      const self = this as any;
      if (self.timer) clearInterval(self.timer);
      if (self.previewTimer) clearInterval(self.previewTimer);
      self.timer = setInterval(self.pollEvents, 120);
      self.previewTimer = setInterval(self.pullPreview, 280);
    },
    fileSrc(p: string): string { return p.startsWith("/") ? "file://" + p : p; },
    startWorker() {
      const self = this as any;
      if (!self.mod) return;
      try {
        // 使用 OpenFalcon data:// 对应的物理目录作为输出目录，方便 native 直接写
        self.stopWorkerOnly();
        self.outputDir = "/tmp/penchat-of-scan";
        self.sessionStart = Date.now();
        self.mod.start(self.outputDir, "");
        self.ready = false; self.imagePath = "";
        self.statusText = "正在准备扫描器…";
        self.statusLabel = "启动中";
        self.startPolling();
      } catch (e: any) {
        self.statusText = "启动扫描引擎失败：" + (e?.message || e);
      }
    },
    // 自动测试入口：从目录回放 PGM 帧序列，不需要人工划扫
    startReplay(dir: string) {
      const self = this as any;
      if (!self.mod) return;
      try {
        self.stopWorkerOnly();
        self.outputDir = "/tmp/penchat-of-scan";
        self.sessionStart = Date.now();
        self.mod.start(self.outputDir, "", dir);
        self.ready = false; self.imagePath = "";
        self.statusText = "自动回放测试中，请稍候…";
        self.statusLabel = "回放中";
        self.startPolling();
      } catch (e: any) {
        self.statusText = "回放启动失败：" + (e?.message || e);
      }
    },
    pullPreview() {
      const self = this as any;
      if (self.imagePath || !self.mod) return;
      try {
        const raw = self.mod.preview();
        if (!raw) return;
        const j = typeof raw === "string" ? JSON.parse(raw) : raw;
        if (!j || !j.w || !j.h || !j.b64) return;
        const gray = decodeB64(j.b64);
        self.previewSrc = b64GrayToPngDataUrl(j.w, j.h, gray);
      } catch { /* ignore */ }
    },
    pollEvents() {
      const self = this as any;
      if (!self.mod) return;
      let raw: any, res: any;
      try {
        raw = self.mod.poll();
        if (!raw) return;
        res = typeof raw === "string" ? JSON.parse(raw) : raw;
      } catch (e) { return; }
      self.generation = res.generation || self.generation;
      self.scanGen = self.generation;
      if (res.status === "ready") {
        if (!self.imagePath) {
          self.ready = true;
          if (self.statusLabel !== "正在扫描…" && self.statusLabel !== "拼接中…") {
            self.statusLabel = "就绪";
            self.statusText = "按下笔尖划扫，抬笔成图";
          }
        }
      }
      for (const s of (res.events || [])) {
        let ev: any;
        try {
          if (!s) continue;
          ev = typeof s === "string" ? JSON.parse(s) : s;
        } catch { continue; }
        if (!ev || typeof ev !== "object") continue;
        if (ev.type === "started") {
          self.statusLabel = "正在扫描…";
          self.statusText = "正在采集纸面画面，请保持匀速划动…";
        }
        else if (ev.type === "progress") {
          const c = ev.counts || {};
          const fps = ev.adaptive_fps ? (" · " + ev.adaptive_fps + "fps") : " · 最高帧率";
          const spd = ev.adaptive_speed ? (" · 笔速 " + ev.adaptive_speed) : "";
          self.statusLabel = "已接收 " + (c.received || 0) + " 帧" + fps + spd;
        }
        else if (ev.type === "preparing") self.statusText = "正在准备模型与摄像头…";
        else if (ev.type === "warming") self.statusText = "模型预热中…";
        else if (ev.type === "capturing") { self.statusLabel = "正在扫描…"; self.statusText = "采集中，请平稳划动笔尖…"; }
        else if (ev.type === "processing") { self.statusLabel = "拼接中…"; self.statusText = "正在拼接图像…"; }
        else if (ev.type === "finished") {
          self.statusLabel = "拼接完成";
          self.statusText = "正在生成审查图片…";
          if (self.mod && ev.scanId) {
            try { self.mod.command("prepare_review", "\"scanId\":" + ev.scanId); } catch { /* ignore */ }
          }
        }
        else if (ev.type === "prepared" || ev.type === "exported" || ev.type === "review_ready") {
          self.statusText = "扫描完成！已生成拼图（可点击使用加入聊天）";
          const p = ev.image?.path;
          if (p) { self.imagePath = p; self.statusLabel = "待审查"; self.statusText = "已生成扫描图"; self.pullPreviewStop(); }
        } else if (ev.type === "fatal") {
          self.statusLabel = "错误";
          self.statusText = "扫描引擎错误：" + (ev.error || "");
          toast(self.statusText);
        } else if (ev.type === "error") {
          toast("扫描错误：" + (ev.error || ev.reason || ""));
        } else if (ev.type === "released") {
          self.ready = false;
          self.statusLabel = "已释放";
        }
      }
      self.checkOutputDir();
    },
    pullPreviewStop() { if (this.previewTimer) { clearInterval(this.previewTimer); this.previewTimer = null; } },
    checkOutputDir() {
      const self = this as any;
      if (self.imagePath) return;
      try {
        const req = (globalThis as any).require;
        if (!req) return;
        const fs = req("fs");
        const files: string[] = fs.readdirSync(self.outputDir) || [];
        let best = "", bestT = 0;
        for (const f of files) {
          if (!/^scan_\d+_\d+_\d+\.png$/.test(f)) continue;
          const full = self.outputDir + "/" + f;
          let st: any = null;
          try { st = fs.statSync(full); } catch { continue; }
          const t = Number(st && (st.mtimeMs || st.mtime)) || 0;
          if (t > bestT) { bestT = t; best = full; }
        }
        // 只接受本次会话开始之后生成的文件，避免点“重新扫描”后被旧结果再次拉回待审查页
        if (best && bestT >= (self.sessionStart || self.mountTime || 0)) {
          self.imagePath = best;
          self.statusLabel = "待审查";
          self.statusText = "扫描完成！已生成拼图（可点击使用加入聊天）";
          self.pullPreviewStop();
        }
      } catch { /* ignore */ }
    },
    disarm() {
      if (this.mod) try { this.mod.command("disarm", ""); } catch { /* ignore */ }
      this.ready = false; this.statusLabel = "已取消"; this.statusText = "已释放笔头。重新扫描请点“准备就绪”。";
    },
    discardImage() {
      // 重新扫描：直接干净重启扫描器（避免 discard 命令等待导出线程导致卡顿/无响应）
      try { this.stopWorkerOnly(); } catch { /* ignore */ }
      this.imagePath = ""; this.previewSrc = ""; this.previewW = 0; this.previewH = 0;
      this.ready = false;
      this.statusLabel = "准备中";
      this.statusText = "正在重新准备扫描引擎…";
      this.startWorker();
    },
    extractScanId(p: string): number {
      const m = /scan_\d+_\d+_(\d+)\.png/.exec(p);
      return m ? Number(m[1]) : 1;
    },
    saveToAlbum() {
      if (!this.imagePath) return;
      try {
        const fs = (globalThis as any).require("fs");
        fs.mkdirSync("/userdisk/Pictures", { recursive: true });
        const dst = "/userdisk/Pictures/penchat_scan_" + Date.now() + ".png";
        fs.copyFileSync(this.imagePath, dst);
        toast("已保存到相册：" + dst);
      } catch (e: any) { toast("保存失败：" + (e?.message || e)); }
    },
    keepImage(more: boolean) {
      if (!this.imagePath) return;
      try {
        const fs = (globalThis as any).require('fs');
        const uri = saveScan(fs.readFileSync(this.imagePath, 'buffer'), 'scan');
        if (more) { this.$emit('append', uri); this.discardImage(); }
        else this.emitDone(uri);
      } catch (e: any) { toast('未加入：' + (e.message || e)); }
    },
    useImage() { this.keepImage(false); },
    appendImage() { this.keepImage(true); },
    async ocrExtract() {
      try {
        const r = await recognizeImageFile("file://" + this.imagePath, { singleLine: false });
        if (r && r.text) this.$emit("ocrText", r.text);
        toast("已识别图片文字");
      } catch (e: any) {
        toast("本地图片识别不可用：" + (e?.message || e));
      }
    },
    emitDone(uri: string) {
      this.stopWorkerOnly();
      this.$emit("done", uri);
    },
    stopWorkerOnly() {
      if (this.timer) { clearInterval(this.timer); this.timer = null; }
      this.pullPreviewStop();
      if (this.mod) try { this.mod.stop(); } catch { /* ignore */ }
    },
    stopAndBack() {
      this.stopWorkerOnly();
      this.$emit("close");
    },
    cleanup() {
      this.stopWorkerOnly();
      if (this.offScan) { this.offScan(); this.offScan = null; }
    },
    startOcrListen() {
      const self = this as any;
      if (self.offScan) self.offScan();
      self.offScan = onScanResult((ev) => {
        if (!ev || !ev.text) return;
        self.ocrText = self.multiline ? (self.ocrText ? self.ocrText + "\n" : "") + ev.text : ev.text;
      });
      toast("已开始监听笔尖 OCR，也可同时打开键盘扫描");
      openIme({ text: "", placeholder: "键盘内划扫也可识别", keyboardMode: "pinyin26" } as any).then((r) => {
        if (r && r.text) self.ocrText = self.ocrText ? self.ocrText + "\n" + r.text : r.text;
      }).catch(() => {});
    },
    async editOcrText() {
      try {
        const r = await openIme({ text: this.ocrText || "", placeholder: "识别结果可编辑", keyboardMode: "pinyin26" } as any);
        if (r && (r as any).text !== undefined) this.ocrText = (r as any).text;
      } catch { /* ignore */ }
    },
    stopOcr() { this.useOcrMode = false; if (this.offScan) { this.offScan(); this.offScan = null; } },
    useOcrText() { if (this.ocrText.trim()) this.$emit("ocrText", this.ocrText.trim()); this.stopOcr(); },
  },
};
</script>

<style>
.scanRoot { display: flex; flex-direction: column; width: 960px; height: 266px; background-color: #F7F3EB; position: relative; }
.header { flex-direction: row; align-items: center; height: 48px; padding: 0 10px; background-color: #F7F3EB; border-bottom-width: 1px; border-bottom-color: #E9E4DA; }
.iconBtn { width: 44px; height: 44px; border-radius: 22px; align-items: center; justify-content: center; background-color: #EFEAE0; }
.iconText { font-size: 24px; color: #2A251F; }
.title { font-size: 17px; font-weight: 700; color: #201B16; flex: 1; padding-left: 8px; }
.statusTxt { font-size: 13px; color: #2E7D32; margin-right: 6px; }
.hdrBtn { height: 42px; line-height: 42px; padding: 0 12px; margin-left: 4px; font-size: 14px; font-weight: 700; color: #5B57D6; text-align: center; background-color: #E5E3FB; border-radius: 18px; }
.body { flex: 1; align-items: center; justify-content: center; padding: 4px; }
.previewBox { width: 940px; height: 202px; background-color: #FFFDF9; border-radius: 18px; border-width: 1px; border-color: #E2DACB; align-items: center; justify-content: center; }
.resultBox { width: 940px; height: 208px; background-color: #FFFDF9; border-radius: 18px; border-width: 1px; border-color: #E2DACB; align-items: center; justify-content: center; }
.hintBox { align-items: center; padding: 8px; }
.hintTitle { font-size: 14px; color: #2A251F; text-align: center; }
.hintSub { font-size: 13px; color: #7A7267; margin-top: 6px; text-align: center; }
.bottomBar { margin-top: 2px; align-items: center; }
.btnRow { flex-direction: row; align-items: center; justify-content: center; gap: 8px; }
.pillBtn { height: 44px; padding: 0 18px; border-radius: 22px; background-color: #EFEAE0; align-items: center; justify-content: center; margin: 0 4px; }
.pillBtn.primary { background-color: #5B57D6; }
.pillBtnText { font-size: 14px; font-weight: 700; color: #3A342C; }
.pillBtnText.light { color: #FFFFFF; }
.ocrOverlay { position: absolute; left: 0; top: 0; width: 960px; height: 266px;  align-items: center; justify-content: center; }
.ocrCard { width: 780px; background-color: #FFFDF9; border-radius: 20px; padding: 14px; }
.ocrTitle { font-size: 18px; font-weight: 700; color: #201B16; }
.inputBox { height: 46px; border-radius: 23px; background-color: #F2EDE3; padding: 0 16px; justify-content: center; margin: 8px 0; }
.inputText { font-size: 14px; color: #4A443B; lines: 1; text-overflow: ellipsis; }
</style>

