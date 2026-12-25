<template>
  <div class="chatRoot" @touchstart="onTouchStart" @touchend="onTouchEnd">
    <div class="topBar">
      <div class="iconBtn" @click="openHistoryDrawer"><text class="iconText">≡</text></div>
      <div class="titleBox" @click="emit('sessionInfo')">
        <text class="topTitle">{{ sessionTitle }}</text>
        <text class="topSub">{{ providerLabel }} · {{ presetLabel }}</text>
      </div>
      <div class="topChip" @click="cycleModel"><text class="topChipText">{{ modelShort }}</text></div>
      <div class="topChip" @click="cycleEffort"><text class="topChipText">{{ effortLabel }}</text></div>
      <div class="topChip" :style="webOn ? { backgroundColor: '#1d4ed8' } : {}" @click="toggleWeb">
        <text class="topChipText">{{ webOn ? '联网开' : '联网关' }}</text>
      </div>
      <div class="iconBtn" @click="openAddMenu"><text class="iconText">＋</text></div>
    </div>

    <scroller ref="chatScroll" class="msgScroller" scrollDirection="vertical">
      <div v-if="!visibleMessages.length" class="emptyBox">
        <text class="emptyTitle" :style="{ fontSize: fs(24) + 'px' }">PenChat</text>
        <text class="emptySub" :style="{ fontSize: fs(13) + 'px' }">扫一道题、拍一张图，或直接输入问题</text>
        <div class="presetRow">
          <text class="chipLabel" @click="cyclePreset">预设：{{ presetLabel }} ⇄</text>
          <text class="chipLabel" @click="emit('openOnboarding')">使用引导</text>
        </div>
      </div>

      <div v-for="m in visibleMessages" :key="m.id" :class="m.role === 'user' ? 'rowUser' : 'rowAi'">
        <div :class="m.role === 'user' ? 'bubbleUser' : 'bubbleAi'">
          <text v-if="m.role === 'assistant'" class="roleTag" :style="{ fontSize: fs(10) + 'px' }">{{ modelDisplay(m) + (m.meta.reasoningMs ? " · " + (m.meta.reasoningMs / 1000).toFixed(1) + "s" : "") }}</text>
          <div v-if="m.reasoning" class="thinkBox" @click="toggleReasonExpand(m.id)">
            <text class="thinkHeader" :style="{ fontSize: fs(11) + 'px' }">{{ isReasonOpen(m) ? '▾ 思考过程（点击收起）' : '▸ 思考过程（点击展开）' }}</text>
            <text v-if="isReasonOpen(m)" class="thinkBody" :style="{ fontSize: fs(11) + 'px' }">{{ m.reasoning }}</text>
          </div>
          <MarkdownView :text="m.text || ''" :font-size="fs(15)" />
          <text v-if="!m.text && m.status === 'streaming'" class="streamingHint" :style="{ fontSize: fs(12) + 'px' }">{{ streamHint || '正在思考…' }}</text>

          <PlotCard v-for="(p, pi) in m.meta.plots || []" :key="'pl' + pi" :plot="p" :width="640" :height="160" @open="emit('plot', $event)" />
          <div v-for="(img, ii) in m.meta.generatedImages || []" :key="'im' + ii" class="genImgBox">
            <image :src="img" style="width: 260px; height: 170px;" resize="contain" @click="emit('viewImage', img)" />
          </div>
          <div v-if="(m.meta.images || []).length && m.role === 'user'" class="attachImgsRow">
            <image v-for="(img, ii) in m.meta.images" :key="'ui' + ii" :src="img" style="width: 90px; height: 64px; margin-right: 6px;" resize="cover" />
          </div>
          <div v-if="(m.meta.sources || []).length" class="sourcesBox" @click="emit('webSources', m)">
            <text class="sourcesLink" :style="{ fontSize: fs(11) + 'px' }">🔗 参考来源 {{ m.meta.sources.length }} 个（点击查看与阅读） ›</text>
          </div>

          <div v-if="m.role === 'assistant' && m.status !== 'streaming'" class="actRow">
            <text class="actBtn" @click="doCopy(m)">复制</text>
            <text class="actBtn" @click="emit('retry', m)">重试</text>
            <text class="actBtn" @click="emit('branch', m)">分支</text>
            <template v-if="retryTotal(m) > 1">
              <text class="actBtn" @click="switchRetry(m, -1)">◀</text>
              <text class="actMeta" :style="{ fontSize: fs(11) + 'px' }">{{ retryIndex(m) }}/{{ retryTotal(m) }}</text>
              <text class="actBtn" @click="switchRetry(m, 1)">▶</text>
            </template>
          </div>
          <div v-else-if="m.role === 'user'" class="actRow">
            <text class="actBtn" @click="doCopy(m)">复制</text>
            <text class="actBtn" @click="emit('editMsg', m)">编辑</text>
          </div>
        </div>
      </div>

      <div class="pullZone" @touchstart.stop="onPullStart" @touchmove.stop="onPullMove" @touchend.stop="onPullEnd">
        <div v-if="pullProgress > 2" class="pullRingBox">
          <MdLinearProgress :value="pullProgress" />
          <text class="pullText">{{ pullProgress >= 90 ? '松手新建聊天' : '上拉新建聊天' }}</text>
        </div>
      </div>
    </scroller>

    <div v-if="pendingImages.length" class="attachBar">
      <image v-for="(img, i) in pendingImages" :key="i" :src="img" style="width: 58px; height: 40px;" resize="cover" @click="removePending(i)" />
      <text class="attachHint">点图移除（{{ pendingImages.length }} 张待发）</text>
    </div>

    <div class="composerBox">
      <div class="compRowTop">
        <text class="compInfo" :style="{ fontSize: fs(11) + 'px' }" @click="emit('sessionInfo')">上下文 {{ tokenPercent }}%</text>
        <text class="compInfo" :style="{ fontSize: fs(11) + 'px' }" @click="emit('compress')">{{ compressing ? '压缩中…' : '压缩上下文' }}</text>
        <text class="compInfo" :style="{ fontSize: fs(11) + 'px' }" @click="emit('clearDraft')">清空草稿</text>
      </div>
      <div class="compRow">
        <div class="sendWrap">
          <MdPromptBar
            :value="draft"
            :placeholder="placeholderText"
            :streaming="busy"
            :showScan="true"
            :showMic="true"
            :keyboardMode="keyMode"
            @input="onDraftInput"
            @submit="onSubmit"
            @stop="emit('stop')"
            @scan="emit('scanText')"
            @mic="emit('voice')"
          />
        </div>
      </div>
      <div class="quickRow">
        <text class="quickBtn" @click="emit('scanStitch')">🔍 划扫成图</text>
        <text class="quickBtn" @click="emit('scanOcr')">📝 笔尖OCR</text>
        <text class="quickBtn" @click="emit('pickImage')">🖼 相册选图</text>
        <text class="quickBtn" @click="emit('imageGen')">🎨 文生图</text>
        <text class="quickBtn" @click="openAddMenu">＋ 菜单</text>
      </div>
    </div>

    <div v-if="drawerOpen" class="drawerLayer">
      <div class="drawerMask" :style="{ opacity: maskOpacity }" @click="emit('closeDrawer')"></div>
      <div class="drawerPanel" :style="{ transform: 'translateX(' + drawerX + 'px)' }">
        <div class="drawerHeader">
          <text class="drawerTitle">历史会话</text>
          <text class="drawerClose" @click="emit('closeDrawer')">✕</text>
        </div>
        <div class="drawerSearch">
          <MdTextField :value="historySearch" placeholder="搜索历史会话…" @input="historySearch = $event" />
        </div>
        <scroller class="drawerList" scrollDirection="vertical">
          <div v-for="s in filteredHistory" :key="s.id" :class="s.id === currentSessionId ? 'sessItemActive' : 'sessItem'">
            <div class="sessMain" @click="emit('openSession', s.id)">
              <div class="sessTitleRow">
                <text v-if="s.pinnedAt > 0" class="pinMark">📌</text>
                <text class="sessTitle" :lines="1">{{ s.title }}</text>
              </div>
              <text class="sessMeta">{{ timeText(s.lastMessageAt) }} · {{ s.messageCount }} 条</text>
            </div>
            <div class="sessActions">
              <text class="miniBtn" @click="emit('historyOp', { op: 'pin', id: s.id })">{{ s.pinnedAt ? '取消顶' : '置顶' }}</text>
              <text class="miniBtn" @click="emit('historyOp', { op: 'rename', id: s.id })">改名</text>
              <text class="miniBtn" @click="emit('historyOp', { op: 'archive', id: s.id })">归档</text>
              <text class="miniBtn" @click="emit('historyOp', { op: 'export', id: s.id })">导出</text>
              <text class="miniBtnDanger" @click="emit('historyOp', { op: 'delete', id: s.id })">删除</text>
            </div>
          </div>
          <text v-if="!filteredHistory.length" class="emptySub" style="padding: 12px;">暂无历史会话</text>
        </scroller>
        <div class="drawerFooter">
          <MdButton label="新聊天" variant="filled" @click="emit('newChat', true)" />
          <MdButton label="余额" variant="tonal" @click="emit('balance')" />
          <MdButton label="归档" variant="outlined" @click="emit('archives')" />
          <MdButton label="设置" variant="outlined" @click="emit('openSettings')" />
        </div>
      </div>
    </div>

    <div v-if="addMenu" class="menuLayer" @click="emit('closeAddMenu')">
      <div class="menuCard" @click.stop>
        <div class="menuGrid">
          <div class="menuItem" @click="emit('menuAction', 'model')"><text class="menuItemText">模型</text></div>
          <div class="menuItem" @click="emit('menuAction', 'preset')"><text class="menuItemText">会话预设</text></div>
          <div class="menuItem" @click="emit('menuAction', 'effort')"><text class="menuItemText">思考强度</text></div>
          <div class="menuItem" @click="emit('menuAction', 'web')"><text class="menuItemText">联网搜索：{{ webOn ? '开' : '关' }}</text></div>
          <div class="menuItem" @click="emit('menuAction', 'compress')"><text class="menuItemText">压缩上下文</text></div>
          <div class="menuItem" @click="emit('menuAction', 'summary')"><text class="menuItemText">上下文摘要</text></div>
          <div class="menuItem" @click="emit('menuAction', 'sessionInfo')"><text class="menuItemText">会话信息</text></div>
          <div class="menuItem" @click="emit('menuAction', 'scanStitch')"><text class="menuItemText">划扫拼接图</text></div>
          <div class="menuItem" @click="emit('menuAction', 'camera')"><text class="menuItemText">拍照</text></div>
          <div class="menuItem" @click="emit('menuAction', 'album')"><text class="menuItemText">相册</text></div>
          <div class="menuItem" @click="emit('menuAction', 'branch')"><text class="menuItemText">创建分支</text></div>
          <div class="menuItem" @click="emit('menuAction', 'export')"><text class="menuItemText">导出会话</text></div>
          <div class="menuItem" @click="emit('menuAction', 'memoryPause')"><text class="menuItemText">暂停记忆</text></div>
          <div class="menuItem" @click="emit('menuAction', 'keyboard')"><text class="menuItemText">键盘模式</text></div>
        </div>
      </div>
    </div>
  </div>
