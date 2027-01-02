<template>
  <div class="mdWrap">
    <div v-for="(b, i) in blocks" :key="i" :style="wrapStyle">
      <text v-if="b.kind === 'h1'" :style="styleH1" class="mdH">{{ b.text }}</text>
      <text v-else-if="b.kind === 'h2'" :style="styleH2" class="mdH">{{ b.text }}</text>
      <text v-else-if="b.kind === 'h3'" :style="styleH3" class="mdH">{{ b.text }}</text>
      <div v-else-if="b.kind === 'code'" class="mdCodeBox">
        <div class="mdCodeBar">
          <text class="mdCodeLang">{{ b.lang || 'code' }}</text>
          <text class="mdCodeCopy" @click="copyCode(b.text || '')">复制代码</text>
        </div>
        <scroller scrollDirection="horizontal" class="mdCodeScroll">
          <text :style="styleCode" class="mdCodeText">{{ b.text }}</text>
        </scroller>
      </div>
      <div v-else-if="b.kind === 'quote'" class="mdQuote" :style="quoteStyle">
        <text :style="styleText" class="mdQuoteText">{{ b.text }}</text>
      </div>
      <div v-else-if="b.kind === 'ul'" class="mdUl">
        <text v-for="(it, j) in b.items" :key="j" :style="styleText" class="mdLi">• {{ it }}</text>
      </div>
      <div v-else-if="b.kind === 'table'" class="mdTableBox">
        <scroller scrollDirection="horizontal" class="mdTableScroll">
          <div class="mdTableInner">
            <div class="mdTr">
              <div v-for="(h, c) in b.headers" :key="'h' + c" class="mdTdHead" :style="headCellStyle">
                <text :style="styleTable" class="mdTdTextB">{{ h }}</text>
              </div>
            </div>
            <div v-for="(row, r) in b.rows" :key="'r' + r" class="mdTr">
              <div v-for="(cell, c) in row" :key="c" class="mdTd" :style="cellStyle">
                <text :style="styleTable" class="mdTdText">{{ cell }}</text>
              </div>
            </div>
          </div>
        </scroller>
      </div>
      <div v-else-if="b.kind === 'math'" class="mdMathBox" :style="mathBoxStyle">
        <text :style="styleMath" class="mdMathText">{{ b.text }}</text>
      </div>
      <div v-else-if="b.kind === 'hr'" class="mdHr" :style="hrStyle"></div>
      <text v-else :style="styleText" class="mdP">{{ b.text }}</text>
    </div>
  </div>
</template>

<script lang="ts">
import { MdBlock } from "@openfalcon/ui";
import { parseMarkdown, type MdBlock } from "../lib/markdown";
import { setClipboardText, toast } from "@openfalcon/sdk";

export default {
  name: "MarkdownView",
  props: { text: { type: String, default: "" }, fontSize: { type: Number, default: 16 }, theme: { type: String, default: "light" } },
  computed: {
    blocks(): MdBlock[] { return parseMarkdown(this.text as string); },
    fs(): number { return this.fontSize as number; },
    wrapStyle(): any { return { marginBottom: "4px" }; },
    dark(): boolean { return this.theme === "dark"; },
    textColor(): string { return this.dark ? "#F2EFE9" : "#201B16"; },
    styleH1(): any { return { fontSize: Math.round(this.fs * 1.3) + "px", fontWeight: "700", color: this.textColor }; },
    styleH2(): any { return { fontSize: Math.round(this.fs * 1.2) + "px", fontWeight: "700", color: this.textColor }; },
    styleH3(): any { return { fontSize: Math.round(this.fs * 1.1) + "px", fontWeight: "700", color: this.textColor }; },
    styleText(): any { return { fontSize: this.fs + "px", color: this.textColor, lineHeight: Math.round(this.fs * 1.45) + "px" }; },
    styleCode(): any { return { fontSize: Math.round(this.fs * 0.85) + "px", color: "#f8fafc", whiteSpace: "pre" }; },
    styleTable(): any { return { fontSize: Math.round(this.fs * 0.88) + "px", color: this.textColor }; },
    styleMath(): any { return { fontSize: Math.round(this.fs * 0.92) + "px", color: this.dark ? "#fde68a" : "#8A5A00" }; },
    quoteStyle(): any { return { backgroundColor: this.dark ? "#1c1d24" : "#F0EBE0" }; },
    headCellStyle(): any { return { backgroundColor: this.dark ? "#2a2c35" : "#E7E1D6", borderColor: this.dark ? "#3a3d48" : "#DDD6C9" }; },
    cellStyle(): any { return { borderColor: this.dark ? "#2e303a" : "#DDD6C9" }; },
    mathBoxStyle(): any { return { backgroundColor: this.dark ? "#1b1c26" : "#EFEAE0" }; },
    hrStyle(): any { return { backgroundColor: this.dark ? "#34363f" : "#E2DACB" }; },
  },
  methods: {
    copyCode(code: string) {
      try { setClipboardText(code); } catch { /* ignore */ }
      toast("代码已复制");
    },
  },
};
</script>

<style>
.mdWrap { display: flex; flex-direction: column; width: 100%; }
.mdH { font-weight: 700; margin-bottom: 4px; margin-top: 4px; }
.mdCodeBox { background-color: #111114; border-radius: 8px; padding: 4px; margin: 4px 0; border-width: 1px; border-color: #2a2a30; }
.mdCodeBar { display: flex; flex-direction: row; justify-content: space-between; align-items: center; padding: 2px 6px; }
.mdCodeLang { font-size: 13px; color: #9ca3af; }
.mdCodeCopy { font-size: 13px; color: #60a5fa; padding: 2px 8px; }
.mdCodeScroll { height: auto; max-height: 110px; }
.mdCodeText { padding: 4px 6px; }
.mdQuote { border-left-width: 3px; border-left-color: #3464ef; padding-left: 8px; margin: 4px 0; background-color: #1c1d24; padding-top: 3px; padding-bottom: 3px; }
.mdQuoteText { color: #c9ccd6; }
.mdUl { display: flex; flex-direction: column; padding-left: 4px; }
.mdLi { margin-bottom: 2px; }
.mdTableBox { margin: 4px 0; }
.mdTableScroll { max-height: 160px; width: 100%; }
.mdTableInner { display: flex; flex-direction: column; }
.mdTr { display: flex; flex-direction: row; }
.mdTdHead { padding: 4px 8px; background-color: #2a2c35; border-width: 1px; border-color: #3a3d48; }
.mdTd { padding: 4px 8px; border-width: 1px; border-color: #2e303a; min-width: 56px; }
.mdTdTextB { font-weight: 700; color: #ffffff; }
.mdTdText { color: #e4e4e7; }
.mdMathBox { background-color: #1b1c26; border-radius: 6px; padding: 6px; margin: 3px 0; }
.mdMathText { color: #fde68a; }
.mdHr { height: 1px; background-color: #34363f; margin: 6px 0; }
</style>
