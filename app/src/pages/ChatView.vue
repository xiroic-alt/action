<template>
  <div class="chatRoot" :style="tBg" @touchstart="onTouchStart" @touchend="onTouchEnd">
    <div class="topBar" :style="tBg">
      <div class="iconBtn" :style="tCard" @click="openHistoryDrawer"><text class="iconText" :style="tText">≡</text></div>
      <div class="titleBox" @click="emit('menuAction', 'model')">
        <text class="topTitle" :style="tText">{{ sessionTitle }}</text>
        <text class="topSub" :style="tSub">{{ providerLabel }} · {{ modelShort }} ▼</text>
      </div>
      <div class="topPill" :style="[tAccentBg, { backgroundColor: t.accentSoft }]" @click="cycleModel"><text class="topPillText" :style="tAccent">{{ modelShort }}</text></div>
      <div class="iconBtn" :style="primary" @click="openAddMenu"><text class="iconText" :style="{ color: t.onAccent }">＋</text></div>
    </div>
    <div v-if="pendingImages.length" class="attachBar" :style="tBg">
      <text class="attachAction" :style="chip" @click="emit('scanStitch')">＋ 继续扫</text>
      <text class="attachAction" :style="chip" @click="emit('pickImage')">相册</text>
      <scroller class="thumbStrip" scrollDirection="horizontal">
        <div class="thumbRow">
          <div v-for="(img, i) in pendingImages" :key="img + i" class="thumbCell" :style="tSurface" @click="emit('reviewImages',i)">
            <text class="thumbNumber" :style="tAccent">{{ i+1 }}</text>
            <image :src="img" style="width:88px;height:36px;" resize="contain" />
          </div>
        </div>
      </scroller>
      <text class="attachAction" :style="chip" @click="emit('reviewImages',0)">{{ pendingImages.length }} 张 · 管理</text>
      <text v-if="pendingImages.length > 1" class="attachAction" style="background-color:#5B57D6;color:#FFFFFF;" @click="emit('stitchImages')">拼图</text>
    </div>
    <scroller v-if="!pendingImages.length && !visibleMessages.length" class="quickScroller" :style="tBg" scrollDirection="horizontal">
      <div class="quickRow">
        <text class="quickBtn" :style="primary" @click="emit('scanStitch')">划扫成图</text>
        <text class="quickBtn" :style="[tCard, tText]" @click="emit('scanOcr')">笔尖OCR</text>
        <text class="quickBtn" :style="[tCard, tText]" @click="emit('pickImage')">相册</text>
        <text class="quickBtn" :style="[tCard, tText]" @click="emit('imageGen')">文生图</text>
        <text class="quickBtn" :style="[tCard, tText]" @click="emit('voice')">语音</text>
        <text class="quickBtn" :style="[tCard, tText]" @click="emit('sessionInfo')">会话信息</text>
        <text class="quickBtn" :style="[tCard, tText]" @click="emit('compress')">{{ compressing ? '压缩中…' : '压缩上下文' }}</text>
        <text class="quickBtn" :style="[tCard, tText]" @click="emit('clearDraft')">清空草稿</text>
      </div>
    </scroller>

    <scroller ref="chatScroll" class="msgScroller" scrollDirection="vertical">
      <div v-if="!visibleMessages.length && !pendingImages.length" class="emptyBox">
        <text class="emptyTitle" :style="[tText, { fontSize: fs(26) + 'px' }]">PenChat</text>
        <text class="emptySub" :style="{ fontSize: fs(14) + 'px', color: dark ? '#A8A094' : '#7A7267' }">扫一道题、拍一张图，或直接输入问题</text>
        <div class="presetRow">
          <text class="chipLabel" :style="[[tAccentBg, tAccent, { backgroundColor: t.accentSoft }]" @click="cyclePreset">预设：{{ presetLabel }} ›</text>
          <text class="chipLabel" :style="[[tAccentBg, tAccent, { backgroundColor: t.accentSoft }]" @click="emit('openOnboarding')">使用引导</text>
        </div>
      </div>

      <div v-if="!visibleMessages.length && pendingImages.length" class="draftPreview" @click="emit('reviewImages', pendingImages.length-1)">
        <image :src="pendingImages[pendingImages.length-1]" style="width:912px;height:88px;" resize="contain" />
        <text class="draftTip" :style="tSub">{{ pendingImages.length === 1 ? '点图查看 · 继续扫可追加图片' : '上方按顺序排列，点「管理」调整顺序或移除' }}</text>
      </div>

      <div v-for="m in visibleMessages" :key="m.id" :class="m.role === 'user' ? 'rowUser' : 'rowAi'">
        <div v-if="m.role === 'user'" class="userCol">
          <div class="bubbleUser" :style="[tCard, { backgroundColor: t.card }]">
            <text class="userText" :style="[tText, { fontSize: fs(15) + 'px' }]">{{ m.text }}</text>
            <div v-if="(m.meta.images || []).length" class="attachImgsRow">
              <image v-for="(img, ii) in m.meta.images" :key="'ui' + ii" :src="img" style="width: 100px; height: 72px; margin-right: 6px;" resize="cover" />
            </div>
          </div>
          <div class="actRow">
            <text class="actBtn" :style="[tCard, tAccent]" @click="doCopy(m)">复制</text>
            <text class="actBtn" :style="[tCard, tAccent]" @click="emit('editMsg', m)">编辑</text>
          </div>
        </div>

        <div v-else class="aiBlock">
          <div class="aiHead">
            <div class="aiAvatar" :style="[tAccentBg, { backgroundColor: t.accentSoft }]"><text class="aiAvatarTxt" :style="tAccent">★</text></div>
            <text class="roleTag" :style="{ fontSize: fs(12) + 'px', color: dark ? '#A8A094' : '#7A7267' }">{{ modelDisplay(m) + (m.meta.reasoningMs ? " · " + (m.meta.reasoningMs / 1000).toFixed(1) + "s" : "") }}</text>
          </div>
          <div v-if="m.reasoning" class="thinkBox" :style="tCard" @click="toggleReasonExpand(m.id)">
            <text class="thinkHeader" :style="{ fontSize: fs(13) + 'px', color: dark ? '#C9C5FF' : '#5B57D6' }">{{ isReasonOpen(m) ? '▼ 思考过程' : '› 思考过程' }}</text>
            <text v-if="isReasonOpen(m)" class="thinkBody" :style="{ fontSize: fs(13) + 'px', color: dark ? '#B8B2A8' : '#4A443B' }">{{ m.reasoning }}</text>
          </div>
          <MarkdownView :text="m.text || ''" :font-size="fs(15)" :theme="settings.theme || 'light'" />
          <text v-if="!m.text && m.status === 'streaming'" class="streamingHint" :style="{ fontSize: fs(13) + 'px' }">{{ streamHint || '正在思考…' }}</text>
          <PlotCard v-for="(p, pi) in m.meta.plots || []" :key="'pl' + pi" :plot="p" :width="640" :height="160" @open="emit('plot', $event)" />
          <div v-for="(img, ii) in m.meta.generatedImages || []" :key="'im' + ii" class="genImgBox">
            <image :src="img" style="width: 260px; height: 170px;" resize="contain" @click="emit('viewImage', img)" />
          </div>
          <div v-if="(m.meta.sources || []).length" class="sourcesBox" @click="emit('webSources', m)">
            <text class="sourcesLink" :style="{ fontSize: fs(13) + 'px', color: dark ? '#C9C5FF' : '#5B57D6' }">参考来源 {{ m.meta.sources.length }} 个 ›</text>
          </div>
          <div v-if="m.status !== 'streaming'" class="actRow">
            <text class="actBtn" :style="[tCard, tAccent]" @click="doCopy(m)">复制</text>
            <text class="actBtn" :style="[tCard, tAccent]" @click="emit('retry', m)">重试</text>
            <text class="actBtn" :style="[tCard, tAccent]" @click="emit('branch', m)">分支</text>
            <template v-if="retryTotal(m) > 1">
              <text class="actBtn" :style="[tCard, tAccent]" @click="switchRetry(m, -1)">←</text>
              <text class="actMeta" :style="{ fontSize: fs(12) + 'px', color: dark ? '#A8A094' : '#7A7267' }">{{ retryIndex(m) }}/{{ retryTotal(m) }}</text>
              <text class="actBtn" :style="[tCard, tAccent]" @click="switchRetry(m, 1)">→</text>
            </template>
          </div>
        </div>
      </div>

      <div class="pullZone" @touchstart.stop="onPullStart" @touchmove.stop="onPullMove" @touchend.stop="onPullEnd">
        <div v-if="pullProgress > 2" class="pullRingBox">
          <div class="pullBar" :style="{ backgroundColor: t.card }"><div class="pullBarFill" :style="[{ width: pullProgress + '%' }, { backgroundColor: t.accent }]"></div></div>
          <text class="pullText" :style="{ color: t.accent }">{{ pullProgress >= 90 ? '松手新建聊天' : '上拉新建聊天' }}</text>
        </div>
      </div>
    </scroller>

    <div class="composerBox" :style="tComposer">
      <div class="inputRow">
        <div class="inputBox" :style="{ backgroundColor: t.inputBg, borderColor: t.border }" @click="openInput">
          <text class="inputText" :style="tInputText">{{ draft || placeholderText }}</text>
        </div>
        <div v-if="busy" class="sendBtn" :style="[danger, { backgroundColor: t.accent }]" @click="emit('stop')"><text class="sendIcon" :style="{ color: t.danger }">■</text></div>
        <div v-else class="sendBtn" :style="[primary, { backgroundColor: t.accent }]" @click="onSendTap"><text class="sendIcon" :style="{ color: t.onAccent }">↑</text></div>
      </div>

    </div>

    <div v-if="drawerOpen" class="drawerLayer">
      <div class="drawerMask" :style="{ backgroundColor: t.scrim }" @click="emit('closeDrawer')"></div>
      <div class="drawerPanel" :style="[panel, { transform: 'translateX(' + drawerX + 'px)' }]">
        <div class="drawerHeader">
          <text class="drawerTitle" :style="tText">历史会话</text>
          <div class="iconBtn small" :style="tCard" @click="emit('closeDrawer')"><text class="iconText" :style="{ color: t.ink }">×</text></div>
        </div>
        <div class="searchBox" :style="[tCard, { backgroundColor: t.card }]" @click="openSearch">
          <text class="searchTxt" :style="tSub">{{ historySearch || '搜索历史会话…' }}</text>
        </div>
        <scroller class="drawerList" scrollDirection="vertical">
          <div v-for="s in filteredHistory" :key="s.id" :class="s.id === currentSessionId ? 'sessItemActive' : 'sessItem'" :style="tCard">
            <div class="sessMain" @click="emit('openSession', s.id)">
              <div class="sessTitleRow">
                <text v-if="s.pinnedAt > 0" class="pinMark">★</text>
                <text class="sessTitle" :style="tText" :lines="1">{{ s.title }}</text>
              </div>
              <text class="sessMeta" :style="tSub">{{ timeText(s.lastMessageAt) }} · {{ s.messageCount }} 条</text>
            </div>
            <div class="sessActions">
              <text class="miniBtn" :style="[tAccent, { backgroundColor: t.surface }]" @click="emit('historyOp', { op: 'pin', id: s.id })">{{ s.pinnedAt ? '取消顶' : '置顶' }}</text>
              <text class="miniBtn" :style="[tAccent, { backgroundColor: t.surface }]" @click="emit('historyOp', { op: 'rename', id: s.id })">改名</text>
              <text class="miniBtn" :style="[tAccent, { backgroundColor: t.surface }]" @click="emit('historyOp', { op: 'archive', id: s.id })">归档</text>
              <text class="miniBtn" :style="[tAccent, { backgroundColor: t.surface }]" @click="emit('historyOp', { op: 'export', id: s.id })">导出</text>
              <text class="miniBtnDanger" :style="{ backgroundColor: t.dangerSoft, color: t.danger }" @click="emit('historyOp', { op: 'delete', id: s.id })">删除</text>
            </div>
          </div>
          <text v-if="!filteredHistory.length" class="emptySub" :style="{ color: t.sub }" style="padding: 12px;">暂无历史会话</text>
        </scroller>
        <div class="drawerFooter">
          <div class="pillBtn" :style="primary" @click="emit('newChat', true)"><text class="pillBtnText" :style="{ color: t.onAccent }">新聊天</text></div>
          <div class="pillBtn" :style="tCard" @click="emit('balance')"><text class="pillBtnText" :style="tText">余额</text></div>
          <div class="pillBtn" :style="tCard" @click="emit('archives')"><text class="pillBtnText" :style="tText">归档</text></div>
          <div class="pillBtn" :style="tCard" @click="emit('openSettings')"><text class="pillBtnText" :style="tText">设置</text></div>
        </div>
      </div>
    </div>

    <div v-if="addMenu" class="menuLayer" @click="emit('closeAddMenu')">
      <div class="menuCard" :style="[tSurface, { backgroundColor: t.surface }]" @click.stop>
        <div class="menuHead">
          <text class="menuTitle" :style="tText">更多</text>
          <div class="iconBtn small" @click="emit('closeAddMenu')"><text class="iconText" :style="{ color: t.ink }">×</text></div>
        </div>
        <scroller class="menuScroller" scrollDirection="vertical">
          <div class="menuGrid">
            <div class="menuItem" :style="[tCard, { backgroundColor: t.card }]" @click="emit('menuAction', 'model')"><text class="menuItemText" :style="tText">模型</text></div>
            <div class="menuItem" :style="[tCard, { backgroundColor: t.card }]" @click="emit('menuAction', 'preset')"><text class="menuItemText" :style="tText">会话预设</text></div>
            <div class="menuItem" :style="[tCard, { backgroundColor: t.card }]" @click="emit('menuAction', 'effort')"><text class="menuItemText" :style="tText">思考强度</text></div>
            <div class="menuItem" :style="[tCard, { backgroundColor: t.card }]" @click="emit('menuAction', 'web')"><text class="menuItemText" :style="tText">联网搜索：{{ webOn ? '开' : '关' }}</text></div>
            <div class="menuItem" :style="[tCard, { backgroundColor: t.card }]" @click="emit('menuAction', 'scanStitch')"><text class="menuItemText" :style="tText">划扫拼接图</text></div>
            <div class="menuItem" :style="[tCard, { backgroundColor: t.card }]" @click="emit('menuAction', 'camera')"><text class="menuItemText" :style="tText">拍照</text></div>
            <div class="menuItem" :style="[tCard, { backgroundColor: t.card }]" @click="emit('menuAction', 'album')"><text class="menuItemText" :style="tText">相册</text></div>
            <div class="menuItem" :style="[tCard, { backgroundColor: t.card }]" @click="emit('menuAction', 'compress')"><text class="menuItemText" :style="tText">压缩上下文</text></div>
            <div class="menuItem" :style="[tCard, { backgroundColor: t.card }]" @click="emit('menuAction', 'summary')"><text class="menuItemText" :style="tText">上下文摘要</text></div>
            <div class="menuItem" :style="[tCard, { backgroundColor: t.card }]" @click="emit('menuAction', 'sessionInfo')"><text class="menuItemText" :style="tText">会话信息</text></div>
            <div class="menuItem" :style="[tCard, { backgroundColor: t.card }]" @click="emit('menuAction', 'branch')"><text class="menuItemText" :style="tText">创建分支</text></div>
            <div class="menuItem" :style="[tCard, { backgroundColor: t.card }]" @click="emit('menuAction', 'export')"><text class="menuItemText" :style="tText">导出会话</text></div>
            <div class="menuItem" :style="[tCard, { backgroundColor: t.card }]" @click="emit('menuAction', 'memoryPause')"><text class="menuItemText" :style="tText">暂停记忆</text></div>
            <div class="menuItem" :style="[tCard, { backgroundColor: t.card }]" @click="emit('menuAction', 'keyboard')"><text class="menuItemText" :style="tText">键盘模式</text></div>
            <div class="menuItem" :style="[tCard, { backgroundColor: t.card }]" @click="emit('menuAction', 'scanOcr')"><text class="menuItemText" :style="tText">笔尖OCR</text></div>
            <div class="menuItem" :style="[tCard, { backgroundColor: t.card }]" @click="emit('menuAction', 'imageGen')"><text class="menuItemText" :style="tText">文生图</text></div>
            <div class="menuItem" :style="[tCard, { backgroundColor: t.card }]" @click="emit('clearDraft')"><text class="menuItemText" :style="tText">清空草稿</text></div>
          </div>
        </scroller>
      </div>
    </div>
  </div>
