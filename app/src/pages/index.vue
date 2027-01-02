<template>
  <div class="appRoot" :style="tBg" :class="'appTheme-' + (settings.theme || 'light')" @keyup.back="onBackPress" @touchstart="onRootTouchStart" @touchend="onRootTouchEnd">
    <!-- 页面切换滑入容器 -->
    <div class="pageViewport" :style="viewportStyle">
      <ChatView
        v-if="page === 'chat'"
        :session="session" :messages="messages" :providers="providers" :activeProvider="activeProvider"
        :presets="presets" :activePreset="activePreset" :draft="draft" :busy="busy" :compressing="compressing"
        :streamHint="streamHint" :pendingImages="pendingImages" :settings="settings" :historyList="historyList"
        :tokenPercent="tokenPercent"
        @openDrawer="handleOpenDrawer" @closeDrawer="closeDrawer"
        @closeAddMenu="closeAddMenu" @menuAction="onMenuAction"
        @openSession="openSessionById" @historyOp="onHistoryOp"
        @openSettings="nav('settings')" @archives="nav('archives')"
        @balance="nav('settings', { balance: true })" @newChat="newChat"
        @draft="onDraft" @submit="onSubmit" @stop="stopGenerate" @copy="doCopy"
        @retry="retryMessage" @branch="branchAt" @editMsg="editMessage"
        @switchRetry="switchRetry" @cycleModel="cycleModel" @cyclePreset="cyclePreset" @cycleEffort="cycleEffort"
        @toggleWeb="toggleWeb" @compress="doCompress" @sessionInfo="nav('sessionInfo')"
        @webSources="onOpenWebSources" @plot="onOpenPlot" @viewImage="onViewImage"
        @scanStitch="openScanPage" @scanOcr="scanOcrModal" @scanText="onScanText" @stitchImages="onStitchImages" @reviewImages="reviewImages"
        @pickImage="pickImageToDraft" @imageGen="nav('imageGen')" @voice="onVoice"
        @openOnboarding="page = 'onboarding'"
        @removePending="removePending" @clearDraft="draft = ''; saveDraft()" />
      <CollageView v-else-if="page === 'collage'" ref="collage" :images="pendingImages" :start="joinIndex" :auto="joinAuto" :dark="settings.theme === 'dark'"
        @change="pendingImages = $event" @close="page = 'chat'" @accept="acceptCollage" @saved="collageSaved" />
      <ModelsView v-else-if="page === 'models'" :theme="settings.theme || 'light'" :providers="providers" @back="back" @reload="reloadData" @promptModal="showPromptModal" />
      <SettingsView v-else-if="page === 'settings'" :settings="settings" :initialSub="(subArg && subArg.balance) ? 'balance' : ''" :providers="providers" :sessions="historyList"
        @back="back" @updateSettings="updateSettings" @gotoModels="nav('models')" @memory="nav('memory')"
        @imageGen="nav('imageGen')" @presets="nav('presets')" @archives="nav('archives')"
        @onboarding="page = 'onboarding'" />
      <SubPages v-else-if="isSubPage(page)" :kind="page === 'presets' ? 'presets' : page" :arg="subArg" :settings="settings"
        :providers="providers" :presets="presets" :activePresetId="activePresetId" :session="session" :messages="messages"
        @back="back" @reloadPresets="reloadData" @usePreset="usePreset"
        @updateSettings="updateSettings" @viewArchive="onViewArchive" @openSource="onOpenSource" @scalePlot="onScalePlot"
        @toggleMemory="updateSettings({ memoryEnabled: $event })" />
      <ScanView v-else-if="page === 'scan'" :key="scanViewKey" :theme="settings.theme || 'light'" @close="stopScanAndBack" @done="onScanDone" @append="appendScan" :queued="pendingImages.length" @ocrText="onScanOcrText" />
      <OnboardingView v-else-if="page === 'onboarding'" :theme="settings.theme || 'light'" @done="finishOnboarding" />
    </div>

    <!-- 简单确认/警告使用 OpenFalcon 官方 MdDialog；选项/输入仍保留自定义内容。 -->
    <MdDialog
      :key="settings.theme || 'light'"
      v-if="modal && !modal.options && !modal.hasInput && !modal.inputPlaceholder"
      :visible="true"
      :title="modal.title"
      :message="modal.body || ''"
      :confirmText="modal.confirmText || '确定'"
      :cancelText="modal.cancelText || '取消'"
      :showCancel="true"
      :destructive="Boolean(modal.danger)"
      :dismissOnBackdrop="true"
      @confirm="confirmModal"
      @cancel="cancelModal"
      @close="cancelModal"
    />
    <div v-if="modal && (modal.options || modal.hasInput || modal.inputPlaceholder)" class="modalLayer" :style="{ backgroundColor: t.scrim }" @click="cancelModal">
      <div class="modalCard" :style="{ backgroundColor: t.panel, borderColor: t.border, transform: 'scale(' + modalScale + ')' }" @click.stop>
        <text class="modalTitle" :style="tText">{{ modal.title }}</text>
        <text v-if="modal.body" class="modalBody" :style="tSub">{{ modal.body }}</text>
        <div v-if="modal.inputPlaceholder || modal.hasInput" class="modalInputBox">
          <RkTextField :value="modal.inputValue" :placeholder="modal.inputPlaceholder || '请输入…'" :inputType="modal.inputType || 'text'" :theme="settings.theme || 'light'" @input="onModalInput" />
          <div class="btnRowModal"><div class="rkBtn" :style="tCard" @click="imeEditModal"><text class="rkBtnText" :style="tText">输入法编辑</text></div></div>
        </div>
        <scroller v-if="modal.options && modal.options.length" class="optScroller" scrollDirection="vertical">
          <div v-for="(opt, i) in modal.options" :key="i" class="optItem" :style="{ backgroundColor: t.card }" @click="chooseOption(opt)"><text class="optText" :style="tText">{{ opt.label }}</text></div>
        </scroller>
        <div class="modalBtns">
          <div class="rkBtn" :style="tCard" @click="cancelModal"><text class="rkBtnText" :style="tText">{{ modal.cancelText || '取消' }}</text></div>
          <div class="rkBtn" :style="primary" v-if="!modal.options || !modal.options.length" @click="confirmModal"><text class="rkBtnText" :style="{ color: t.onAccent }">{{ modal.confirmText || '确定' }}</text></div>
        </div>
      </div>
    </div>

    <!-- Toast 浮层 -->
    <div class="toastBox">
      <div v-for="t in toastList" :key="t.id" class="toastItem" :style="{ backgroundColor: t.surface, borderColor: t.border }"><text class="toastTxt" :style="tText">{{ t.text }}</text></div>
    </div>
  </div>
