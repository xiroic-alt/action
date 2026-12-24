<template>
  <div class="plotCard" @click="openFull">
    <div class="plotHead">
      <text class="plotTitle">{{ plot.title || '函数图像' }}</text>
      <text class="plotHint">点击放大查看</text>
    </div>
    <canvas ref="cv" :width="canvasW" :height="canvasH" class="plotCanvas"></canvas>
    <text class="plotEq">{{ eqText }}</text>
  </div>
</template>

<script lang="ts">
import { makeExprFn } from "../lib/service";

export default {
  name: "PlotCard",
  props: {
    plot: { type: Object, required: true },
    width: { type: Number, default: 680 },
    height: { type: Number, default: 170 },
  },
  computed: {
    canvasW(): number { return this.width as number; },
    canvasH(): number { return this.height as number; },
    eqText(): string { return (this.plot as any)?.exprs?.join("   ") || ""; },
  },
  mounted() {
    const self = this as any;
    setTimeout(() => { try { self.draw(); } catch (e) { console.log("plot draw err", e); } }, 80);
  },
  methods: {
    draw() {
      const el = (this as any).$refs.cv;
      if (!el || !el.getContext) return;
      const ctx = el.getContext("2d");
      const W = (this as any).canvasW, H = (this as any).canvasH;
      const plot = (this as any).plot;
      ctx.clearRect(0, 0, W, H);
      ctx.fillStyle = "#0b0f19";
      ctx.fillRect(0, 0, W, H);
      let xmin = plot.xmin ?? -10, xmax = plot.xmax ?? 10;
      if (xmax - xmin < 0.1) { xmin = -10; xmax = 10; }
      // 计算 y 范围
      const exprs: string[] = plot.exprs || [];
      let ymin = -5, ymax = 5;
      if (exprs.length) {
        let lo = Infinity, hi = -Infinity;
        for (const ex of exprs) {
          const fn = makeExprFn(ex);
          for (let i = 0; i <= 200; i++) {
            const x = xmin + (xmax - xmin) * (i / 200);
            const y = fn(x);
            if (isFinite(y) && Math.abs(y) < 1e6) { if (y < lo) lo = y; if (y > hi) hi = y; }
          }
        }
        if (isFinite(lo) && isFinite(hi)) {
          if (hi - lo < 0.5) { hi = lo + 2.5; lo -= 2.5; }
          const pad = (hi - lo) * 0.15;
          ymin = lo - pad; ymax = hi + pad;
        }
      }
      const sx = (x: number) => ((x - xmin) / (xmax - xmin)) * W;
      const sy = (y: number) => H - ((y - ymin) / (ymax - ymin)) * H;
      // 网格
      ctx.strokeStyle = "#1e293b";
      ctx.lineWidth = 1;
      const step = Math.pow(10, Math.floor(Math.log10(xmax - xmin)));
      for (let x = Math.ceil(xmin / step) * step; x <= xmax; x += step) {
        ctx.beginPath(); ctx.moveTo(sx(x), 0); ctx.lineTo(sx(x), H); ctx.stroke();
      }
      for (let y = Math.ceil(ymin / 2) * 2; y <= ymax; y += 2) {
        ctx.beginPath(); ctx.moveTo(0, sy(y)); ctx.lineTo(W, sy(y)); ctx.stroke();
      }
      // 坐标轴
      ctx.strokeStyle = "#94a3b8"; ctx.lineWidth = 1.5;
      if (ymin < 0 && ymax > 0) { ctx.beginPath(); ctx.moveTo(0, sy(0)); ctx.lineTo(W, sy(0)); ctx.stroke(); }
      if (xmin < 0 && xmax > 0) { ctx.beginPath(); ctx.moveTo(sx(0), 0); ctx.lineTo(sx(0), H); ctx.stroke(); }
      // 刻度文字
      ctx.fillStyle = "#94a3b8"; ctx.font = "11px sans-serif";
      if (ymin < 0 && ymax > 0) ctx.fillText("0", sx(0) + 3, sy(0) + 12);
      ctx.fillText(xmin.toFixed(1), 4, H - 6);
      ctx.fillText(xmax.toFixed(1), W - 36, H - 6);
      ctx.fillText(ymax.toFixed(1), sx(0) > 50 ? sx(0) + 4 : 4, 12);
      // 曲线
      const colors = ["#38bdf8", "#f472b6", "#a3e635"];
      exprs.forEach((ex, idx) => {
        const fn = makeExprFn(ex);
        ctx.strokeStyle = colors[idx % 3]; ctx.lineWidth = 2;
        ctx.beginPath();
        let started = false;
        for (let px = 0; px <= W; px += 2) {
          const x = xmin + (xmax - xmin) * (px / W);
          const y = fn(x);
          if (!isFinite(y) || Math.abs(y) > 1e8) { started = false; continue; }
          const py = sy(y);
          if (py < -200 || py > H + 200) { started = false; continue; }
          if (!started) { ctx.moveTo(px, py); started = true; } else ctx.lineTo(px, py);
        }
        ctx.stroke();
      });
    },
    openFull() {
      this.$emit("open", this.plot);
    },
  },
};
</script>

<style>
.plotCard { background-color: #0f172a; border-radius: 10px; padding: 6px; margin-top: 4px; border-width: 1px; border-color: #334155; }
.plotHead { display: flex; flex-direction: row; justify-content: space-between; align-items: center; padding: 2px 4px 4px 4px; }
.plotTitle { font-size: 12px; color: #e2e8f0; font-weight: 700; }
.plotHint { font-size: 10px; color: #38bdf8; }
.plotCanvas { width: 680px; height: 170px; border-radius: 6px; }
.plotEq { font-size: 11px; color: #94a3b8; margin-top: 3px; }
</style>
