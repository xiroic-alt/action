<template>
  <div class="scanRoot">
    <div class="header">
      <text class="backTxt" @click="stopAndBack">‹</text>
      <text class="title">{{ title }}</text>
      <text class="statusTxt">{{ statusLabel }}</text>
    </div>

    <!-- 扫描预览/结果显示区 -->
    <div class="body">
      <div v-if="!imagePath" class="previewBox">
        <canvas ref="previewCanvas" :width="previewW || 640" :height="previewH || 160" class="previewCanvas" v-show="previewW > 0" />
        <image v-if="!previewW && previewSrc" :src="previewSrc" style="width: 440px; height: 112px;" resize="contain" />
        <div v-if="!previewW && !previewSrc" class="hintBox">
          <text class="hintTitle">{{ statusText }}</text>
          <text class="hintSub">提示：右上角显示“就绪”后，用笔尖抵住纸面触发笔头键并匀速划动，抬起笔头自动拼接成图</text>
        </div>
      </div>
      <div v-else class="resultBox" @click="zoomed = !zoomed" title="点击切换缩放">
        <image :src="fileSrc(imagePath)" :style="zoomed ? { width: '440px', height: '125px' } : { width: '860px', height: '140px' }" resize="contain" />
      </div>

      <div class="bottomBar">
        <div v-if="!imagePath" class="btnRow">
          <MdButton :label="ready ? '已就绪（可按笔头扫）' : '准备就绪'" :variant="ready ? 'tonal' : 'filled'" @click="startWorker" />
          <MdButton label="取消本次" variant="outlined" @click="disarm" />
          <MdButton label="改用笔尖OCR文字" variant="outlined" @click="useOcrMode = true" />
        </div>
        <div v-else class="btnRow">
          <MdButton label="使用图片加入聊天" variant="filled" @click="useImage" />
          <MdButton label="保存到相册" variant="tonal" @click="saveToAlbum" />
          <MdButton label="提取图中文字(OCR)" variant="tonal" @click="ocrExtract" />
          <MdButton label="重新扫描" variant="outlined" @click="discardImage" />
          <MdButton label="取消返回" variant="text" @click="stopAndBack" />
        </div>
      </div>
    </div>

    <!-- 笔尖 OCR 连续文字模式浮层 -->
    <div v-if="useOcrMode" class="ocrOverlay">
      <div class="ocrCard">
        <text class="title">笔尖 OCR 文字模式</text>
        <text class="hintSub">笔头靠近纸面划动即可识别文字（受系统输入法状态影响）。</text>
        <MdTextField :value="ocrText" :multiline="true" placeholder="识别结果会显示在这里，可编辑后插入聊天" @input="ocrText = $event" />
        <div class="btnRow">
          <MdChip :label="multiline ? '多行' : '单行'" :selected="multiline" @click="multiline = !multiline" />
          <MdButton label="开始监听" variant="tonal" @click="startOcrListen" />
          <MdButton label="插入到输入框" variant="filled" @click="useOcrText" />
          <MdButton label="关闭" variant="outlined" @click="stopOcr" />
        </div>
      </div>
    </div>
  </div>
</template>