</template>

<script lang="ts">
import { MdButton, MdLinearProgress, MdPromptBar, MdTextField } from "@openfalcon/ui";
import MarkdownView from "../components/MarkdownView.vue";
import PlotCard from "../components/PlotCard.vue";
import { appState } from "../lib/state";

export default {
  name: "ChatView",
  components: { MdLinearProgress, MdPromptBar, MdButton, MdTextField, MarkdownView, PlotCard },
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
.chatRoot { display: flex; flex-direction: column; width: 960px; height: 266px; position: relative; overflow: hidden; }
.topBar { display: flex; flex-direction: row; align-items: center; height: 44px; padding: 0 6px; background-color: #000000; border-bottom-width: 1px; border-bottom-color: #262626; }
.iconBtn { width: 34px; height: 34px; align-items: center; justify-content: center; border-radius: 17px; background-color: #1c1c1e; }
.iconText { font-size: 20px; color: #ffffff; }
.titleBox { flex: 1; padding-left: 8px; }
.topTitle { font-size: 16px; font-weight: 700; color: #ffffff; lines: 1; text-overflow: ellipsis; }
.topSub { font-size: 13px; color: #d4d4d8; lines: 1; text-overflow: ellipsis; }
.topChip { padding: 4px 8px; border-radius: 14px; background-color: #1c1c1e; margin-left: 5px; }
.topChipText { font-size: 13px; color: #ffffff; font-weight: 600; }
.msgScroller { flex: 1; height: 132px; padding: 6px 10px; }
.emptyBox { align-items: center; justify-content: center; padding: 20px; }
.emptyTitle { color: #ffffff; font-weight: 700; }
.emptySub { color: #e4e4e7; margin-top: 8px; text-align: center; font-size: 15px; }
.presetRow { flex-direction: row; justify-content: center; margin-top: 12px; }
.chipLabel { color: #93c5fd; font-size: 14px; font-weight: 600; padding: 5px 10px; background-color: #16213e; border-radius: 14px; margin-right: 8px; }
.rowUser { flex-direction: row; justify-content: flex-end; margin-bottom: 6px; }
.rowAi { flex-direction: row; justify-content: flex-start; margin-bottom: 8px; }
.bubbleUser { max-width: 80%; padding: 6px 10px; border-radius: 14px; background-color: #3464ef; }
.bubbleAi { max-width: 92%; padding: 6px 10px; border-radius: 14px; background-color: #171717; border-width: 1px; border-color: #262626; }
.roleTag { font-size: 13px; color: #93c5fd; margin-bottom: 2px; }
.thinkBox { background-color: #1e1b2e; border-radius: 8px; padding: 4px 8px; margin: 2px 0 6px 0; }
.thinkHeader { font-size: 13px; color: #c4b5fd; font-weight: 600; }
.thinkBody { font-size: 13px; color: #ddd6fe; line-height: 19px; margin-top: 2px; }
.streamingHint { font-size: 13px; color: #e4e4e7; padding: 4px 2px; }
.actRow { flex-direction: row; align-items: center; margin-top: 4px; flex-wrap: wrap; }
.actBtn { font-size: 13px; color: #93c5fd; font-weight: 600; padding: 2px 6px; }
.actMeta { font-size: 13px; color: #e4e4e7; }
.sourcesBox { margin-top: 4px; }
.sourcesLink { font-size: 13px; color: #38bdf8; }
.attachImgsRow { flex-direction: row; margin-bottom: 4px; }
.pullZone { height: 26px; align-items: center; justify-content: flex-end; }
.pullRingBox { width: 360px; align-items: center; padding: 4px; background-color: #1e1b2e; border-radius: 12px; }
.pullText { font-size: 13px; color: #c4b5fd; margin-top: 2px; }
.attachBar { flex-direction: row; align-items: center; padding: 4px 10px; background-color: #111113; height: 48px; }
.attachHint { font-size: 13px; color: #e4e4e7; margin-left: 10px; }
.composerBox { padding: 2px 8px; height: 88px; background-color: #171717; border-top-width: 1px; border-top-color: #262626; }
.compRowTop { flex-direction: row; align-items: center; justify-content: space-between; padding: 0 4px 2px 4px; }
.compInfo { font-size: 13px; color: #e4e4e7; padding: 2px 4px; }
.compRow { flex-direction: row; height: 46px; }
.sendWrap { flex: 1; }
.quickRow { flex-direction: row; align-items: center; justify-content: space-between; margin-top: 1px; height: 18px; }
.quickBtn { font-size: 13px; color: #ffffff; font-weight: 600; padding: 2px 6px; background-color: #222226; border-radius: 10px; }
.drawerLayer { position: absolute; left: 0; top: 0; width: 960px; height: 266px; z-index: 30; }
.drawerMask { position: absolute; left: 0; top: 0; width: 960px; height: 266px; background-color: #000000; opacity: 0.5; }
.drawerPanel { position: absolute; left: 0; top: 0; width: 340px; height: 266px; background-color: #141416; border-right-width: 1px; border-right-color: #303030; padding: 8px; }
.drawerHeader { flex-direction: row; justify-content: space-between; align-items: center; height: 30px; }
.drawerTitle { font-size: 16px; font-weight: 700; color: #ffffff; }
.drawerClose { font-size: 16px; color: #d4d4d8; padding: 2px 8px; }
.drawerSearch { margin: 2px 0; }
.drawerList { flex: 1; height: 136px; }
.sessItemActive { background-color: #1d2b53; border-radius: 10px; padding: 6px; margin-bottom: 6px; }
.sessItem { background-color: #1b1b1f; border-radius: 10px; padding: 6px; margin-bottom: 6px; }
.sessTitleRow { flex-direction: row; align-items: center; }
.pinMark { font-size: 13px; margin-right: 3px; }
.sessTitle { font-size: 15px; color: #ffffff; font-weight: 700; flex: 1; }
.sessMeta { font-size: 13px; color: #d4d4d8; margin-top: 2px; }
.sessActions { flex-direction: row; flex-wrap: wrap; margin-top: 4px; }
.miniBtn { font-size: 13px; color: #93c5fd; padding: 2px 5px; background-color: #252838; border-radius: 6px; margin-right: 5px; }
.miniBtnDanger { font-size: 13px; color: #fca5a5; padding: 2px 5px; background-color: #3b1f26; border-radius: 6px; }
.drawerFooter { flex-direction: row; flex-wrap: wrap; justify-content: space-between; margin-top: 4px; }
.menuLayer { position: absolute; left: 0; top: 0; width: 960px; height: 266px; background-color: rgba(0,0,0,0.5); z-index: 25; justify-content: flex-end; }
.menuCard { background-color: #1c1c1f; border-top-left-radius: 16px; border-top-right-radius: 16px; padding: 10px; width: 960px; }
.menuGrid { flex-direction: row; flex-wrap: wrap; }
.menuItem { background-color: #2a2a30; border-radius: 10px; padding: 8px 10px; width: 170px; align-items: center; margin: 4px; }
.menuItemText { font-size: 13px; color: #f4f4f5; }
</style>