</template>


<script lang="ts">
import { openIme } from "@openfalcon/sdk";
import MarkdownView from "../components/MarkdownView.vue";
import { themeMixin } from "../lib/theme";
import { themeMixin } from "../lib/theme";
import PlotCard from "../components/PlotCard.vue";
import { appState } from "../lib/state";

export default {
  name: "ChatView",
  components: { MarkdownView, PlotCard },
  mixins: [themeMixin],
  mixins: [themeMixin],
  props: {
    session: { type: Object, default: null },
    messages: { type: Array, default: () => [] },
    providers: { type: Array, default: () => [] },
    activeProvider: { type: Object, default: null },
    presets: { type: Array, default: () => [] },
    activePreset: { type: Object, default: null },
    draft: { type: String, default: "" },
    busy: { type: Boolean, default: false },
    compressing: { type: Boolean, default: false },
    streamHint: { type: String, default: "" },
    pendingImages: { type: Array, default: () => [] },
    settings: { type: Object, required: true },
    historyList: { type: Array, default: () => [] },
    tokenPercent: { type: Number, default: 0 },
  },
  data() {
    return {
      keyMode: "pinyin26",
      historySearch: "",
      pullStartY: 0,
      pullActive: false,
      touchStartX: 0, touchStartY: 0,
      forceOpen: {} as Record<string, boolean>,
    };
  },
  computed: {
    dark(): boolean { return (this.settings as any).theme === "dark"; },
    tComposer(): any { return { backgroundColor: this.t.bg, borderTopColor: this.t.border }; },
    tInputText(): any { return { color: this.draft ? this.t.ink : this.t.faint, fontSize: this.fs(15) + "px" }; },
    fs(): (base: number) => number {
      return (base: number) => Math.round(base * ((this.settings as any).fontPercent || 100) / 100);
    },
    sessionTitle(): string { return (this.session as any)?.title || "新聊天"; },
    currentSessionId(): string { return (this.session as any)?.id || ""; },
    presetLabel(): string { return (this.activePreset as any)?.name || "默认预设"; },
    modelShort(): string {
      const m = (this.activeProvider as any)?.activeModel || (this.session as any)?.defaultModelId || "";
      return m ? m.split("/").pop().slice(0, 10) : "选择模型";
    },
    effortLabel(): string {
      const e = (this.session as any)?.meta?.effort || "default";
      if (e === "default" || e === "api_default") return "默认强度";
      const map: Record<string, string> = { none: "关", low: "低", medium: "中", high: "高", max: "最大", minimal: "极低", xhigh: "极高" };
      return "思考:" + (map[e] || e);
    },
    providerLabel(): string { return (this.activeProvider as any)?.name || "未配置渠道"; },
    webOn(): boolean {
      const w = (this.session as any)?.meta?.webSearch || "default";
      if (w === "on") return true;
      if (w === "off") return false;
      return (this.settings as any).newChatWeb === "on" || ((this.settings as any).newChatWeb === "recent" && (this.settings as any).lastWebEnabled);
    },
    visibleMessages(): any[] {
      return (this.messages as any[]).filter((m) => m.activeBranch !== false && m.role !== "system");
    },
    placeholderText(): string { return (this.pendingImages as any[]).length ? `已附 ${(this.pendingImages as any[]).length} 张图，输入问题发送…` : "输入问题，或用笔尖扫描…"; },
    drawerOpen(): boolean { return appState.historyDrawerOpen; },
    drawerX(): number { return appState.drawerX; },
    maskOpacity(): number { return appState.maskOpacity; },
    addMenu(): boolean { return appState.addMenuOpen; },
    pullProgress(): number { return appState.pullProgress; },
    filteredHistory(): any[] {
      const q = this.historySearch.toLowerCase().trim();
      if (!q) return this.historyList;
      return (this.historyList as any[]).filter((s) => s.title.toLowerCase().indexOf(q) >= 0);
    },
  },
  methods: {
    emit(name: string, payload?: any) { this.$emit(name, payload); },
    timeText(ts: number): string {
      const mode = (this.settings as any).historyTimeDisplay;
      if (mode === "off") return "";
      const d = new Date(ts);
      const hm = d.toTimeString().slice(0, 5);
      if (mode === "title") return (d.getMonth() + 1) + "/" + d.getDate();
      return (d.getMonth() + 1) + "/" + d.getDate() + " " + hm;
    },
    modelDisplay(m: any): string {
      return m.modelId ? m.modelId.split("/").pop() : "AI";
    },
    isReasonOpen(m: any): boolean {
      if (this.forceOpen[m.id] !== undefined) return this.forceOpen[m.id];
      const mode = (this.settings as any).reasoningDisplay;
      if (mode === "always") return true;
      if (mode === "collapsed") return false;
      // during：思考完成（有正文）后收起
      return Boolean(m.status === "streaming" && !m.text);
    },
    toggleReasonExpand(id: string) {
      this.forceOpen = { ...this.forceOpen, [id]: !this.isReasonOpenDefault(id) };
    },
    isReasonOpenDefault(id: string): boolean {
      const m = (this.visibleMessages as any[]).find((x) => x.id === id);
      return m ? this.isReasonOpen(m) : false;
    },
    retryGroupItems(m: any): any[] {
      return ((this.messages as any[]) || []).filter((x) => x.meta?.retryGroupId && x.meta.retryGroupId === m.meta.retryGroupId);
    },
    retryTotal(m: any): number { return this.retryGroupItems(m).length; },
    retryIndex(m: any): number {
      const g = this.retryGroupItems(m);
      const idx = g.findIndex((x) => x.id === m.id);
      return idx >= 0 ? idx + 1 : (m.meta?.retryIndex || 1);
    },
    switchRetry(m: any, dir: number) { this.emit("switchRetry", { msg: m, dir }); },
    onDraftInput(v: any) { this.emit("draft", typeof v === "string" ? v : (v?.target?.value ?? "")); },
    async openInput() {
      if (this.busy) return;
      try {
        const r = await openIme({ text: this.draft || "", placeholder: this.placeholderText, keyboardMode: this.keyMode } as any);
        if (r && (r as any).confirmed) {
          this.emit("draft", (r as any).text || "");
          if (((r as any).text || "").trim()) this.emit("submit", (r as any).text);
        }
      } catch { /* ignore */ }
    },
    onSendTap() {
      if (this.busy) { this.emit("stop"); return; }
      const t = (this.draft || "").trim();
      if (t || this.pendingImages.length) this.emit("submit", t); else this.openInput();
    },
    async openSearch() {
      try {
        const r = await openIme({ text: this.historySearch || "", placeholder: "搜索历史会话", keyboardMode: "pinyin26" } as any);
        if (r && (r as any).text !== undefined) this.historySearch = (r as any).text;
      } catch { /* ignore */ }
    },

    onSubmit(v: any) { this.emit("submit", typeof v === "string" ? v : this.draft); },
    doCopy(m: any) { this.emit("copy", m.text); },
    openHistoryDrawer() { this.emit("openDrawer"); },
    openAddMenu() { appState.addMenuOpen = !appState.addMenuOpen; },
    cycleModel() { this.emit("cycleModel"); },
    cyclePreset() { this.emit("cyclePreset"); },
    cycleEffort() { this.emit("cycleEffort"); },
    toggleWeb() { this.emit("toggleWeb"); },
    removePending(i: number) { this.emit("removePending", i); },
    onTouchStart(e: any) {
      const t = e?.changedTouches?.[0] || e?.touches?.[0] || e;
      this.touchStartX = t?.x || t?.pageX || 0;
      this.touchStartY = t?.y || t?.pageY || 0;
    },
    onTouchEnd(e: any) {
      const t = e?.changedTouches?.[0] || e;
      const x = t?.x || t?.pageX || this.touchStartX, y = t?.y || t?.pageY || this.touchStartY;
      const dx = x - this.touchStartX, dy = y - this.touchStartY;
      if (this.touchStartX <= 44 && dx > 96 && dx > Math.abs(dy) * 1.5) this.openHistoryDrawer();
    },
    onPullStart(e: any) {
      const t = e?.touches?.[0] || e?.changedTouches?.[0] || e;
      this.pullStartY = t?.y || t?.pageY || 0; this.pullActive = true;
    },
    onPullMove(e: any) {
      if (!this.pullActive) return;
      const t = e?.touches?.[0] || e;
      const y = t?.y || t?.pageY || this.pullStartY;
      const dy = this.pullStartY - y;
      const sens = 1 + ((this.settings as any).pullSensitivity || 0) / 100;
      appState.pullProgress = Math.max(0, Math.min(100, (dy / 155) * 100 * sens));
    },
    onPullEnd() {
      if (!this.pullActive) return;
      this.pullActive = false;
      const p = appState.pullProgress;
      appState.pullProgress = 0;
      if (p >= 90) this.emit("newChat", false);
    },
  },
};
</script>