<script lang="ts">
import { MdButton, MdChip, MdTextField } from "@openfalcon/ui";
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
  components: { MdButton, MdChip, MdTextField },
  data() {
    return {
      mod: null as any, ready: false, statusLabel: "未连接", statusText: "正在初始化扫描引擎…",
      previewSrc: "", previewW: 0, previewH: 0, imagePath: "", generation: 1, zoomed: false,
      timer: null as any, previewTimer: null as any,
      useOcrMode: false, ocrText: "", multiline: false, offScan: null as null | (() => void),
      mountTime: Date.now(),
      scanGen: 1, outputDir: "/tmp/penchat-of-scan",
    };
  },
  computed: { title(): string { return this.useOcrMode ? "笔尖文字扫描" : "划扫拼接成图"; } },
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
        self.mod.start(self.outputDir, "");
        self.ready = false; self.imagePath = "";
        self.statusText = "引擎正在启动并加载拼接模型（首次约数秒），请稍候…";
        self.statusLabel = "启动中";
        self.startPolling();
      } catch (e: any) {
        self.statusText = "启动扫描引擎失败：" + (e?.message || e);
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
        self.previewW = j.w; self.previewH = j.h;
        const canvas = self.$refs.previewCanvas;
        if (canvas && canvas.getContext) {
          try {
            canvas.width = j.w; canvas.height = j.h;
            const ctx = canvas.getContext("2d");
            const img = ctx.createImageData(j.w, j.h);
            const d = img.data;
            for (let i = 0, p = 0; i < j.w * j.h; i++, p += 4) {
              const g = gray[i] || 0;
              d[p] = g; d[p + 1] = g; d[p + 2] = g; d[p + 3] = 255;
            }
            ctx.putImageData(img, 0, 0);
            if (ctx.flush) ctx.flush();
            return;
          } catch (e) { /* fall through to PNG data URL */ }
        }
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
            self.statusText = "模型已就绪：现在按住笔头扫描键在纸面划动即可";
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
          const fps = ev.adaptive_fps ? (" · " + ev.adaptive_fps + "fps") : "";
          const spd = ev.adaptive_speed ? (" · 笔速 " + ev.adaptive_speed) : "";
          self.statusLabel = "已接收 " + (c.received || 0) + " 帧" + fps + spd;
        }
        else if (ev.type === "preparing") self.statusText = "正在准备模型与摄像头…";
        else if (ev.type === "warming") self.statusText = "模型预热中…";
        else if (ev.type === "capturing") { self.statusLabel = "正在扫描…"; self.statusText = "采集中，请平稳划动笔尖…"; }
        else if (ev.type === "processing") { self.statusLabel = "拼接中…"; self.statusText = "正在拼接图像…"; }
        else if (ev.type === "finished") self.statusLabel = ev.usable === false ? "部分拼接" : "完成";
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
        if (best && bestT >= (self.mountTime || 0) - 2000) {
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
      if (this.mod && this.imagePath) {
        try { this.mod.command("discard", "\"scanId\":" + this.extractScanId(this.imagePath)); } catch { /* ignore */ }
      }
      this.imagePath = ""; this.ready = false;
      this.pullPreview();
      if (!this.previewTimer) this.previewTimer = setInterval(this.pullPreview, 280);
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
    useImage() {
      if (!this.imagePath) return;
      // 把 PNG 拷贝到 data:// 持久目录避免临时目录被清理
      const dst = "data://scans/scan_" + Date.now() + ".png";
      try {
        const req = (globalThis as any).require;
        const fs = req("fs");
        const bytes = fs.readFileSync(this.imagePath, "buffer");
        const { writeBytesSync } = require("@openfalcon/sdk");
        writeBytesSync(dst, bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes));
        this.emitDone(dst);
      } catch (e: any) {
        this.emitDone("file://" + this.imagePath);
      }
    },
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
    stopOcr() { this.useOcrMode = false; if (this.offScan) { this.offScan(); this.offScan = null; } },
    useOcrText() { if (this.ocrText.trim()) this.$emit("ocrText", this.ocrText.trim()); this.stopOcr(); },
  },
};
</script>

<style>
.scanRoot { display: flex; flex-direction: column; width: 960px; height: 266px; background-color: #000000; position: relative; }
.header { flex-direction: row; align-items: center; height: 44px; padding: 0 12px; border-bottom-width: 1px; border-bottom-color: #262626; }
.backTxt { font-size: 24px; color: #ffffff; width: 32px; }
.title { font-size: 16px; font-weight: 700; color: #ffffff; flex: 1; }
.statusTxt { font-size: 13px; color: #34d399; }
.body { flex: 1; align-items: center; justify-content: center; padding: 8px; }
.previewBox { width: 880px; height: 120px; background-color: #121216; border-radius: 12px; align-items: center; justify-content: center; }
.previewCanvas { width: 640px; height: 112px; }
.resultBox { width: 880px; height: 130px; background-color: #121216; border-radius: 12px; align-items: center; justify-content: center; }
.hintBox { align-items: center; padding: 8px; }
.hintTitle { font-size: 13px; color: #e4e4e7; text-align: center; }
.hintSub { font-size: 13px; color: #d4d4d8; margin-top: 6px; text-align: center; }
.bottomBar { margin-top: 10px; align-items: center; }
.btnRow { flex-direction: row; align-items: center; justify-content: center; gap: 8px; }
.ocrOverlay { position: absolute; left: 0; top: 0; width: 960px; height: 266px; background-color: rgba(0,0,0,0.75); align-items: center; justify-content: center; }
.ocrCard { width: 780px; background-color: #1c1c1f; border-radius: 14px; padding: 12px; }
</style>