</template>

<script lang="ts">
import { onScanResult, setClipboardText, pickFile, openIme } from "@openfalcon/sdk";
import { themeMixin } from "../lib/theme";
import { MdDialog } from "@openfalcon/ui";
import { applyMdTheme } from "../lib/md-theme";
import CollageView from "./CollageView.vue";
import ChatView from "./ChatView.vue";
import ModelsView from "./ModelsView.vue";
import SettingsView from "./SettingsView.vue";
import SubPages from "./SubPages.vue";
import ScanView from "./ScanView.vue";
import OnboardingView from "./OnboardingView.vue";

import type { Provider, ModelConfig, Preset, Settings, ChatSession, Msg } from "../lib/types";
import { getDb, loadSettings, saveSettings, loadProviders, saveProviderFull, loadPresets, loadSession, saveSession, deleteSessionRow, listSessions, loadMessages, saveMsg, deleteMessagesFrom } from "../lib/db";
import { uid, runChatTurn, quickComplete, compressSession, archiveSessionBefore, findModel, estimateTokens, exportSessionMarkdown } from "../lib/service";
import { appState, openDrawer, closeDrawer as closeDrawerState, showModal, closeModal, toast } from "../lib/state";
import RkTextField from "../components/RkTextField.vue";

export default {
  name: "PenChatRoot",
  components: {CollageView, ChatView, ModelsView, SettingsView, SubPages, ScanView, OnboardingView, RkTextField, MdDialog},
  mixins: [themeMixin],
  data() {
    return {
      page: "chat", subArg: null as any, viewStack: [] as { page: string; arg?: any }[],
      settings: loadSettings(),
      providers: [] as Provider[],
      presets: [] as Preset[],
      activePresetId: "default",
      session: null as ChatSession | null,
      messages: [] as Msg[],
      historyList: [] as ChatSession[],
      draft: "",
      pendingImages: [] as string[], joinIndex: 0, joinAuto: false,
      busy: false, compressing: false, streamHint: "",
      abortCtrl: null as any,
      offScan: null as null | (() => void),
      pageTransitionX: 0, pageAnimTimer: null as any, scanViewKey: 0,
      skipEnter: false,
      pageOpacity: 1, fadeTimer: null as any, fadeDone: null as any, fadeStarted: 0,
    };
  },
  watch: {
    page() { if (this.skipEnter) { this.skipEnter = false; this.pageOpacity = 1; return; } this.pageOpacity = 0.35; this.fadeTo(1, 200); },
    "settings.theme"(v: string) { applyMdTheme(v); },
  },
  computed: {
    dark(): boolean { return this.settings.theme === "dark"; },
    activeProvider(): Provider | null {
      const p = this.providers.find((x) => x.id === (this.session?.defaultProviderId || "")) || this.providers[0] || null;
      if (p && this.session?.defaultModelId) {
        const found = (p.modelConfigs || []).find((m) => m.name === this.session?.defaultModelId);
        void found;
      }
      return p;
    },
    activeModelConfig(): ModelConfig | null {
      const p = this.activeProvider;
      if (!p) return null;
      const want = this.session?.defaultModelId;
      return (p.modelConfigs || []).find((m) => m.name === want && m.enabled !== false)
        || (p.modelConfigs || []).find((m) => m.enabled !== false) || null;
    },
    activePreset(): Preset | null { return this.presets.find((p) => p.id === this.activePresetId) || this.presets[0] || null; },
    tokenPercent(): number {
      const budget = this.activeModelConfig?.contextBudget || 16384;
      const used = estimateTokens(this.messages.map((m) => m.text + (m.reasoning || "")).join("\n")) + estimateTokens(this.draft);
      return Math.min(100, Math.round(used / budget * 100));
    },
    modal(): any { return appState.modal; },
    modalScale(): number { return appState.modalScale; },
    modalOpacity(): number { return appState.modalOpacity; },
    toastList(): any[] { return appState.toastList; },
    viewportStyle(): any { return { opacity: this.pageOpacity }; },
  },
  mounted() {
    const self = this as any;
    self.reloadData();
    // 首次从笔上原 PenChat SQLite 导入渠道与模型（只导入一次）
    self.migrateFromLegacyPenChat();
    self.providers = loadProviders();
    if (!self.session) self.newChat(true);
    if (!self.settings.onboarded) self.page = "onboarding";
    applyMdTheme(self.settings.theme || "light");
    self.startScanListener();
    self.viewReady();
  },
  beforeDestroy() {
    if (this.offScan) this.offScan();
    this.stopGenerate();
  },
  methods: {
    viewReady() {},
    isSubPage(p: string): boolean {
      return ["presets", "archives", "memory", "imageGen", "webSources", "webSource", "sessionInfo", "contextSummary", "plot", "imageViewer", "album", "archiveChat"].indexOf(p) >= 0;
    },
    reloadData() {
      this.providers = loadProviders();
      this.presets = loadPresets();
      this.historyList = listSessions(false);
      if (!this.presets.find((p) => p.id === this.activePresetId)) this.activePresetId = this.presets[0]?.id || "default";
    },
    updateSettings(patch: Partial<Settings>) {
      this.settings = { ...this.settings, ...patch };
      saveSettings(this.settings);
      if (this.settings.lastWebEnabled !== undefined) { this.settings.lastWebEnabled = Boolean(this.settings.lastWebEnabled); saveSettings(this.settings); }
    },
    migrateFromLegacyPenChat() {
      // 若已配 Provider 则跳过；通过原生 require('sqlite3') 只读打开原 PenChat DB 拷贝渠道/模型/预设/设置
      try {
        if (loadProviders().length > 0) return;
        // 优先迁移本应用旧版本 KV 中的配置（含用户已输入的 API Key）
        try {
          const kv = (globalThis as any).$falcon?.storage || (req("storage"));
          const raw = kv && kv.getItemSync ? kv.getItemSync("ofpc.providers.v1") : null;
          if (raw) {
            const list = JSON.parse(raw);
            if (Array.isArray(list) && list.length) {
              for (const it of list) {
                if (!it || !it.baseUrl) continue;
                const mc: ModelConfig[] = (it.models || []).map((name: string) => ({
                  id: "mc_" + String(it.id).slice(0, 8) + "_" + Math.random().toString(36).slice(2, 6), providerId: String(it.id), name: String(name),
                  displayName: String(name).split("/").pop(), contextBudget: 16384, maxInputTokens: null, vision: false, reasoning: true,
                  efforts: ["low", "medium", "high"], summary: true, disableReasoning: true, toolSupport: "auto", maxOutputTokens: null,
                  enabled: (it.enabledModels || it.models || []).indexOf(name) >= 0, isDefault: it.activeModel === name, meta: {},
                }));
                saveProviderFull({
                  id: String(it.id), name: String(it.name || it.baseUrl), api: it.api === "responses" ? "responses" : it.api === "anthropic" ? "anthropic" : "chat",
                  baseUrl: String(it.baseUrl), apiKey: String(it.apiKey || ""), enabled: true, models: mc.map((m) => m.name),
                  modelConfigs: mc, meta: { defaultEffort: "", balanceVendor: "", modelAdapter: "auto" },
                });
              }
              if (loadProviders().length > 0) return;
            }
          }
        } catch { }
        const req = (globalThis as any).require;
        if (!req) return;
        const sq = req("sqlite3");
        if (!sq || !sq.open) return;
        const legacyPath = "/userdisk/miniapp/data/mini_app/pkg/8001865309000004/data/penchat.db";
        const ldb = sq.open(legacyPath, { readonly: true });
        const qAll = (sql: string) => {
          const rows: any[] = [];
          try { const st = ldb.prepare(sql); while (st.step()) { const r = st.row(); if (r) rows.push(r); } } catch { }
          return rows;
        };
        const provs = qAll("SELECT * FROM providers WHERE enabled=1");
        for (const r of provs) {
          let meta: any = {};
          try { meta = JSON.parse(r.metadata_json || "{}"); } catch { }
          const mrows = qAll("SELECT * FROM model_configs WHERE provider_id='" + String(r.id).replace(/'/g, "") + "'");
          const mc: ModelConfig[] = mrows.map((m: any) => {
            let cap: any = {};
            try { cap = JSON.parse(m.capabilities_json || "{}"); } catch { }
            return {
              id: m.id, providerId: m.provider_id, name: m.name, displayName: m.display_name || m.name,
              contextBudget: cap.context_budget || 16384, maxInputTokens: cap.max_input_tokens || null,
              vision: Boolean(cap.vision), reasoning: Boolean(cap.reasoning?.supported || m.reasoning),
              efforts: (cap.reasoning?.levels && Object.keys(cap.reasoning.levels)) || ["low", "medium", "high"],
              summary: true, disableReasoning: true, toolSupport: cap.tool_support || "auto",
              maxOutputTokens: cap.max_output_tokens || null, enabled: Boolean(m.enabled), isDefault: Boolean(m.is_default), meta: {},
            };
          });
          const defM = mc.find((x) => x.isDefault) || mc[0];
          saveProviderFull({
            id: String(r.id), name: String(r.name), api: (meta.api === "responses" ? "responses" : meta.api === "anthropic" ? "anthropic" : "chat"),
            baseUrl: String(r.base_url), apiKey: String(r.api_key || ""), enabled: true,
            models: mc.map((x) => x.name), modelConfigs: mc,
            meta: { defaultEffort: meta.default_effort || "", balanceVendor: meta.balance_vendor || "", modelAdapter: meta.model_adapter || "auto" },
          });
          void defM;
        }
        // 导入模型启用状态（上次单独导出的模型配置种子已在 store 内处理，此处已含 model_configs）
        ldb.close?.();
      } catch (e) {
        console.log("legacy import skipped", e);
      }
    },
    // ---------- 会话操作 ----------
    persistSession(): void {
      if (!this.session) return;
      const lastMsg = this.messages[this.messages.length - 1];
      this.session.messageCount = this.messages.length;
      this.session.previewText = (lastMsg?.text || "").slice(0, 80);
      this.session.lastMessageAt = lastMsg?.createdAt || this.session.lastMessageAt;
      this.session.updatedAt = Date.now();
      if (this.messages.length === 0 && !this.session.pinnedAt) return; // 空会话不落库
      if (this.session.title === "新聊天" && lastMsg && lastMsg.role === "user") this.session.title = lastMsg.text.slice(0, 22);
      saveSession(this.session);
      this.historyList = listSessions(false);
    },
    newChat(resetPreset: boolean) {
      this.stopGenerate();
      this.session = null;
      this.messages = [];
      this.draft = "";
      this.pendingImages = [];
      if (resetPreset) this.activePresetId = "default";
      const defP = this.providers[0];
      this.session = {
        id: uid("sess"), title: "新聊天", status: "active", createdAt: Date.now(), updatedAt: Date.now(), lastMessageAt: Date.now(),
        defaultProviderId: defP?.id || "", defaultModelId: (defP?.modelConfigs || []).find((m) => m.enabled && m.isDefault)?.name || (defP?.modelConfigs || []).find((m) => m.enabled)?.name || "",
        messageCount: 0, previewText: "", pinnedAt: 0,
        meta: { presetId: this.activePresetId },
      };
      appState.historyDrawerOpen = false; appState.addMenuOpen = false;
      this.page = "chat";
    },
    openSessionById(id: string) {
      this.stopGenerate();
      const s = loadSession(id);
      if (!s) return;
      closeDrawerState(() => {});
      appState.historyDrawerOpen = false; appState.drawerX = -360;
      this.session = s;
      const loaded = loadMessages(id);
      this.messages = loaded.filter((m) => m.activeBranch !== false);
      if (s.meta?.presetId) this.activePresetId = s.meta.presetId;
      this.page = "chat";
    },
    onHistoryOp(op: { op: string; id: string }) {
      const s = loadSession(op.id);
      if (!s) return;
      if (op.op === "pin") {
        s.pinnedAt = s.pinnedAt ? 0 : Date.now(); saveSession(s); this.historyList = listSessions(false);
      } else if (op.op === "rename") {
        showModal({ title: "重命名会话", inputPlaceholder: "新标题", inputValue: s.title, onConfirm: (v: string) => { if (v.trim()) { s.title = v.trim(); saveSession(s); this.historyList = listSessions(false); } } });
      } else if (op.op === "archive") {
        s.status = "archived"; saveSession(s); this.historyList = listSessions(false); if (this.session?.id === s.id) this.newChat(true);
        toast("已归档");
      } else if (op.op === "delete") {
        showModal({ title: "删除会话", body: `确定删除「${s.title}」？`, danger: true, onConfirm: () => { deleteSessionRow(s.id); this.historyList = listSessions(false); if (this.session?.id === s.id) this.newChat(true); toast("已删除"); } });
      } else if (op.op === "export") {
        this.exportOne(s);
      }
    },
    exportOne(s: ChatSession) {
      try {
        const fs = (globalThis as any).require("fs");
        const dir = "/userdisk/Favorite/PenChat/导出/聊天";
        fs.mkdirSync(dir, { recursive: true });
        const p = `${dir}/${s.title.replace(/[\\/:*?"<>|\s]+/g, "_").slice(0, 30)}-${s.id.slice(-5)}.md`;
        fs.writeFileSync(p, exportSessionMarkdown(s, loadMessages(s.id)));
        toast("已导出：" + p);
      } catch (e: any) { toast("导出失败：" + (e?.message || e)); }
    },
    nav(page: string, arg?: any) {
      appState.historyDrawerOpen = false; appState.drawerX = -360; appState.addMenuOpen = false;
      this.viewStack.push({ page: this.page, arg: this.subArg });
      this.page = page; this.subArg = arg || null;
      this.animateEnter();
    },
    back() {
      if (this.page === 'collage') { (this.$refs.collage as any)?.closeView(); return; }
      if (this.page === "scan") { this.scanViewKey++; this.leaveTo("chat", null); return; }
      if (this.viewStack.length) {
        const prev = this.viewStack.pop()!;
        this.leaveTo(prev.page, prev.arg || null);
      } else this.leaveTo("chat", null);
    },
    animateEnter() { this.pageTransitionX = 0; },
    finishFade() {
      if (this.fadeTimer) { clearInterval(this.fadeTimer); this.fadeTimer = null; }
      if (this.fadeDone) { const done = this.fadeDone; this.fadeDone = null; done(); }
    },
    fadeTo(target: number, ms: number, done?: () => void) {
      this.finishFade();
      const start = this.pageOpacity, t0 = Date.now();
      this.fadeDone = done || null;
      const step = () => {
        const k = Math.min(1, (Date.now() - t0) / ms);
        this.pageOpacity = start + (target - start) * k;
        if (k >= 1) this.finishFade();
      };
      step();
      this.fadeTimer = setInterval(step, 16);
      setTimeout(() => { if (this.fadeTimer) this.finishFade(); }, ms + 80);
    },
    leaveTo(page: string, arg: any) {
      this.finishFade();
      this.fadeTo(0, 140, () => { this.skipEnter = true; this.page = page; this.subArg = arg || null; this.pageOpacity = 1; });
    },
    onBackPress() {
      if (appState.modal) { closeModal(); return; }
      if (this.page !== "chat") this.back();
    },
    onRootTouchStart(e: any) {
      (this as any)._tx = e?.changedTouches?.[0]?.x || e?.touches?.[0]?.x || 0;
    },
    onRootTouchEnd(e: any) {
      const sx = (this as any)._tx || 0;
      const ex = e?.changedTouches?.[0]?.x || 0;
      if (this.page === "chat" && sx < 36 && ex - sx > 110) openDrawer();
    },
    handleOpenDrawer() { this.historyList = listSessions(false); openDrawer(); },
    closeDrawer() { closeDrawerState(); },
    closeAddMenu() { appState.addMenuOpen = false; },

    // ---------- 消息与工具 ----------
    async onSubmit(text: string) {
      const question = String(text || "").trim();
      if ((!question && !this.pendingImages.length) || this.busy) return;
      if (!this.session) this.newChat(true);
      if (!this.activeModelConfig) { toast("请先在模型管理中添加并启用模型"); this.nav("models"); return; }

      // 自动上下文压缩检查
      const s = this.settings;
      if (s.autoCompress && this.tokenPercent >= s.compressPercent) {
        toast("上下文接近阈值，正在自动压缩…");
        try { await this.doCompress(true); } catch (e: any) { toast("自动压缩失败：" + (e?.message || e)); }
      }

      const seq = this.messages.length + 1;
      const imgs = this.pendingImages.slice();
      const userMsg: Msg = {
        id: uid("m"), sessionId: this.session!.id, seq, role: "user", status: "ok", createdAt: Date.now(),
        text: question || "请分析这张图片", modelId: this.activeModelConfig!.name, meta: imgs.length ? { images: imgs } : {},
      };
      this.messages.push(userMsg);
      saveMsg(userMsg);
      this.draft = ""; this.pendingImages = [];
      this.session.meta.presetId = this.activePresetId;

      const aiMsg: Msg = {
        id: uid("m"), sessionId: this.session!.id, seq: seq + 1, role: "assistant", status: "streaming", createdAt: Date.now(),
        providerId: this.activeProvider?.id, modelId: this.activeModelConfig!.name,
        text: "", reasoning: "", meta: {},
      };
      this.messages.push(aiMsg);
      this.busy = true; this.streamHint = "正在思考…";
      const AC = (globalThis as any).AbortController;
      this.abortCtrl = AC ? new AC() : null;

      const provider = this.activeProvider!;
      const mc = this.activeModelConfig!;
      const preset = this.settings.presetEnabled ? this.activePreset : null;

      // 预设指定模型覆盖
      let useModel = mc.name;
      if (preset && preset.modelId && (preset.modelWhen === "always" || !this.session.defaultModelId)) useModel = preset.modelId;

      await runChatTurn({
        provider: { ...provider, activeModel: useModel } as any, modelName: useModel, modelCfg: mc,
        providers: this.providers, history: this.messages.slice(0, -1).filter((m) => m.id !== aiMsg.id),
        settings: this.settings, preset: this.activePresetId === "default" ? null : preset, session: this.session,
        signal: this.abortCtrl?.signal,
        callbacks: {
          onUpdate: (t, r) => {
            const idx = this.messages.findIndex((m) => m.id === aiMsg.id);
            if (idx >= 0) this.messages.splice(idx, 1, { ...this.messages[idx], text: t, reasoning: r });
            this.streamHint = r && !t ? "思考中…" : "生成中…";
          },
          onToolStatus: (st) => { this.streamHint = st; },
          onDone: (res) => {
            this.busy = false; this.streamHint = "";
            const idx = this.messages.findIndex((m) => m.id === aiMsg.id);
            if (idx >= 0) {
              const updated: Msg = {
                ...this.messages[idx], text: res.text, reasoning: res.reasoning, status: "ok",
                meta: { ...this.messages[idx].meta, usage: res.usage, reasoningMs: res.reasoningMs, sources: res.sources, plots: res.plots, generatedImages: res.images, toolTrace: res.toolTrace },
              };
              this.messages.splice(idx, 1, updated);
              saveMsg(updated);
            }
            this.persistSession();
            this.autoTitleIfNeeded();
          },
          onError: (err, pText, pReason) => {
            this.busy = false; this.streamHint = "";
            const idx = this.messages.findIndex((m) => m.id === aiMsg.id);
            if (idx >= 0) {
              const updated: Msg = {
                ...this.messages[idx], text: (pText || "") + (pText ? "\n\n" : "") + "× " + err.message, reasoning: pReason || "", status: "error",
              };
              this.messages.splice(idx, 1, updated);
              saveMsg(updated);
            }
            this.persistSession();
          },
        },
      });
    },
    stopGenerate() {
      if (this.abortCtrl) { try { this.abortCtrl.abort(); } catch { } }
      this.busy = false; this.streamHint = "";
    },
    onDraft(v: string) { this.draft = v; },
    saveDraft() { /* 草稿随内存保留 */ },
    doCopy(text: string) {
      try { setClipboardText(text); } catch { }
      toast("已复制");
    },
    async autoTitleIfNeeded() {
      if (!this.settings.autoTitle || !this.session || this.session.title !== "新聊天") return;
      if (this.session.messageCount < 2) return;
      const s = this.session;
      try {
        const title = await quickComplete(this.activeProvider!, this.activeModelConfig!.name, "根据用户首条消息起一个不超过12字的简短标题，只输出标题本身。", s.title, 64);
        if (title.trim() && this.session?.id === s.id) {
          s.title = title.trim().replace(/^["'“”]+|["'“”]+$/g, "").slice(0, 24);
          saveSession(s); this.historyList = listSessions(false);
        }
      } catch { /* ignore */ }
    },
    retryMessage(m: Msg) {
      if (this.busy) return;
      const doRetry = () => {
        // 找到 m 对应的上一轮 user 问题，插入新候选回复
        const msgs = this.messages;
        const idx = msgs.findIndex((x) => x.id === m.id);
        let uIdx = -1;
        for (let i = idx - 1; i >= 0; i--) if (msgs[i].role === "user") { uIdx = i; break; }
        if (uIdx < 0) return;
        const gid = m.meta?.retryGroupId || "rg_" + m.id;
        // 把原回复及其后回复移为非激活分支
        for (let i = idx; i < msgs.length; i++) {
          const mod = { ...msgs[i], activeBranch: false };
          saveMsg(mod);
        }
        this.messages = msgs.slice(0, idx);
        const aiMsg = { ...m, id: uid("m"), createdAt: Date.now(), text: "", reasoning: "", status: "streaming" as any, activeBranch: true, meta: { retryGroupId: gid, retryIndex: 2 } };
        this.messages.push(aiMsg);
        this.busy = true;
        runChatTurn({
          provider: this.activeProvider!, modelName: this.activeModelConfig?.name || m.modelId || "", modelCfg: this.activeModelConfig,
          providers: this.providers, history: this.messages.slice(0, -1), settings: this.settings, preset: null, session: this.session,
          callbacks: {
            onUpdate: (t, r) => { const i = this.messages.findIndex((x) => x.id === aiMsg.id); if (i >= 0) this.messages.splice(i, 1, { ...this.messages[i], text: t, reasoning: r }); },
            onToolStatus: (s) => { this.streamHint = s; },
            onDone: (res) => {
              this.busy = false;
              const i = this.messages.findIndex((x) => x.id === aiMsg.id);
              if (i >= 0) { const u = { ...this.messages[i], text: res.text, reasoning: res.reasoning, status: "ok" as any, meta: { ...this.messages[i].meta, sources: res.sources, plots: res.plots } }; this.messages.splice(i, 1, u); saveMsg(u); }
              this.persistSession();
            },
            onError: (e) => { this.busy = false; toast("重试失败：" + e.message); },
          },
        });
      };
      if (this.settings.retryArchivePrompt) {
        showModal({ title: "重试前保留副本？", body: "是否先为当前对话创建一份归档副本再重试？", onConfirm: () => { archiveSessionBefore(this.session!.id, "重试前副本"); doRetry(); } });
        const origCancel = appState.modal?.onCancel;
        appState.modal!.onCancel = () => { doRetry(); if (origCancel) origCancel(); };
      } else doRetry();
    },
    switchRetry(info: { msg: Msg; dir: number }) {
      const msgs = this.messages;
      const m = info.msg;
      const idx = msgs.findIndex((x) => x.id === m.id);
      // 简化版：在 DB 中切换同一 retryGroup 的 active_branch
      const group = getDb().all("SELECT id FROM messages WHERE json_extract(metadata_json,'$.retryGroupId')=?", [m.meta.retryGroupId]) as any[];
      if (!group.length) return;
      const curIdx = group.findIndex((g: any) => g.id === m.id);
      const target = group[((curIdx < 0 ? 0 : curIdx) + info.dir + group.length) % group.length] || group[0];

      for (const g of group) getDb().run("UPDATE messages SET active_branch=? WHERE id=?", [g.id === target.id ? 1 : 0, g.id]);
      this.messages = loadMessages(this.session!.id).filter((x) => x.activeBranch !== false);
    },
    editMessage(m: Msg) {
      showModal({
        title: "编辑并重发", body: "将重新发送该问题，覆盖其后对话（可在下方选项建归档副本）", inputPlaceholder: m.text, inputValue: m.text, hasInput: true, inputType: "text",
        onConfirm: (val: string) => {
          if (!val.trim() || !this.session) return;
          if (this.settings.editMode !== "overwrite") archiveSessionBefore(this.session.id, "编辑前副本");
          const seq = m.seq;
          deleteMessagesFrom(this.session.id, seq);
          this.messages = this.messages.filter((x) => x.seq < seq);
          this.onSubmit(val.trim());
        },
      });
    },
    branchAt(m?: Msg) {
      if (!this.session) return;
      const targetMsg = m || this.messages[this.messages.length - 1];
      if (!targetMsg) { toast("当前会话为空"); return; }
      const seqLimit = targetMsg.seq;
      const msgsToCopy = this.messages.filter((x) => x.seq <= seqLimit && x.activeBranch !== false);
      const newId = uid("sess");
      const src = this.session;
      const ns: ChatSession = {
        ...src, id: newId, title: `${src.title} · 分支`.slice(0, 40), status: "active", createdAt: Date.now(), updatedAt: Date.now(), pinnedAt: 0,
        meta: { ...src.meta, branch: { root: src.id } },
      };
      saveSession(ns);
      msgsToCopy.forEach((x, i) => saveMsg({ ...x, id: uid("m"), sessionId: newId, seq: i + 1 }));
      this.historyList = listSessions(false);
      this.openSessionById(newId);
      toast("已创建分支会话");
    },
    async doCompress(silent = false) {
      if (this.compressing || !this.session || !this.activeProvider || !this.activeModelConfig) return;
      this.compressing = true;
      try {
        const res = await compressSession({ session: this.session, messages: this.messages, provider: this.activeProvider, modelName: this.activeModelConfig.name, settings: this.settings });
        this.session.meta.compression = { summary: res.summary, coveredCount: res.coveredCount };
        saveSession(this.session);
        toast("上下文压缩完成，已生成压缩前副本");
      } catch (e: any) {
        if (!silent) toast("压缩失败：" + (e?.message || e));
        throw e;
      } finally { this.compressing = false; }
    },
    cycleModel() {
      const p = this.activeProvider;
      if (!p) return;
      const pool = (p.modelConfigs || []).filter((m) => m.enabled);
      if (pool.length < 2) { this.nav("models"); return; }
      const idx = pool.findIndex((m) => m.name === this.activeModelConfig?.name);
      const next = pool[(idx + 1) % pool.length];
      this.session!.defaultModelId = next.name;
      this.session!.defaultProviderId = p.id;
      saveSession(this.session!);
      toast("已切换模型：" + next.name);
    },
    cyclePreset() {
      if (!this.presets.length) return;
      const i = this.presets.findIndex((p) => p.id === this.activePresetId);
      this.usePreset(this.presets[(i + 1) % this.presets.length].id);
    },
    usePreset(id: string) {
      this.activePresetId = id;
      if (this.session) { this.session.meta.presetId = id; saveSession(this.session); }
    },
    cycleEffort() {
      if (!this.session) return;
      const opts = ["default", "none", "low", "medium", "high", "max"];
      const cur = this.session.meta.effort || "default";
      const next = opts[(opts.indexOf(cur) + 1) % opts.length];
      this.session.meta.effort = next;
      saveSession(this.session);
      toast("本次会话思考强度：" + next);
    },
    toggleWeb() {
      if (!this.session) return;
      const cur = this.session.meta.webSearch || "default";
      const eff = cur === "default" ? (this.settings.newChatWeb === "on") : (cur === "on");
      this.session.meta.webSearch = eff ? "off" : "on";
      saveSession(this.session);
      toast(this.session.meta.webSearch === "on" ? "本会话已开启联网搜索" : "本会话已关闭联网搜索");
    },

    // ---------- 菜单与工具入口 ----------
    onMenuAction(act: string) {
      appState.addMenuOpen = false;
      switch (act) {
        case "model":
          showModal({
            title: "选择模型", options: this.providers.flatMap((p) => (p.modelConfigs || []).filter((m) => m.enabled).map((m) => ({
              label: `${p.name} / ${m.displayName || m.name}`, action: () => {
                this.session!.defaultProviderId = p.id; this.session!.defaultModelId = m.name; saveSession(this.session!); toast("已切换到 " + m.name);
              },
            }))),
          });
          break;
        case "preset":
          showModal({
            title: "会话预设", options: [...this.presets.map((p) => ({ label: p.name, action: () => { this.usePreset(p.id); toast("已切换预设：" + p.name); } })), { label: "管理预设…", action: () => this.nav("presets") }],
          });
          break;
        case "effort":
          showModal({
            title: "思考强度", options: [
              { label: "API 默认（不传参）", action: () => { this.setSessionEffort("api_default"); } },
              { label: "关闭思考 (none)", action: () => this.setSessionEffort("none") },
              { label: "低 (low)", action: () => this.setSessionEffort("low") },
              { label: "中 (medium)", action: () => this.setSessionEffort("medium") },
              { label: "高 (high)", action: () => this.setSessionEffort("high") },
              { label: "最大 (max)", action: () => this.setSessionEffort("max") },
            ],
          });
          break;
        case "web": this.toggleWeb(); break;
        case "compress": this.doCompress().catch(() => {}); break;
        case "summary": this.nav("contextSummary"); break;
        case "sessionInfo": this.nav("sessionInfo"); break;
        case "scanStitch": this.openScanPage(); break;
        case "scanOcr": this.scanOcrModal(); break;
        case "imageGen": this.nav("imageGen"); break;
        case "camera": this.pickImageToDraft(); break; // OpenFalcon 无系统相机直拍 API，走系统图片/文件选择
        case "album": this.pickImageToDraft(); break;
        case "branch": this.branchAt(); break;
        case "export": if (this.session) this.exportOne(this.session); else toast("当前是空会话"); break;
        case "memoryPause":
          if (this.session) { this.session.meta.memoryPaused = !this.session.meta.memoryPaused; saveSession(this.session); toast(this.session.meta.memoryPaused ? "已暂停本会话记忆" : "已恢复本会话记忆"); }
          break;
        case "keyboard": toast("点击输入框即可拉起系统官方拼音键盘"); break;
      }
    },
    setSessionEffort(e: string) { if (this.session) { this.session.meta.effort = e; saveSession(this.session); } },
    showPromptModal(opts: any) {
      showModal({ ...opts, hasInput: true, onConfirm: (v: string) => opts.onConfirm && opts.onConfirm(v) });
    },
    scanOcrModal() { this.onScanText(); },
    startScanListener() {
      this.offScan = onScanResult((ev) => {
        if (ev && ev.text) { this.draft = (this.draft ? this.draft + (this.settings.ocrMultiline ? "\n" : " ") : "") + ev.text; toast("扫描文字已填入输入框"); }
      });
    },
    async onScanText() {
      try {
        const r = await openIme({ text: this.draft, placeholder: "在键盘内用笔尖划扫，或手动输入", keyboardMode: "pinyin26", maxLength: 4000 } as any);
        if (r && r.text !== undefined) { this.draft = r.text; }
      } catch (e: any) { toast("无法打开输入法：" + (e?.message || e)); }
    },
    async onVoice() {
      try {
        const req = (globalThis as any).require;
        const asr = req ? req("asr") : null;
        if (asr && asr.start) { await asr.start({ source: "penchat" }); toast("请说话…"); }
      } catch { }
      await this.onScanText();
    },
    async pickImageToDraft() {
      try {
        const r = await pickFile({ mimeType: "image/*", extensions: [".png", ".jpg", ".jpeg", ".webp"], title: "选择图片加入待发" } as any);
        if (r && !r.canceled && r.uri) { this.pendingImages.push(r.uri); toast("已加入待发图片（共 " + this.pendingImages.length + " 张）"); }
      } catch (e: any) { toast("选图失败：" + (e?.message || e)); }
    },
    removePending(i: number) { this.pendingImages.splice(i, 1); this.pendingImages = this.pendingImages.slice(); },
    onScanDone(uri: string) {
      this.page = "chat";
      this.pendingImages.push(uri);
      toast("扫描图已加入待发区");
      if (this.settings.autoSendCaptured && this.pendingImages.length === 1) this.onSubmit("请分析这张扫描内容");
    },
    onScanOcrText(text: string) { this.page = "chat"; this.draft = (this.draft ? this.draft + "\n" : "") + text; },
    stopScanAndBack() { this.scanViewKey++; this.leaveTo("chat", null); },
    openScanPage() { this.scanViewKey++; this.page = "scan"; },
    onOpenWebSources(m: Msg) { this.nav("webSources", { sources: m.meta.sources || [] }); },
    onOpenSource(s: any) {
      this.page = "webSource"; this.subArg = s;
      // 触发 SubPages 内部阅读
      const view = this.$children.find((c: any) => c.$options.name === "SubPages") as any;
      if (view) view.currentSource = s;
    },
    onOpenPlot(plot: any) { this.nav("plot", { plot }); },
    onScalePlot(p: any) { this.subArg = { plot: p }; },
    onViewImage(src: string) { this.nav("imageViewer", { src }); },
    reviewImages(index: number, auto = false) {
      if (!this.pendingImages.length) return;
      this.joinIndex = Math.min(index, this.pendingImages.length - 1);
      this.joinAuto = auto;
      this.page = 'collage';
    },
    onStitchImages() { this.reviewImages(0, true); },
    acceptCollage(uri: string) {
      this.pendingImages = [uri]; this.page = 'chat';
      toast('长图已加入待发区');
    },
    collageSaved() { toast('长图已保存到相册'); },
    appendScan(uri: string) { this.pendingImages.push(uri); },
    onViewArchive(s: ChatSession) {
      this.viewStack.push({ page: "archives" });
      this.page = "archiveChat"; this.subArg = s;
    },
    finishOnboarding() { this.updateSettings({ onboarded: true }); this.page = "chat"; },
    // ---------- 弹窗交互 ----------
    onModalInput(v: any) {
      if (appState.modal) appState.modal.inputValue = typeof v === "string" ? v : (v?.target?.value ?? "");
    },
    async imeEditModal() {
      if (!appState.modal) return;
      try {
        const r = await openIme({ text: appState.modal.inputValue || "", placeholder: appState.modal.inputPlaceholder || "", inputType: appState.modal.inputType || "text" } as any);
        if (r && r.text !== undefined) appState.modal.inputValue = r.text;
      } catch { }
    },
    confirmModal() {
      const m = appState.modal;
      closeModal();
      if (m && m.onConfirm) setTimeout(() => { try { m.onConfirm(m.inputValue || ""); } catch (e: any) { toast("操作失败：" + e.message); } }, 140);
    },
    cancelModal() {
      const m = appState.modal;
      closeModal();
      if (m && m.onCancel) setTimeout(() => { try { m.onCancel(); } catch { } }, 120);
    },
    chooseOption(opt: any) {
      closeModal();
      if (opt && opt.action) setTimeout(() => { try { opt.action(); } catch (e: any) { toast("失败：" + e.message); } }, 140);
    },
  },
};
</script>

<style>
.appRoot { width: 960px; height: 266px; background-color: #F7F3EB; position: relative; overflow: hidden; }
.pageViewport { width: 960px; height: 266px; }
.modalLayer { position: absolute; left: 0; top: 0; width: 960px; height: 266px; background-color: rgba(0,0,0,0.6); z-index: 60; align-items: center; justify-content: center; }
.modalCard { width: 560px; max-width: 620px; background-color: #FFFDF9; border-radius: 16px; padding: 12px 14px; border-color: #E2DACB; }
.modalTitle { font-size: 15px; font-weight: 700; color: #201B16; }
.modalBody { font-size: 13px; color: #7A7267; line-height: 18px; margin-top: 5px; }
.modalInputBox { margin-top: 8px; }
.btnRowModal { margin-top: 4px; }
.optScroller { max-height: 150px; margin-top: 8px; }
.optItem { background-color: #F2EDE3; border-radius: 10px; padding: 9px 12px; margin-bottom: 6px; }
.optText { font-size: 15px; color: #4A443B; }
.modalBtns { flex-direction: row; justify-content: flex-end; gap: 8px; margin-top: 10px; }
.toastBox { position: absolute; left: 320px; bottom: 14px; z-index: 100; align-items: center; }
.toastItem { background-color: #FFFDF9; border-radius: 18px; padding: 7px 16px; margin-top: 5px; border-color: #C9C1B4; }
.toastTxt { font-size: 13px; color: #201B16; }

/* ---- RikkaHub 风格通用控件 ---- */
.rkInputWrap { width: 100%; }
.rkInputLabel { font-size: 12px; font-weight: 700; color: #7A7267; margin-bottom: 4px; }
.rkInput { border-width: 1px;  min-height: 44px; border-radius: 22px; background-color: #F2EDE3; border-color: #DDD6C9; padding: 0 16px; justify-content: center; margin-bottom: 6px; }
.rkInputText { font-size: 14px; color: #201B16; }
.rkInputPlaceholder { color: #8C8478; }
.rkChip { height: 38px; padding: 0 14px; border-radius: 19px; background-color: #EFEAE0; align-items: center; justify-content: center; margin: 0 6px 6px 0; }
.rkChipOn { background-color: #5B57D6; }
.rkChipText { font-size: 14px; font-weight: 600; color: #3A342C; }
.rkChipOn .rkChipText { color: #201B16; }
.rkBtn { height: 44px; padding: 0 18px; border-radius: 22px; background-color: #EFEAE0; align-items: center; justify-content: center; margin: 4px 8px 4px 0; }
.rkBtnPrimary { background-color: #5B57D6; }
.rkBtnOutline { border-width: 1px;  background-color: transparent; border-color: #C9C1B4; }
.rkBtnFlat { background-color: transparent; }
.rkBtnText { font-size: 14px; font-weight: 700; color: #3A342C; }
.rkBtnPrimary .rkBtnText { color: #201B16; }
.rkSwitch { width: 52px; height: 30px; border-radius: 15px; background-color: #D8D1C4; padding: 3px; flex-direction: row; align-items: center; justify-content: flex-start; }
.rkSwitchOn { background-color: #5B57D6; justify-content: flex-end; }
.rkSwitchKnob { width: 24px; height: 24px; border-radius: 12px; background-color: #201B16; }
.rkProgress { height: 8px; border-radius: 4px; background-color: #E9E4DA; }
.rkProgressFill { height: 8px; border-radius: 4px; background-color: #5B57D6; }

/* ===== 深色主题 ===== */
.appTheme-dark .appRoot, .appTheme-dark .chatRoot, .appTheme-dark .pageRoot, .appTheme-dark .scanRoot { background-color: #121212; }
.appTheme-dark .topBar, .appTheme-dark .quickScroller, .appTheme-dark .composerBox, .appTheme-dark .attachBar, .appTheme-dark .bottomSpacer, .appTheme-dark .header, .appTheme-dark .pageHeader { background-color: #121212; border-color: #2A2A2A; }
.appTheme-dark .iconBtn, .appTheme-dark .backBtn, .appTheme-dark .quickBtn, .appTheme-dark .pillBtn, .appTheme-dark .rkChip, .appTheme-dark .rkBtn, .appTheme-dark .actBtn, .appTheme-dark .thinkBox, .appTheme-dark .bubbleUser, .appTheme-dark .groupHead, .appTheme-dark .balItem, .appTheme-dark .keyBox, .appTheme-dark .candBox, .appTheme-dark .modelRow, .appTheme-dark .rkInput, .appTheme-dark .searchBox { background-color: #242424; border-color: #333333; }
.appTheme-dark .groupBox, .appTheme-dark .cardBox, .appTheme-dark .provCard, .appTheme-dark .formCard, .appTheme-dark .card, .appTheme-dark .msgCard, .appTheme-dark .previewBox, .appTheme-dark .resultBox, .appTheme-dark .ocrCard, .appTheme-dark .modalCard, .appTheme-dark .toastItem, .appTheme-dark .drawerPanel, .appTheme-dark .menuCard { background-color: #1C1C1C; border-color: #333333; }
.appTheme-dark .optItem, .appTheme-dark .menuItem { background-color: #262626; }
.appTheme-dark .topTitle, .appTheme-dark .userText, .appTheme-dark .quickBtn, .appTheme-dark .inputDraft, .appTheme-dark .backTxt, .appTheme-dark .pageTitle, .appTheme-dark .rowTitle, .appTheme-dark .itemTitle, .appTheme-dark .provName, .appTheme-dark .mName, .appTheme-dark .sessTitle, .appTheme-dark .menuTitle, .appTheme-dark .menuItemText, .appTheme-dark .modalTitle, .appTheme-dark .toastTxt, .appTheme-dark .rkInputText, .appTheme-dark .rkChipText, .appTheme-dark .rkBtnText, .appTheme-dark .title, .appTheme-dark .hintTitle, .appTheme-dark .bigTitle, .appTheme-dark .optText, .appTheme-dark .cardTitle { color: #F2EFE9; }
.appTheme-dark .topSub, .appTheme-dark .roleTag, .appTheme-dark .actMeta, .appTheme-dark .streamingHint, .appTheme-dark .rowDesc, .appTheme-dark .rowValue, .appTheme-dark .groupArrow, .appTheme-dark .provUrl, .appTheme-dark .provSub, .appTheme-dark .lbl, .appTheme-dark .secTitle, .appTheme-dark .itemSub, .appTheme-dark .secLbl, .appTheme-dark .emptyTxt, .appTheme-dark .tipText, .appTheme-dark .modalBody, .appTheme-dark .inputPlaceholder, .appTheme-dark .attachHint, .appTheme-dark .viewerHint, .appTheme-dark .rkInputLabel { color: #A8A094; }
.appTheme-dark .inputBox { background-color: #1E1E1E; border-color: #3A3A3A; }
.appTheme-dark .topPill, .appTheme-dark .aiAvatar, .appTheme-dark .chipLabel, .appTheme-dark .hdrBtn, .appTheme-dark .addLink, .appTheme-dark .provTag, .appTheme-dark .sessItemActive { background-color: #2A2A4A; }
.appTheme-dark .topPillText, .appTheme-dark .aiAvatarTxt, .appTheme-dark .thinkHeader, .appTheme-dark .sourcesLink, .appTheme-dark .link, .appTheme-dark .miniLink, .appTheme-dark .linkTxt, .appTheme-dark .addLink, .appTheme-dark .groupTitle, .appTheme-dark .linkColor, .appTheme-dark .roleSmall, .appTheme-dark .subClose, .appTheme-dark .hdrBtn { color: #C9C5FF; }
.appTheme-dark .drawerMask { background-color: #000000; }
.appTheme-dark .mdCodeBox { background-color: #181818; border-color: #333333; }
</style>