<style>
.chatRoot { display: flex; flex-direction: column; width: 960px; height: 266px; position: relative; overflow: hidden; background-color: #F7F3EB; }
.topBar { flex-direction: row; align-items: center; height: 44px; padding: 0 10px; background-color: #F7F3EB; }
.iconBtn { width: 44px; height: 44px; border-radius: 22px; align-items: center; justify-content: center; background-color: #EFEAE0; }
.iconBtn.primary { background-color: #5B57D6; }
.iconBtn.small { width: 36px; height: 36px; border-radius: 18px; }
.iconText { font-size: 20px; color: #2A251F; }
.iconText.light { color: #FFFFFF; }
.titleBox { flex: 1; padding-left: 10px; }
.topTitle { font-size: 18px; font-weight: 700; color: #201B16; lines: 1; text-overflow: ellipsis; }
.topSub { font-size: 12px; color: #7A7267; lines: 1; text-overflow: ellipsis; }
.topPill { height: 38px; padding: 0 14px; border-radius: 19px; background-color: #E5E3FB; align-items: center; justify-content: center; margin-right: 8px; }
.topPillText { font-size: 13px; font-weight: 700; color: #3B38A5; }
.msgScroller { flex: 1; padding: 2px 12px; }
.emptyBox { align-items: center; justify-content: center; padding: 5px; }
.emptyTitle { color: #201B16; font-weight: 700; }
.emptySub { color: #7A7267; margin-top: 8px; text-align: center; font-size: 14px; }
.presetRow { flex-direction: row; justify-content: center; margin-top: 12px; }
.chipLabel { color: #3B38A5; font-size: 14px; font-weight: 600; padding: 8px 14px; background-color: #E5E3FB; border-radius: 18px; margin-right: 8px; }
.rowUser { flex-direction: row; justify-content: flex-end; margin-bottom: 8px; }
.rowAi { flex-direction: row; justify-content: flex-start; margin-bottom: 10px; }
.userCol { align-items: flex-end; max-width: 80%; }
.bubbleUser { max-width: 100%; padding: 10px 14px; border-radius: 16px; background-color: #E9E4DA; }
.userText { color: #201B16; line-height: 22px; }
.aiBlock { flex: 1; max-width: 97%; }
.aiHead { flex-direction: row; align-items: center; margin-bottom: 4px; }
.aiAvatar { width: 28px; height: 28px; border-radius: 14px; background-color: #E5E3FB; align-items: center; justify-content: center; margin-right: 8px; }
.aiAvatarTxt { font-size: 14px; color: #5B57D6; }
.roleTag { font-size: 12px; color: #7A7267; }
.thinkBox { background-color: #F0EBE0; border-radius: 12px; padding: 8px 10px; margin: 2px 0 6px 0; }
.thinkHeader { font-size: 13px; color: #5B57D6; font-weight: 700; }
.thinkBody { font-size: 13px; color: #4A443B; line-height: 19px; margin-top: 4px; }
.streamingHint { font-size: 13px; color: #7A7267; padding: 4px 2px; }
.actRow { flex-direction: row; align-items: center; margin-top: 4px; flex-wrap: wrap; }
.actBtn { font-size: 13px; color: #5B57D6; font-weight: 600; padding: 6px 10px; background-color: #EFEAE0; border-radius: 14px; margin-right: 6px; margin-bottom: 4px; }
.actMeta { font-size: 12px; color: #7A7267; margin-right: 6px; }
.sourcesBox { margin-top: 4px; }
.sourcesLink { font-size: 13px; color: #5B57D6; }
.attachImgsRow { flex-direction: row; margin-top: 4px; }
.pullZone { height: 26px; align-items: center; justify-content: flex-end; }
.pullRingBox { width: 360px; align-items: center; padding: 4px; }
.pullBar { width: 300px; height: 6px; border-radius: 3px; background-color: #E9E4DA; }
.pullBarFill { height: 6px; border-radius: 3px; background-color: #5B57D6; }
.pullText { font-size: 13px; color: #5B57D6; margin-top: 4px; }
.attachBar { flex-direction:row; align-items:center; padding:0 10px; height:50px; }
.attachAction { font-size:16px; font-weight:700; height:44px; line-height:44px; border-radius:22px; padding:0 18px; margin-right:6px; }
.thumbStrip { flex:1; height:46px; margin-right:8px; }
.thumbRow { flex-direction:row; height:46px; align-items:center; }
.thumbCell { flex-direction:row; height:44px; width:120px; border-radius:12px; margin-right:6px; align-items:center; }
.thumbNumber { font-size:14px; width:24px; text-align:center; font-weight:700; }
.draftPreview { align-items:center; height:106px; }
.draftTip { font-size:13px; line-height:18px; }
.bottomSpacer { height: 70px; background-color: #F7F3EB; }
.composerBox { padding: 2px 12px 2px 12px; height: 50px; background-color: #F7F3EB; border-top-width: 1px; border-top-color: #E9E4DA; }
.inputRow { flex-direction: row; align-items: center; height: 46px; }
.inputBox { flex: 1; height: 46px; border-radius: 23px; background-color: #FFFDF9; border-width: 1px; border-color: #DDD6C9; padding: 0 18px; justify-content: center; }
.inputText { lines: 1; text-overflow: ellipsis; }
.inputDraft { color: #201B16; }
.inputPlaceholder { color: #8C8478; }
.sendBtn { width: 46px; height: 46px; border-radius: 23px; background-color: #5B57D6; align-items: center; justify-content: center; margin-left: 8px; }
.sendIcon { font-size: 22px; color: #FFFFFF; font-weight: 700; }
.quickScroller { height: 46px; background-color: #F7F3EB; padding: 4px 8px; }
.quickRow { flex-direction: row; align-items: center; height: 38px; }
.quickBtn { font-size: 14px; color: #3A342C; font-weight: 600; padding: 0 14px; height: 36px; line-height: 36px; background-color: #EFEAE0; border-radius: 18px; margin-right: 7px; }
.drawerLayer { position: absolute; left: 0; top: 0; width: 960px; height: 266px; z-index: 30; }
.drawerMask { position: absolute; left: 0; top: 0; width: 960px; height: 266px; }
.drawerPanel { position: absolute; left: 0; top: 0; width: 420px; height: 266px; border-right-width: 1px; padding: 8px 10px; }
.drawerHeader { flex-direction: row; justify-content: space-between; align-items: center; height: 44px; }
.drawerTitle { font-size: 18px; font-weight: 700; color: #201B16; }
.searchBox { height: 44px; border-radius: 22px; background-color: #F2EDE3; padding: 0 16px; justify-content: center; margin: 2px 0 6px 0; }
.searchTxt { font-size: 14px; color: #7A7267; }
.drawerList { flex: 1; height: 150px; }
.sessItemActive { background-color: #E5E3FB; border-radius: 16px; padding: 8px 10px; margin-bottom: 8px; }
.sessItem { background-color: #F2EDE3; border-radius: 16px; padding: 8px 10px; margin-bottom: 8px; }
.sessTitleRow { flex-direction: row; align-items: center; }
.pinMark { font-size: 13px; margin-right: 4px; }
.sessTitle { font-size: 15px; color: #201B16; font-weight: 700; flex: 1; }
.sessMeta { font-size: 12px; color: #7A7267; margin-top: 2px; }
.sessActions { flex-direction: row; flex-wrap: wrap; margin-top: 4px; }
.miniBtn { font-size: 13px; color: #3B38A5; padding: 5px 10px; background-color: #FFFDF9; border-radius: 12px; margin-right: 6px; }
.miniBtnDanger { font-size: 13px; color: #B3261E; padding: 5px 10px; background-color: #FBEAE8; border-radius: 12px; margin-right: 6px; }
.drawerFooter { flex-direction: row; flex-wrap: wrap; justify-content: space-between; margin-top: 4px; }
.pillBtn { height: 44px; padding: 0 18px; border-radius: 22px; background-color: #EFEAE0; align-items: center; justify-content: center; margin: 3px 0; }
.pillBtn.primary { background-color: #5B57D6; }
.pillBtnText { font-size: 14px; font-weight: 700; color: #3A342C; }
.pillBtnText.light { color: #FFFFFF; }
.menuLayer { position: absolute; left: 0; top: 0; width: 960px; height: 266px;  z-index: 25; justify-content: flex-start; padding-top: 10px; }
.menuCard { background-color: #FFFDF9; border-radius: 20px; padding: 8px 12px 10px 12px; width: 940px; }
.menuHead { flex-direction: row; justify-content: space-between; align-items: center; height: 40px; }
.menuTitle { font-size: 17px; font-weight: 700; color: #201B16; }
.menuScroller { height: 132px; }
.menuGrid { flex-direction: row; flex-wrap: wrap; }
.menuItem { background-color: #F2EDE3; border-radius: 14px; height: 44px; width: 284px; align-items: center; justify-content: center; margin: 4px; }
.menuItemText { font-size: 13px; color: #2A251F; font-weight: 600; }
</style>
